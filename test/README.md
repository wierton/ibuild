# ibuild manual test projects

Build `ibuild` first:

```bash
make -C ..
```

Run `make -C .. check` for the automated regression suite. It needs Python 3,
GCC, GNU Make, ar and ranlib. Use a checkout outside `/tmp` because analysis
filters temporary compiler artifacts under that directory. The suite creates
and removes its own working directories.

Run examples from this directory.
Plain `ibuild trace ...` writes `compile.json`; the examples below use `-o`
so each test keeps its trace under `out/`.

## 01-gcc-single

Direct compiler invocation. This should produce one `KIND=compile` entry, with
compiler internals folded into it.

```bash
rm -rf out/01
mkdir -p out/01
../build/ibuild trace -o out/01/trace.json -- gcc -c 01-gcc-single/hello.c -o out/01/hello.o
../build/ibuild analyze --show-summary out/01/trace.json
../build/ibuild analyze --show-execs out/01/trace.json
```

## 02-make-static-lib

Makefile project with two object files and a static library.

```bash
rm -rf out/02
mkdir -p out/02
../build/ibuild trace -o out/02/trace.json -- make -C 02-make-static-lib clean all
../build/ibuild analyze --show-summary out/02/trace.json
../build/ibuild analyze --show-tops out/02/trace.json
../build/ibuild analyze out/02/trace.json
../build/ibuild analyze --target calc --deps all out/02/trace.json
../build/ibuild analyze --target calc --deps direct out/02/trace.json
```

## 03-cmake-app

CMake project with a library and executable.

```bash
rm -rf out/03 03-cmake-app/build
mkdir -p out/03
../build/ibuild trace -o out/03/configure.json -- cmake -S 03-cmake-app -B 03-cmake-app/build
../build/ibuild trace -a -o out/03/configure.json -- cmake --build 03-cmake-app/build -j
../build/ibuild analyze --show-summary out/03/configure.json
../build/ibuild analyze --show-tops out/03/configure.json
```

## 04-clang-if-available

Direct clang invocation. Skip this if `clang` is not installed.

```bash
rm -rf out/04
mkdir -p out/04
../build/ibuild trace -o out/04/trace.json -- clang -c 04-clang-if-available/hello.c -o out/04/hello.o
../build/ibuild analyze --show-summary out/04/trace.json
```

## 05-make-shared-system-libs

Makefile project with:

- multiple object files
- a static library
- a shared library
- an executable linked against the local libraries
- system libraries `libm` and `libdl`

```bash
rm -rf out/05
mkdir -p out/05
../build/ibuild trace -o out/05/trace.json -- make -C 05-make-shared-system-libs clean all
../build/ibuild analyze --show-summary out/05/trace.json
../build/ibuild analyze --show-tops out/05/trace.json
../build/ibuild analyze out/05/trace.json
../build/ibuild analyze --target app --deps all out/05/trace.json
```

## 06-cmake-cpp-libs

CMake C++ project with:

- a static library
- a shared library
- an executable
- C++ standard library usage
- `Threads::Threads`

```bash
rm -rf out/06 06-cmake-cpp-libs/build
mkdir -p out/06
../build/ibuild trace -o out/06/trace.json -- cmake -S 06-cmake-cpp-libs -B 06-cmake-cpp-libs/build
../build/ibuild trace -a -o out/06/trace.json -- cmake --build 06-cmake-cpp-libs/build -j
../build/ibuild analyze --show-summary out/06/trace.json
../build/ibuild analyze --show-tops out/06/trace.json
```

## 00-versioned-compiler-names

Checks versioned compiler command names such as `gcc-12`, `clang-18`, and
target-prefixed names. The script creates local symlinks to the installed `gcc`
so the command name is what `ibuild trace` sees.

```bash
rm -rf out/00
(cd 00-versioned-compiler-names && sh run.sh ../out/00)
```

## 07-binutils-elf

Makefile project using common ELF post-processing commands:

- `objcopy --only-keep-debug`
- `strip --strip-debug`
- `objcopy --add-gnu-debuglink`
- direct `as`
- direct `ld`

```bash
rm -rf out/07
mkdir -p out/07
../build/ibuild trace -o out/07/trace.json -- make -C 07-binutils-elf clean all
../build/ibuild analyze --show-summary out/07/trace.json
../build/ibuild analyze out/07/trace.json
../build/ibuild analyze --target tool.final --deps all out/07/trace.json
```

## 08-copy-source

Checks opt-in copy-source resolution for builds that copy source files to an
intermediate directory before compiling them.
The stress script covers single-file copies, chained copies, copying several
files into a directory, copied headers, and recursive directory copies.

```bash
rm -rf out/08 08-copy-source/build
mkdir -p out/08
../build/ibuild trace -o out/08/trace.json -- make -C 08-copy-source clean all
../build/ibuild analyze --compile-commands -o - out/08/trace.json
../build/ibuild analyze --compile-commands --follow-cp -o - out/08/trace.json
../build/ibuild analyze --follow-cp out/08/trace.json
08-copy-source/run.sh
```
