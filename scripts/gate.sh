#!/usr/bin/env bash
# The release gate: a slot from scripts/release.sh plays every reader's story in the simulator
# (ereader-simulator, beside this project), each on a fresh disk, before it may go on the Kindle: a new
# owner's first book, a look around. Every device the simulator boots plays them; the Paperwhite 4 is the
# one it boots today.
#   scripts/gate.sh SLOT
set -euo pipefail
slot=${1:?usage: scripts/gate.sh SLOT}
root=$(cd "$(dirname "$0")/.." && pwd)
sim=${EREADER_SIMULATOR:-$root/../ereader-simulator}
[ -d "$sim/stories" ] || { echo "no simulator at $sim: clone ereader-simulator beside this project" >&2; exit 1; }
out=$root/.tmp/gate/$slot
rm -rf -- "$root/.tmp/gate/$slot" && mkdir -p "$out"
# Every story of a reader's (the site's pictures are not one), one after another, each on a fresh disk;
# a simulator with none passes nothing.
played=0
for story in "$sim"/stories/ereaderos/*.story; do
    name=$(basename "$story" .story)
    [ "$name" = site ] && continue
    mkdir -p "$out/$name"
    if (cd "$sim" && cargo run --release -q -- --release "$root/build/kindle-paperwhite-4/release/$slot" --books build/books --fresh \
            story "$story" "$out/$name") > "$out/$name/log" 2>&1; then
        echo "$slot passed the simulator's $name story: $(tail -1 "$out/$name/log")"; played=$((played + 1))
    else
        tail -3 "$out/$name/log" >&2; echo "$slot failed the simulator's $name story: its pictures are in $out/$name" >&2; exit 1
    fi
done
[ "$played" -gt 0 ] || { echo "the simulator at $sim has no reader story: $slot is not checked" >&2; exit 1; }
