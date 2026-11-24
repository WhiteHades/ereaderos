#!/usr/bin/env bash
# Compiles the interface for the page: site/src/assets/live/ereaderos.wasm.
# Needs wasi-sdk 34 in build/wasi-sdk, FBInk's stb headers from a system build, and mise (for wasm-opt).
set -euo pipefail
cd "$(dirname "$0")"
root=../..; out=../src/assets/live; mkdir -p "$out" "$root/.tmp"
stb=$(ls -d "$root"/build/kindle-paperwhite-4/buildroot/build/fbink-*/stb)
"$root/build/wasi-sdk/bin/clang" --target=wasm32-wasip1 -mexec-model=reactor -std=c23 -D_GNU_SOURCE -D_WASI_EMULATED_MMAN -D_WASI_EMULATED_SIGNAL \
    -O2 -flto -Wall -Wextra -Wno-unused-function -Wno-unused-variable -Wno-unused-parameter -fno-math-errno -isystem include -isystem "$stb" -I. \
    live.c panel.c disk.c "$root"/src/runtime/ereaderos-{ui,books,config,device}.c -o "$root/.tmp/live.wasm" \
    --no-wasm-opt -lwasi-emulated-mman -lwasi-emulated-signal -Wl,--lto-O3,--gc-sections,--strip-all,-z,stack-size=262144,--initial-memory=16777216
mise x aqua:WebAssembly/binaryen@133 -- wasm-opt -O3 --enable-bulk-memory --enable-sign-ext --enable-nontrapping-float-to-int --enable-mutable-globals --strip-producers "$root/.tmp/live.wasm" -o "$out/ereaderos.wasm"
ls -l "$out/ereaderos.wasm"
