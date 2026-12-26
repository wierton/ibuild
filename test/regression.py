"""Exercise the built tracer with real processes, outside filtered /tmp."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
IBUILD = ROOT / "build/ibuild"


class BuildTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="project with spaces ", dir=ROOT / "build")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)

    def trace(self, *args, status=0, append=False):
        options = ["-a"] if append else []
        result = subprocess.run([IBUILD, "trace", "--no-environ", *options, "--", *args],
                                cwd=self.work, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, status, result.stderr)
        return json.loads((self.work / "compile.json").read_text())

    def test_direct_make(self):
        (self.work / "x.c").write_text("int x;")
        command = ["gcc", "-c", "x.c", "-o", "one file.o"]
        out = self.work / "one step.mk"
        subprocess.run([IBUILD, "-o", out, *command], cwd=self.work, check=True)
        self.assertFalse((self.work / "compile.json").exists())
        self.trace(*command)
        separate = subprocess.check_output([IBUILD, "analyze", "compile.json"], cwd=self.work)
        self.assertEqual(out.read_bytes(), separate)
        target = self.work / "one file.o"
        target.unlink()
        subprocess.run(["make", "-f", out, target], cwd=self.work, check=True,
                       stdout=subprocess.PIPE)
        self.assertTrue(target.is_file())
        failure = subprocess.run([IBUILD, "--output", out, "--", "sh", "-c", "exit 37"],
                                 cwd=self.work)
        self.assertEqual(failure.returncode, 37)
        self.assertEqual(out.read_bytes(), separate)

    def test_direct_stdout(self):
        (self.work / "x.c").write_text("int x;")
        result = subprocess.run([IBUILD, "-o", "-", "--", "sh", "-c",
                                 "echo progress; gcc -c x.c"], cwd=self.work,
                                check=True, capture_output=True)
        self.assertIn(b"progress", result.stderr)
        self.assertNotIn(b"progress", result.stdout)
        self.assertIn(b"x.o:", result.stdout)

    def test_compiler_headers(self):
        (self.work / "forced.h").write_text('#include "nested.h"\n')
        (self.work / "nested.h").write_text('#define ENABLED 1\n')
        (self.work / "active.h").write_text('#define VALUE 42\n')
        (self.work / "unused.h").touch()
        (self.work / "main.c").write_text(
            '#if ENABLED\n#include <active.h>\n#else\n#include "unused.h"\n#endif\nint x = VALUE;\n')
        entries = self.trace("gcc", "-include", "forced.h", "-I.", "-c", "main.c")
        entry, = [e for e in entries if e["KIND"] == "compile"]
        self.assertEqual({Path(f).name for f in entry["READ_FILES"]},
                         {"main.c", "active.h", "forced.h", "nested.h"})

    def test_parallel_compilers(self):
        (self.work / "nested.h").touch()
        (self.work / "forced.h").write_text('#include "nested.h"\n')
        (self.work / "main.c").write_text('int x;\n')
        entries = self.trace("sh", "-c", "for i in 1 2 3 4 5 6 7 8; do "
                             'gcc -include forced.h -c main.c -o "$i.o" & done; wait')
        compiles = [e for e in entries if e["KIND"] == "compile"]
        self.assertEqual(len(compiles), 8)
        for entry in compiles:
            self.assertIn(str(self.work / "nested.h"), entry["READ_FILES"])

    def test_linker_script(self):
        (self.work / "exports.map").write_text("{ global: x; local: *; };")
        (self.work / "x.c").write_text("int x;")
        entries = self.trace("gcc", "-shared", "-Wl,--version-script,exports.map",
                             "x.c", "-o", "libx.so")
        self.assertTrue(any(str(self.work / "exports.map") in e["READ_FILES"] for e in entries))

    def test_rebuild_archive(self):
        (self.work / "source file.c").write_text("const char *s = MSG;\n")
        archive = self.work / "library.a"
        entries = self.trace("sh", "-ec",
                             """gcc '-DMSG="cost $5"' -c 'source file.c' -o 'one file.o'
                             ar qc library.a 'one file.o'
                             ranlib library.a""")
        # Older traces were serialized in arbitrary order.
        for index, entry in enumerate(entries):
            entry["EXEC_TS"] = index
        (self.work / "compile.json").write_text(json.dumps(entries[::-1]))
        archive.unlink()
        (self.work / "one file.o").unlink()
        recipe = subprocess.check_output([IBUILD, "analyze", "-T", archive, "compile.json"],
                                         cwd=self.work)
        subprocess.run(["make", "-f", "-", archive], cwd=self.work, input=recipe,
                       check=True, stdout=subprocess.PIPE, timeout=20)
        self.assertEqual(subprocess.check_output(["ar", "t", archive]), b"one file.o\n")
        self.assertIn(b"cost $5", archive.read_bytes())

    def rebuild_generated(self, command, outputs, kinds):
        entries = self.trace("sh", "-ec", command)
        generators = [e for e in entries if e["WRITE_FILES"]]
        self.assertEqual([e["KIND"] for e in generators], kinds)
        targets = [self.work / f for f in outputs]
        args = [arg for target in targets for arg in ["-T", target]]
        recipe = subprocess.check_output([IBUILD, "analyze", *args, "compile.json"],
                                         cwd=self.work)
        self.assertNotIn(b"touch ", recipe)
        for f in targets:
            f.unlink()
        subprocess.run(["make", "-j2", "-f", "-", *targets], cwd=self.work, input=recipe,
                       check=True, stdout=subprocess.PIPE, timeout=30)
        for f in targets:
            self.assertGreater(f.stat().st_size, 0, f)
        return generators

    @unittest.skipUnless(shutil.which("flex") and shutil.which("bison"), "needs flex and bison")
    def test_parser_and_scanner(self):
        (self.work / "parse.y").write_text(
            "%{\nint yylex(void); void yyerror(const char *s) {}\n%}\n"
            "%token WORD\n%%\ninput: WORD ;\n%%\nint main(void) {return yyparse();}\n")
        (self.work / "scan.l").write_text(
            '%option noyywrap\n%{\n#include "parse.h"\n%}\n%%\nok return WORD;\n%%\n')
        self.rebuild_generated(
            "bison -v --defines=parse.h -o parse.c parse.y; "
            "flex --header-file=scan.h -o scan.c scan.l; gcc parse.c scan.c -o parser",
            ["parse.c", "parse.h", "parse.output", "scan.c", "scan.h", "parser"],
            ["bison", "flex", "compile"])
        subprocess.run([self.work / "parser"], input=b"ok", check=True, timeout=5)

    @unittest.skipUnless(shutil.which("lex") and shutil.which("yacc"), "needs lex and yacc")
    def test_lex_yacc_defaults(self):
        (self.work / "p.y").write_text("%%\nstart: 'a' ;\n")
        (self.work / "s.l").write_text("%%\na return 1;\n%%\n")
        self.rebuild_generated("lex s.l; yacc -d p.y",
                               ["lex.yy.c", "y.tab.c", "y.tab.h"], ["flex", "bison"])

    @unittest.skipUnless(shutil.which("m4"), "needs m4")
    def test_redirected_generator(self):
        (self.work / "text").write_text("HELLO\n")
        self.rebuild_generated("m4 -DHELLO=world < text > 'out file'", ["out file"], ["m4"])
        self.assertEqual((self.work / "out file").read_text(), "world\n")

    @unittest.skipUnless(shutil.which("protoc"), "needs protoc")
    def test_protobuf_import(self):
        (self.work / "types.proto").write_text('syntax = "proto3"; message Item {}')
        (self.work / "app.proto").write_text(
            'syntax = "proto3"; import "types.proto"; message Box {Item x = 1;}')
        entries = self.rebuild_generated("protoc --cpp_out=. app.proto",
                               ["app.pb.cc", "app.pb.h"], ["protoc"])
        self.assertIn(str(self.work / "types.proto"), entries[0]["READ_FILES"])

    @unittest.skipUnless(shutil.which("re2c"), "needs re2c")
    def test_re2c(self):
        (self.work / "x.re").write_text('int x;\n')
        self.rebuild_generated("re2c -o scan.c x.re", ["scan.c"], ["re2c"])

    @unittest.skipUnless(shutil.which("gperf"), "needs gperf")
    def test_gperf(self):
        (self.work / "words").write_text("alpha\nbeta\ngamma\n")
        self.rebuild_generated("gperf words > hash.c", ["hash.c"], ["gperf"])

    @unittest.skipUnless(shutil.which("llvm-ar") and shutil.which("llvm-ranlib"), "needs LLVM")
    def test_llvm_aliases(self):
        (self.work / "x.c").write_text("int x;")
        entries = self.trace("sh", "-ec", "gcc -c x.c; llvm-ar qc lib.a x.o; llvm-ranlib lib.a")
        self.assertEqual([e["KIND"] for e in entries if e["WRITE_FILES"]],
                         ["compile", "archive", "ranlib"])

    @unittest.skipUnless(shutil.which("ccache"), "needs ccache")
    def test_compiler_cache(self):
        (self.work / "api.h").write_text("#define X 12\n")
        (self.work / "x.c").write_text('#include "api.h"\nint x = X;\n')
        for run in range(2):
            entries = self.trace("env", "-u", "CCACHE_DISABLE", "CCACHE_DIR=" + str(self.work / "cache"),
                                 "ccache", "gcc", "-c", "x.c")
            entry, = [e for e in entries if e["KIND"] == "compile"]
            self.assertEqual(entry["COMMAND"][:2], ["ccache", "gcc"])
            self.assertIn(str(self.work / "api.h"), entry["READ_FILES"])
            self.assertEqual(entry["WRITE_FILES"], [str(self.work / "x.o")])
            (self.work / "x.o").unlink()
            database = json.loads(subprocess.check_output(
                [IBUILD, "analyze", "--compile-commands", "-o", "-", "compile.json"],
                cwd=self.work))
            self.assertEqual(database[0]["arguments"], ["gcc", "-c", "x.c"])

    def test_optional_generators(self):
        # Each fixture uses its own output names so the generated recipes
        # can be replayed after all outputs have been removed.
        cases = [
            ("moc", "object.h", "class Obj : public QObject { Q_OBJECT };\n",
             "moc object.h -o moc.cpp", ["moc.cpp"]),
            ("uic", "form.ui", '<ui version="4.0"><class>Form</class>'
             '<widget class="QWidget" name="Form"/></ui>', "uic form.ui -o ui.h", ["ui.h"]),
            ("rcc", "app.qrc", "<RCC><qresource><file>data</file></qresource></RCC>",
             "rcc app.qrc -o qrc.cpp", ["qrc.cpp"]),
            ("msgfmt", "fr.po", 'msgid "hello"\nmsgstr "bonjour"\n',
             "msgfmt fr.po -o fr.mo", ["fr.mo"]),
            ("glib-compile-resources", "demo.xml", '<gresources><gresource prefix="/demo">'
             '<file>data</file></gresource></gresources>',
             "glib-compile-resources demo.xml --target=demo.gresource", ["demo.gresource"]),
            ("glib-genmarshal", "marshal.list", "VOID:INT\n",
             "glib-genmarshal --header marshal.list > marshal.h", ["marshal.h"]),
            ("rpcgen", "protocol.x", "struct Item { int value; };\n",
             "rpcgen -h protocol.x -o protocol.h", ["protocol.h"]),
            ("swig", "module.i", "%module sample\nint add(int x, int y);\n",
             "swig -python module.i", ["sample.py", "module_wrap.c"]),
            ("llvm-windres", "app.rc", '1 RCDATA "data"\n',
             "llvm-windres -i app.rc -o app.res", ["app.res"]),
        ]
        (self.work / "data").write_text("payload")
        for tool, name, content, command, outputs in cases:
            with self.subTest(tool=tool):
                if not shutil.which(tool):
                    self.skipTest("needs " + tool)
                (self.work / name).write_text(content)
                kind = "windres" if tool == "llvm-windres" else tool
                self.rebuild_generated(command, outputs, [kind])

    def test_language_switch(self):
        (self.work / "code.h").write_text("int answer = 42;")
        entries = self.trace("gcc", "-x", "c", "-c", "code.h", "-o", "code.o")
        self.assertIn(str(self.work / "code.h"), entries[0]["READ_FILES"])
        database = json.loads(subprocess.check_output(
            [IBUILD, "analyze", "--compile-commands", "-o", "-", "compile.json"],
            cwd=self.work))
        self.assertEqual([e["file"] for e in database], [str(self.work / "code.h")])

    def test_generated_tool_after_clean(self):
        (self.work / "headers").mkdir()
        (self.work / "gen.c").write_text(r"""
#include <fcntl.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
int main(void) {
    int status = 0;
    if (fork() == 0) {
        int dir = open("headers", O_DIRECTORY);
        FILE *f = fopen("staging", "w");
        fputs("#define VALUE 17\n", f);
        fclose(f);
        return renameat(AT_FDCWD, "staging", dir, "value.h") != 0;
    }
    return wait(&status) < 0 || status != 0;
}
""")
        (self.work / "main.c").write_text('#include "headers/value.h"\nint x = VALUE;\n')
        self.trace("sh", "-ec", "gcc gen.c -o gen; ./gen; gcc -c main.c")
        target = self.work / "main.o"
        recipe = subprocess.check_output([IBUILD, "analyze", "-T", target, "compile.json"],
                                         cwd=self.work)
        self.assertNotIn(b"staging", recipe)
        for path in ["main.o", "gen", "headers/value.h"]:
            (self.work / path).unlink()
        (self.work / "headers").rmdir()
        subprocess.run(["make", "-j2", "-f", "-", target], cwd=self.work, input=recipe,
                       check=True, stdout=subprocess.PIPE, timeout=20)
        self.assertTrue(target.is_file())

    def test_copy_link_and_move(self):
        (self.work / "data").write_text("payload")
        (self.work / "links").mkdir()
        outputs = ["out", "links/sym", "hard", "combined"]
        command = ("cp data copy; install -m644 copy staging; mv staging out; "
                   "ln -s ../out links/sym; ln out hard; cat data copy > combined")
        self.trace("sh", "-ec", command)
        args = [v for f in outputs for v in ["-T", self.work / f]]
        recipe = subprocess.check_output([IBUILD, "analyze", *args, "compile.json"],
                                         cwd=self.work)
        for f in outputs + ["copy"]:
            (self.work / f).unlink()
        (self.work / "links").rmdir()
        subprocess.run(["make", "-j2", "-f", "-", *[self.work / f for f in outputs]],
                       cwd=self.work, input=recipe, check=True, stdout=subprocess.PIPE)
        self.assertEqual((self.work / "links/sym").read_text(), "payload")
        self.assertTrue((self.work / "hard").samefile(self.work / "out"))
        self.assertEqual((self.work / "combined").read_text(), "payloadpayload")

    @unittest.skipUnless(shutil.which("cmake"), "needs cmake")
    def test_cmake_file_commands(self):
        (self.work / "data").write_text("payload")
        self.rebuild_generated(
            "cmake -E copy data dest; cmake -E create_symlink dest link",
            ["dest", "link"], ["process", "process"])
        self.assertEqual((self.work / "link").read_text(), "payload")

    def test_cross_directory_link(self):
        (self.work / "obj").mkdir()
        (self.work / "link").mkdir()
        (self.work / "x.c").write_text("int main(void) { return 0; }")
        self.trace("sh", "-ec", "gcc -c x.c -o obj/x.o; cd link; gcc ../obj/x.o -o ../app")
        target = self.work / "app"
        recipe = subprocess.check_output([IBUILD, "analyze", "-T", target, "compile.json"],
                                         cwd=self.work)
        self.assertIn(b"gcc -c x.c", recipe)
        target.unlink()
        (self.work / "obj/x.o").unlink()
        subprocess.run(["make", "-f", "-", target], cwd=self.work, input=recipe,
                       check=True, stdout=subprocess.PIPE, timeout=20)
        subprocess.check_call([target])

    def test_temporary_preprocessing(self):
        (self.work / "x.c").write_text("int x;")
        with tempfile.TemporaryDirectory(dir="/tmp") as temp:
            self.trace("gcc", "-E", "x.c", "-o", str(Path(temp) / "x.i"))
            self.trace("gcc", "-c", "x.c", append=True)
            self.trace("gcc", "-E", "x.c", "-o", "saved.i", append=True)
            subprocess.check_call(
                [IBUILD, "analyze", "--compile-commands", "-o", "db.json", "compile.json"],
                cwd=self.work)
            entries = json.loads((self.work / "db.json").read_text())
            self.assertEqual([Path(e["output"]).name for e in entries], ["x.o", "saved.i"])

    def test_exit_status(self):
        self.trace("sh", "-c", "exit 37", status=37)
        self.trace("sh", "-c", "kill -TERM $$", status=143, append=True)
        self.trace("sh", "-c", "false; exit 0")
        (self.work / "bad.c").write_text("int x = ;")
        self.trace("gcc", "-c", "bad.c", status=1)


if __name__ == "__main__":
    unittest.main()
