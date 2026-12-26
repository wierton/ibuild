# ibuild

Minimal `strace -f`-like build tracer in C++11. It runs a command, follows child
processes, records files each process reads and writes, and provides an analyzer
for the resulting JSON.

```json
[
  {
    "EXE": "/usr/bin/echo",
    "KIND": "process",
    "COMMAND": ["/bin/echo", "hi"],
    "ENV": [],
    "CWD": "/home/user",
    "READ_FILES": ["/etc/ld.so.cache", "/lib/x86_64-linux-gnu/libc.so.6"],
    "WRITE_FILES": ["/dev/stdout"]
  }
]
```

## Build

```bash
make
```

Resulting binary: `build/ibuild`

You can override the compiler and flags in the usual Make way:

```bash
make CXX=g++ EXTRA_CXXFLAGS="-O2"
```

CMakeLists.txt is kept as an optional compatibility path, but the plain
Makefile is the primary build entry.

## Usage

```bash
./build/ibuild -o <Makefile> [--] <command> [args...]
./build/ibuild trace [-o output.json] -- <command> [args...]
./build/ibuild analyze [options] [trace.json]
```

Run a clean build to capture all the commands needed for a later rebuild.
The shortcut passes the trace to the analyzer in memory. It leaves
`compile.json` untouched. A failing command returns its own exit status and
leaves the previous Makefile intact. Use `-o -` to send Make rules to stdout
and build messages to stderr.

```bash
# From a configured project directory outside /tmp
make clean
ibuild -o x.mk make -j4
make clean
make -f x.mk "$PWD/build/app"
```

Use the two subcommands below to retain a trace for multiple analyses or
to select a target with `-T`.

```bash
# Trace to compile.json
./build/ibuild trace -- /bin/echo hi

# Save to file
./build/ibuild trace -o trace.json -- /bin/sh -c 'echo hi && cat /etc/hostname'

# Analyze
./build/ibuild analyze --show-summary
./build/ibuild analyze
./build/ibuild analyze --compile-commands
./build/ibuild analyze --compile-commands --follow-cp
./build/ibuild analyze trace.json
./build/ibuild analyze --target build/app --deps all trace.json
./build/ibuild analyze --target build/app --deps direct trace.json
```

## Notes

- Linux x86_64 only (ptrace + syscall register usage).
- Follows fork/vfork/clone/exec.
- Tracks real read*/write* syscalls (read, pread64, readv, preadv, write, pwrite64, writev, pwritev) and maps FDs to file paths via `/proc/<pid>/fd/<n>`.
- Filters out pipes/sockets/anon in a best-effort way; regular files and device paths are included if visible.
- `EXE` is updated on exec via `/proc/<pid>/exe`. `COMMAND` and environment deltas come from the `execve` entry.
- Compiler driver commands (`gcc`, `g++`, `clang`, `clang++`, `cc`, `c++`, including common target-prefixed names like `x86_64-linux-gnu-gcc`) are emitted as `KIND=compile`. Their internal child processes such as `cc1`, assembler, and linker invocations are folded into the driver entry instead of being analyzed as separate commands.
- `ibuild analyze --compile-commands` writes `compile_commands.json` by default. Add `-o -` to print it to stdout, or `-o <path>` for a custom path.
- `--follow-cp` is opt-in. When enabled, analyze follows files produced by `cp` back to their original source path for Makefile dependencies and `compile_commands.json` source entries.

## Build tools

| Tools | What ibuild records |
| --- | --- |
| GCC, G++, Clang, Clang++, CC, C++, CCEC, Bisheng, ICX, ICPX | A compile entry per driver invocation. Includes common target prefixes, version suffixes, explicit languages, forced headers and linker version scripts. |
| ccache, sccache, distcc, icecc | A launcher immediately followed by a recognized compiler is grouped with its children. Make retains the launcher. The compilation database starts at the compiler. |
| GNU and LLVM binary tools | Assembly, linking, archive creation, indexing, objcopy, strip and elfedit. The invocation name disambiguates aliases such as llvm-ranlib and llvm-ar. |
| Flex, Flex++, lex, Bison, yacc, byacc, M4, re2c, gperf | The generating command owns the files observed in its helper processes. Generated sources, headers and reports share a Make rule. |
| protoc, SWIG, rpcgen, moc, uic, rcc, windres, msgfmt, glib-compile-resources, glib-genmarshal | Generator inputs and outputs come from observed file operations. File-backed stdin and stdout redirects are replayed. |
| cp, mv, install, ln, cat, CMake -E file operations | File transfers, renames, links and concatenation. With --follow-cp the original source determines freshness and the copy is an order-only prerequisite. |
| Make, Ninja, CMake, Meson | The tracer follows child processes. Run the actual build step under ibuild to capture the commands it starts. |

Run `make check` to exercise the available tools. Optional tests are skipped when
their executables are missing. The suite tests ccache locally. Remote workers
and pre-existing daemons can perform work outside the traced process tree.
A cache hit can hide header reads. For complete traces, start with a clean
build and disable compiler caches where practical.

Make replay uses the original working directories, compilers and SDKs. It
requires the same environment and any inputs created before tracing started.
Use GNU Make 4.3 or newer for grouped targets. Shell pipelines, arbitrary
script logic and package installation steps may need the original build system.
