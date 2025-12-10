# ibuild_trace

Minimal `strace -f`-like tracer in C++17 that runs a command, follows child processes, and records which files each process actually reads and writes. Outputs a JSON array like:

```json
[
  {
    "EXE": "/usr/bin/echo",
    "command": ["/bin/echo", "hi"],
    "env": ["PATH=/usr/bin:..."],
    "CWD": "/home/user",
    "READ_FILES": ["/etc/ld.so.cache", "/lib/x86_64-linux-gnu/libc.so.6"],
    "WRITE_FILES": ["/dev/stdout"]
  }
]
```

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Resulting binary: `build/ibuild_trace`

## Usage

```bash
./build/ibuild_trace [-o output.json] -- <command> [args...]
```

Examples:

```bash
# Print to stdout
./build/ibuild_trace -- /bin/echo hi

# Save to file
./build/ibuild_trace -o trace.json -- /bin/sh -c 'echo hi && cat /etc/hostname' 
```

## Notes

- Linux x86_64 only (ptrace + syscall register usage).
- Follows fork/vfork/clone/exec.
- Tracks real read*/write* syscalls (read, pread64, readv, preadv, write, pwrite64, writev, pwritev) and maps FDs to file paths via `/proc/<pid>/fd/<n>`.
- Filters out pipes/sockets/anon in a best-effort way; regular files and device paths are included if visible.
- `EXE` is updated on exec via `/proc/<pid>/exe`. `command` and `env` come from the `execve` entry.

*** End Patch***  }``` ***!

