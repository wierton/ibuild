"""Exercise the built tracer with real processes, outside filtered /tmp."""
import json
from pathlib import Path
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
