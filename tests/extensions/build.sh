#!/bin/sh
# Rebuilds the test extensions (tests/extensions/*.wasm) from their C sources and sdk/wit.
# Needs the WASI SDK (24 or newer, for wasm32-wasip2) and wit-bindgen:
#   WASI_SDK=/path/to/wasi-sdk WIT_BINDGEN=/path/to/wit-bindgen tests/extensions/build.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
wit="$here/../../sdk/wit"
: "${WASI_SDK:?set WASI_SDK to the WASI SDK folder}"
: "${WIT_BINDGEN:=wit-bindgen}"
for dir in "$here"/*/; do
    name=$(basename "$dir")
    gen=$(mktemp -d)
    "$WIT_BINDGEN" c "$wit" --world extension --out-dir "$gen" >/dev/null
    "$WASI_SDK/bin/clang" --target=wasm32-wasip2 -Os -s -mexec-model=reactor -I"$gen" \
        "$dir"/*.c "$gen/extension.c" "$gen/extension_component_type.o" \
        -o "$here/$name.wasm"
    rm -rf "$gen"
    echo "$here/$name.wasm"
done
