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
version=$(sed -n 's/^VERSION_ID=//p' <(debugfs -R "cat /usr/lib/os-release" "$rel"/system-*.ext4 2>/dev/null))
rm -rf "$work" && mkdir -p "$work" "$out"
cp -r "$root/src/install/extensions" "$work/"
p=$work/extensions/ereaderos/payload
mkdir -p "$p/boot"
cp "$rel"/system-*.ext4 "$rel/uboot.env" "$root/src/install/defaults.env" "$p/"
cp "$rel"/boot/{zImage,board.dtb,initramfs.cpio.zst} "$p/boot/"
debugfs -R "cat /usr/bin/ereaderos" "$rel"/system-*.ext4 > "$p/ereaderosctl" 2>/dev/null
chmod 755 "$p/ereaderosctl"
echo "$slot" > "$p/slot"
(cd "$p" && sha256sum system-*.ext4 uboot.env defaults.env slot ereaderosctl boot/* > SHA256SUMS)
# A fixed name, so releases/latest/download/ereaderos-kindle-paperwhite-4.zip always works;
# the version is inside, in the extension.
zip="$out/ereaderos-kindle-paperwhite-4.zip"
rm -f "$zip"
(cd "$work" && find . -exec touch -h -d @0 {} + && zip -q -X -r -9 "$zip" extensions)
rm -rf "$work"
sha256sum "$zip" | sed "s|$out/||" > "$zip.sha256"
ls -la "$zip"
