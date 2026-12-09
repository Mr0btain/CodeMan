#!/bin/sh
# Rebuilds grammar/tree-sitter-zig.wasm, and takes the grammar's highlights and folds queries, from tree-sitter-zig
# at the tag below. Needs git and the WASI SDK (34 is what tree-sitter's own CLI uses):
#   WASI_SDK=/path/to/wasi-sdk sdk/samples/zig/build-grammar.sh
# The same steps build any tree-sitter grammar: its src/parser.c, and src/scanner.c if it has one.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tag=v1.1.2
: "${WASI_SDK:?set WASI_SDK to the WASI SDK folder}"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$tag" https://github.com/tree-sitter-grammars/tree-sitter-zig.git "$work/zig"
cd "$work/zig/src"
scanner=
[ -f scanner.c ] && scanner=scanner.c
# The flags tree-sitter's CLI uses (tree-sitter build --wasm): a position-independent module with no libc, that
# exports the language function and imports what it needs from tree-sitter
"$WASI_SDK/bin/clang" --target=wasm32-wasip1 -fPIC -shared -Os -fno-exceptions -fvisibility=hidden -nostdlib \
    -Wl,--export=tree_sitter_zig -Wl,--allow-undefined -Wl,--no-entry \
    -I . -o "$here/grammar/tree-sitter-zig.wasm" parser.c $scanner
cp ../queries/highlights.scm ../queries/folds.scm "$here/queries/"
echo "$here/grammar/tree-sitter-zig.wasm"
