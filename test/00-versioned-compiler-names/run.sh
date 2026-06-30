#!/bin/sh
set -eu

OUT_DIR="${1:-out/00}"
mkdir -p "$OUT_DIR/bin" "$OUT_DIR/work"

GCC_MAJOR="$(gcc -dumpversion | sed 's/[.].*//')"
GCC_TRIPLE="$(gcc -dumpmachine)"
REAL_CC=""
for candidate in \
	"/usr/bin/${GCC_TRIPLE}-gcc-${GCC_MAJOR}" \
	"/usr/bin/gcc-${GCC_MAJOR}" \
	"/usr/bin/${GCC_TRIPLE}-gcc" \
	"/usr/bin/gcc"
do
	if [ -x "$candidate" ]; then
		REAL_CC="$candidate"
		break
	fi
done
if [ -z "$REAL_CC" ]; then
	echo "failed to find a real gcc driver under /usr/bin" >&2
	exit 1
fi

for name in gcc-12 clang-18 x86_64-linux-gnu-gcc-12 aarch64-linux-gnu-clang++-18; do
	ln -sf "$REAL_CC" "$OUT_DIR/bin/$name"
done

cat > "$OUT_DIR/work/main.c" <<'SRC'
int main(void) {
	return 0;
}
SRC

rm -f "$OUT_DIR/trace.json"
append=""
for name in gcc-12 clang-18 x86_64-linux-gnu-gcc-12 aarch64-linux-gnu-clang++-18; do
	PATH="$PWD/$OUT_DIR/bin:$PATH" ../../build/ibuild trace $append -o "$OUT_DIR/trace.json" -- "$name" -c "$OUT_DIR/work/main.c" -o "$OUT_DIR/work/$name.o"
	append="-a"
done
../../build/ibuild analyze --show-summary "$OUT_DIR/trace.json"
