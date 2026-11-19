#!/bin/sh
# Buildroot strips and rewrites the RPATH of every target binary on each build,
# which changes KOReader's prebuilt binaries again on every rebuild. KOReader
# ships its binaries exactly as released: smaller, and checkable upstream.
set -eu
src=$(echo "$BUILD_DIR"/koreader-ereaderos-*/koreader)
cd "$src"
find . -type f \( -perm -u+x -o -name '*.so*' \) | while read -r file; do
    [ -e "$1/opt/koreader/$file" ] && cp -p "$file" "$1/opt/koreader/$file"
done
