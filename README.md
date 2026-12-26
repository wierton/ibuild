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
