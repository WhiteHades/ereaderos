#!/usr/bin/env bash
# Writes the signed update of a release from scripts/release.sh to stdout: the
# one file that Wi-Fi updates, files on the Kindle and scripts/install.sh use.
#   scripts/update.sh SLOT > ereaderos-kindle-paperwhite-4.update
# The signing key is private/keys/update.pem, or the Ed25519 key in UPDATE_KEY.
set -euo pipefail
slot=${1:?usage: scripts/update.sh SLOT}
root=$(cd "$(dirname "$0")/.." && pwd)
rel=$root/build/kindle-paperwhite-4/release/$slot
work=$(mktemp -d "$root/.tmp/update.XXXXXX") && trap 'rm -rf "$work"' EXIT
cd "$rel"
files=(system-* boot/zImage boot/board.dtb boot/initramfs.cpio.zst uboot.env)
{
    echo "device amzn,imx6sll-rex"
    echo "slot $slot"
    echo "version 0.0.1"
    for f in "${files[@]}"; do echo "file $(sha256sum < "$f" | cut -c1-64) $(stat -c %s "$f") ${f##*/}"; done
} > "$work/manifest"
openssl pkeyutl -sign -rawin -inkey "${UPDATE_KEY:-$root/private/keys/update.pem}" -in "$work/manifest" -out "$work/manifest.sig"
tar --format=ustar --mtime=@0 --owner=0 --group=0 --numeric-owner --transform='s|.*/||' -cf - \
    -C "$work" manifest manifest.sig -C "$rel" "${files[@]}"
