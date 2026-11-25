#!/usr/bin/env bash
# Records what the Kindle's panel shows: start, do things on the device, then stop.
#   scripts/record.sh start
#   scripts/record.sh stop OUT_DIR    the video (panel.mp4), a picture per change and a log of refreshes
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
case ${1:-} in
start) "$root/scripts/kindle.py" 'ereaderosctl record on' ;;
stop)
    out=${2:?OUT_DIR}; mkdir -p "$out"
    "$root/scripts/kindle.py" 'ereaderosctl record off'
    "$root/scripts/kindle.py" 'cat /run/ereaderos/record.kept; rm -f /run/ereaderos/record.kept' > "$out/panel.rec"
    cc -std=c23 -O2 -Wall -Wextra -Werror -o "$root/.tmp/frames" "$root/tools/record/frames.c"
    "$root/.tmp/frames" "$out/panel.rec" "$out" > "$out/refreshes.txt"
    for p in "$out"/*.pgm; do magick "$p" -resize 50% "${p%.pgm}.png" && rm "$p"; done
    ls "$out" | head ;;
*) echo "usage: scripts/record.sh start | stop OUT_DIR" >&2; exit 2 ;;
esac
