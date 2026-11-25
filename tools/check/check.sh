#!/usr/bin/env bash
# Runs the checker: the interface, compiled as site/live does it, on every page and through every story,
# then the sources and sizes. Needs wasi-sdk 34 in build/wasi-sdk and mise (for wasmtime).
set -euo pipefail
cd "$(dirname "$0")"
root=../..; bad=0
stb=$(ls -d "$root"/build/kindle-paperwhite-4/buildroot/build/fbink-*/stb)
mkdir -p "$root/.tmp"
"$root/build/wasi-sdk/bin/clang" --target=wasm32-wasip1 -std=c23 -DCHECK -D_GNU_SOURCE -D_WASI_EMULATED_MMAN -D_WASI_EMULATED_SIGNAL \
    -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -isystem "$root/site/live/include" -isystem "$stb" -I"$root/site/live" \
    check.c "$root"/site/live/{panel,disk}.c "$root"/src/runtime/ereaderos-{books,config,device}.c -o "$root/.tmp/check.wasm" \
    --no-wasm-opt -lwasi-emulated-mman -lwasi-emulated-signal -Wl,-z,stack-size=1048576,--initial-memory=33554432
# `check.sh shots DIR`: the touched pages in light and night, and the site's pictures, as PNG in DIR, each named in its header.
if [ "${1:-}" = shots ]; then
    mkdir -p "$2"; mise x wasmtime@latest -- wasmtime run "$root/.tmp/check.wasm" shots > "$2/shots.pgm"
    magick "$2/shots.pgm" "$2/shot-%02d.png"
    i=0; magick "$2/shots.pgm" -format '%c\n' info: | grep . | while read -r name; do
        f=$(printf '%s/shot-%02d.png' "$2" $i); i=$((i + 1))
        case $name in *-night) magick "$f" -negate "$f";; esac # the panel inverts night itself
        mv "$f" "$2/$name.png"
    done
    rm "$2/shots.pgm"; exit
fi
mise x wasmtime@latest -- wasmtime run "$root/.tmp/check.wasm" || bad=1
exit $bad
