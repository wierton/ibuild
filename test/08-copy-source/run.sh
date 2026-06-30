#!/bin/sh
set -eu

cd "$(dirname "$0")"

OUT_DIR="${1:-../out/08}"
TRACE="$OUT_DIR/trace.json"
NO_FOLLOW="$OUT_DIR/compile_commands.no-follow.json"
FOLLOW="$OUT_DIR/compile_commands.follow.json"
MAKE_FOLLOW="$OUT_DIR/follow.mk"

mkdir -p "$OUT_DIR"
rm -f "$TRACE" "$NO_FOLLOW" "$FOLLOW" "$MAKE_FOLLOW"

../../build/ibuild trace -o "$TRACE" -- make clean all
../../build/ibuild analyze --compile-commands -o "$NO_FOLLOW" "$TRACE"
../../build/ibuild analyze --compile-commands --follow-cp -o "$FOLLOW" "$TRACE"
../../build/ibuild analyze --follow-cp "$TRACE" > "$MAKE_FOLLOW"

ROOT="$(pwd)"

require_contains() {
	file="$1"
	text="$2"
	if ! grep -F "$text" "$file" >/dev/null; then
		echo "missing expected text in $file: $text" >&2
		exit 1
	fi
}

require_not_contains() {
	file="$1"
	text="$2"
	if grep -F "$text" "$file" >/dev/null; then
		echo "unexpected text in $file: $text" >&2
		exit 1
	fi
}

require_contains "$NO_FOLLOW" "$ROOT/build/direct.c"
require_contains "$NO_FOLLOW" "$ROOT/build/chain2.c"
require_contains "$NO_FOLLOW" "$ROOT/build/copies/dir_main.c"
require_contains "$NO_FOLLOW" "$ROOT/build/multi_a.c"
require_contains "$NO_FOLLOW" "$ROOT/build/header_main.c"
require_contains "$NO_FOLLOW" "$ROOT/build/tree_copy/tree_main.c"

require_contains "$FOLLOW" "$ROOT/src/main.c"
require_contains "$FOLLOW" "$ROOT/src/chain.c"
require_contains "$FOLLOW" "$ROOT/src/dir_main.c"
require_contains "$FOLLOW" "$ROOT/src/multi_a.c"
require_contains "$FOLLOW" "$ROOT/src/multi_b.c"
require_contains "$FOLLOW" "$ROOT/src/header_main.c"
require_contains "$FOLLOW" "$ROOT/src/tree/tree_main.c"
require_not_contains "$FOLLOW" "\"file\": \"$ROOT/build/direct.c\""
require_not_contains "$FOLLOW" "\"file\": \"$ROOT/build/chain2.c\""
require_not_contains "$FOLLOW" "\"file\": \"$ROOT/build/tree_copy/tree_main.c\""

require_contains "$MAKE_FOLLOW" "$ROOT/src/main.c"
require_contains "$MAKE_FOLLOW" "$ROOT/src/chain.c"
require_contains "$MAKE_FOLLOW" "$ROOT/src/dir_main.c"
require_contains "$MAKE_FOLLOW" "$ROOT/src/multi_a.c"
require_contains "$MAKE_FOLLOW" "$ROOT/src/multi_b.c"
require_contains "$MAKE_FOLLOW" "$ROOT/src/header_main.c"
require_contains "$MAKE_FOLLOW" "$ROOT/src/include/copied.h"
require_contains "$MAKE_FOLLOW" "$ROOT/src/tree/tree_main.c"
require_contains "$MAKE_FOLLOW" "$ROOT/src/tree/include/tree.h"
require_not_contains "$MAKE_FOLLOW" "$ROOT/build/header_main.c"
require_not_contains "$MAKE_FOLLOW" "$ROOT/build/include/copied.h"
require_not_contains "$MAKE_FOLLOW" "$ROOT/build/tree_copy/tree_main.c"
require_not_contains "$MAKE_FOLLOW" "$ROOT/build/tree_copy/include/tree.h"

echo "copy-source stress test passed"
