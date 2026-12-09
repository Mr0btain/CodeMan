#!/bin/sh
# Rebuilds the test extensions (tests/extensions/*.wasm): the C ones here, from their sources and sdk/wit, and the
# SDK's templates (sdk/templates/), whose components the tests run too.
# Needs the WASI SDK (24 or newer, for wasm32-wasip2) and wit-bindgen; for the Rust template, cargo with the
# wasm32-wasip2 target (skipped without it):
#   WASI_SDK=/path/to/wasi-sdk WIT_BINDGEN=/path/to/wit-bindgen tests/extensions/build.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
sdk="$here/../../sdk"
wit="$sdk/wit"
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

# The templates, each built in a copy so the SDK's folders stay clean
work=$(mktemp -d)
cp -R "$sdk/templates/cpp" "$work/cpp"
cmake -S "$work/cpp" -B "$work/cpp/build" -DCMAKE_TOOLCHAIN_FILE="$WASI_SDK/share/cmake/wasi-sdk-p2.cmake" \
    -DWASI_SDK_PREFIX="$WASI_SDK" -DWIT_BINDGEN="$(command -v "$WIT_BINDGEN")" >/dev/null
cmake --build "$work/cpp/build" >/dev/null
cp "$work/cpp/extension.wasm" "$here/wordcount-cpp.wasm"
echo "$here/wordcount-cpp.wasm"
if command -v cargo >/dev/null && rustc --print target-libdir --target wasm32-wasip2 >/dev/null 2>&1 &&
    [ -d "$(rustc --print target-libdir --target wasm32-wasip2)" ]; then
    cp -R "$sdk/templates/rust" "$work/rust"
    (cd "$work/rust" && cargo build --quiet --release --target wasm32-wasip2)
    cp "$work/rust/target/wasm32-wasip2/release/wordcount.wasm" "$here/wordcount-rust.wasm"
    echo "$here/wordcount-rust.wasm"
else
    echo "skipped the Rust template: no cargo with the wasm32-wasip2 target" >&2
fi
rm -rf "$work"
