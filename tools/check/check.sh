#!/usr/bin/env bash
# Runs the checker: the interface, compiled as site/live does it, on every page and through every story,
# then the sources and sizes. Needs wasi-sdk 34 in build/wasi-sdk and mise (for wasmtime).
# The pages of each bar and text size and the stories run as ten processes side by side. A run whose
# inputs and tools match the last pass is that pass: it is not run again.
set -euo pipefail
cd "$(dirname "$0")"
root=../..; bad=0
run() { mise x wasmtime@51.0.0 -- wasmtime run "$root/.tmp/check.wasm" "$@"; }
stb=$(ls -d "$root"/build/kindle-paperwhite-4/buildroot/build/fbink-*/stb)
mkdir -p "$root/.tmp"
board=$(mktemp "$root/.tmp/board.XXXXXX")
trap 'rm -f "$board"' EXIT
dtc -q -I dts -O dtb -o "$board" "$root/kernel/kindle-paperwhite-4/board.dts"
gpio4=$(fdtget -t u "$board" /soc/bus@2000000/gpio@20a8000 phandle)
switch=/cover/cover-switch
if [ "$(fdtget -t u "$board" "$switch" gpios)" != "$gpio4 14 0" ] ||
   [ "$(fdtget -t u "$board" "$switch" wakeup-event-action)" != 2 ] ||
   [ "$(fdtget -t x "$board" /soc/bus@2000000/pinctrl@20e0000/covergrp fsl,pins)" != "1c4 48c 0 5 0 100b0" ] ||
   ! fdtget "$board" "$switch" wakeup-source >/dev/null; then
    echo "Paperwhite 4 cover must wake on GPIO4_IO14 (ECSPI2_MISO), active high" >&2
    exit 1
fi
key=$( { find . "$root/site/live" "$root/src/runtime" "$stb" -type f -print0 | sort -z | xargs -0 sha256sum
         "$root/build/wasi-sdk/bin/clang" --version; mise x wasmtime@51.0.0 -- wasmtime --version
         find "$root/build/wasi-sdk/bin" "$root/build/wasi-sdk/share/wasi-sysroot/lib" "$root/build/wasi-sdk/share/wasi-sysroot/include" -printf '%p %s %T@\n' | sort; } | sha256sum)
pass="$root/.tmp/check.pass"
if [ "${1:-}" != shots ] && [ -f "$pass" ] && [ "$(head -1 "$pass")" = "$key" ]; then tail -1 "$pass"; exit 0; fi
"$root/build/wasi-sdk/bin/clang" --target=wasm32-wasip1 -std=c23 -DCHECK -D_GNU_SOURCE -D_WASI_EMULATED_MMAN -D_WASI_EMULATED_SIGNAL \
    -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -isystem "$root/site/live/include" -isystem "$stb" -I"$root/site/live" \
    check.c "$root"/site/live/{panel,disk}.c "$root"/src/runtime/ereaderos-{books,config,device}.c -o "$root/.tmp/check.wasm.new" \
    --no-wasm-opt -lwasi-emulated-mman -lwasi-emulated-signal -Wl,-z,stack-size=1048576,--initial-memory=33554432
mv -f "$root/.tmp/check.wasm.new" "$root/.tmp/check.wasm"
# `check.sh shots DIR`: the touched pages in light and night, and the site's pictures, as PNG in DIR, each named in its header.
if [ "${1:-}" = shots ]; then
    mkdir -p "$2"; run shots > "$2/shots.pgm"
    magick "$2/shots.pgm" "$2/shot-%02d.png"
    i=0; magick "$2/shots.pgm" -format '%c\n' info: | grep . | while read -r name; do
        f=$(printf '%s/shot-%02d.png' "$2" $i); i=$((i + 1))
        case $name in *-night) magick "$f" -negate "$f";; esac # the panel inverts night itself
        mv "$f" "$2/$name.png"
    done
    rm "$2/shots.pgm"; exit
fi
out=$(mktemp -d)
for k in $(seq 0 9); do run part "$k" 10 > "$out/$k" 2>&1 & done
for k in $(seq 0 9); do wait -n || bad=1; done
pages=0 stories=0 wrong=0
for k in $(seq 0 9); do
    grep -v '^part ' "$out/$k" || true
    read -r _ p s w < <(grep '^part ' "$out/$k" || echo "part 0 0 1")
    pages=$((pages + p)) stories=$((stories + s)) wrong=$((wrong + w))
done
rm -rf "$out"
line="$pages pages at three text sizes and three bars, $stories stories, $wrong wrong"
echo "$line"
[ "$bad$wrong" = 00 ] && printf '%s\n%s\n' "$key" "$line" > "$pass"
exit $(( bad || wrong > 0 ))
