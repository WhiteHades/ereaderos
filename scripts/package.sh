#!/usr/bin/env bash
# Builds the download for owners from a release of scripts/release.sh: a ZIP
# whose extensions folder goes on the Kindle, where KUAL lists ereaderOS.
#   scripts/package.sh SLOT
set -euo pipefail
slot=${1:?usage: scripts/package.sh SLOT}
root=$(cd "$(dirname "$0")/.." && pwd)
rel=$root/build/kindle-paperwhite-4/release/$slot
work=$root/.tmp/package-$slot
out=$root/build/kindle-paperwhite-4/package
rm -rf "$work" && mkdir -p "$work" "$out"
cp -r "$root/src/install/extensions" "$work/"
cp "$root/src/runtime/ereaderos-probe" "$work/extensions/ereaderos/bin/probe.sh" # one probe, for KUAL and ereaderosctl
p=$work/extensions/ereaderos/payload
mkdir -p "$p/boot"
cp "$rel"/system-* "$rel/uboot.env" "$rel/ereaderosctl" "$root/src/install/defaults.env" "$p/"
cp "$rel"/boot/{zImage,board.dtb,initramfs.cpio.zst} "$p/boot/"
echo "$slot" > "$p/slot"
(cd "$p" && sha256sum system-* uboot.env defaults.env slot ereaderosctl boot/* > SHA256SUMS)
# A fixed name, so releases/latest/download/ereaderos-kindle-paperwhite-4.zip always works;
# the version is inside, in the extension.
zip="$out/ereaderos-kindle-paperwhite-4.zip"
rm -f "$zip"
(cd "$work" && find . -exec touch -h -d @0 {} + && zip -q -X -r -9 "$zip" extensions)
rm -rf "$work"
sha256sum "$zip" | sed "s|$out/||" > "$zip.sha256"
ls -la "$zip"
