#!/usr/bin/env bash
# The release gate: a slot from scripts/release.sh plays a new owner's first book in the simulator
# (ereader-simulator, beside this project), on a fresh disk, before it may go on the Kindle.
# Every device the simulator boots plays it; the Paperwhite 4 is the one it boots today.
#   scripts/gate.sh SLOT
set -euo pipefail
slot=${1:?usage: scripts/gate.sh SLOT}
root=$(cd "$(dirname "$0")/.." && pwd)
sim=${EREADER_SIMULATOR:-$root/../ereader-simulator}
[ -d "$sim/stories" ] || { echo "no simulator at $sim: clone ereader-simulator beside this project" >&2; exit 1; }
out=$root/.tmp/gate/$slot
rm -rf -- "$root/.tmp/gate/$slot" && mkdir -p "$out"
if (cd "$sim" && cargo run --release -q -- --release "$root/build/kindle-paperwhite-4/release/$slot" --books build/books --fresh \
        story stories/ereaderos/first-book.story "$out") > "$out/log" 2>&1; then
    echo "$slot passed the simulator: $(tail -1 "$out/log")"
else
    tail -3 "$out/log" >&2; echo "$slot failed the simulator: its pictures are in $out" >&2; exit 1
fi
