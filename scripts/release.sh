#!/usr/bin/env bash
# Builds one ereaderOS release for the Kindle Paperwhite 4 into
# build/kindle-paperwhite-4/release/SLOT: the read-only system image, the boot
# files and the U-Boot slot that loads them. No root needed (fakeroot).
#   scripts/release.sh SLOT
set -euo pipefail
slot=${1:?usage: scripts/release.sh SLOT}
[[ $slot =~ ^[a-z][a-z0-9]{0,15}$ ]] || { echo "slot: lowercase letters and digits" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
k=$root/build/kindle-paperwhite-4
out=$k/release/$slot
work=$root/.tmp/release-$slot
tc=$root/build/c23-toolchain-v2/arm-kindlehf-linux-gnueabihf
fbink=$k/work/rootfs/rootfs-native-reading-ui-system-v3-output/objects/host/arm-buildroot-linux-gnueabihf/sysroot/usr
base=$k/images/native-pmic-rtc-v1/image/system.ext4
kernel=$k/candidates/unix-runtime-v1/kernel/zImage
dtb=$root/private/boot/native-pmic-rtc-v1/payload/wrapper.dtb
initrd_base=$root/private/boot/native-pmic-rtc-v1/initramfs.cpio
modules=$k/work/kernel/pmic-system-sleep-v1/build/external-source/drivers/mfd
access=$root/private/access/kindle-paperwhite-4
release=7.2.9-ereaderos-native-display1
export SOURCE_DATE_EPOCH=0 E2FSPROGS_FAKE_TIME=1 LC_ALL=C TZ=UTC

rm -rf "$work" "$out"
mkdir -p "$work" "$out/boot"
cc="/usr/bin/clang-23 --target=arm-kindlehf-linux-gnueabihf --sysroot=$tc/arm-kindlehf-linux-gnueabihf/sysroot"
cc+=" --gcc-toolchain=$tc --ld-path=$tc/bin/arm-kindlehf-linux-gnueabihf-ld -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard"
# fsck.fat (dosfstools 4.2, the version Buildroot pins) repairs an unclean user partition.
fsck=$k/work/dosfstools-4.2/src/fsck.fat
if [ ! -x "$fsck" ]; then
    tarball=$root/build/downloads/dosfstools/dosfstools-4.2.tar.gz
    mkdir -p "${tarball%/*}"
    [ -f "$tarball" ] || curl -sSL -o "$tarball" https://github.com/dosfstools/dosfstools/releases/download/v4.2/dosfstools-4.2.tar.gz
    echo "64926eebf90092dca21b14259a5301b7b98e7b1943e8a201c7d726084809b527  $tarball" | sha256sum -c --quiet
    rm -rf "$k/work/dosfstools-4.2" && tar -xzf "$tarball" -C "$k/work"
    ( cd "$k/work/dosfstools-4.2" && CC="$cc" ./configure --host=arm-linux-gnueabihf --without-udev \
        --disable-compat-symlinks CFLAGS="-Os -D_FILE_OFFSET_BITS=64" LDFLAGS="-s" >/dev/null && make -s -C src fsck.fat )
fi
make -s -C "$root/src/runtime" clean
make -s -C "$root/src/runtime" CC="$cc" CFLAGS="-O2 -flto" LDFLAGS="-flto -s" FBINK="$fbink"

fakeroot -s "$work/owners" -- bash -euo pipefail -c '
work=$1 base=$2 root=$3 modules=$4 release=$5
tree=$work/system
mkdir "$tree"
debugfs -R "rdump / $tree" "$base" 2>/dev/null
[ -x "$tree/sbin/init" ] || { echo "base image has no /sbin/init" >&2; exit 1; }
# The previous runtime, its launch scripts and services this system no longer runs.
rm -rf "$tree"/usr/bin/ereaderos-* "$tree"/usr/bin/bookos-* "$tree"/bin/ereaderos-* \
    "$tree"/usr/lib/ereaderos "$tree"/usr/share/ereaderos "$tree"/etc/ereaderos-terminal.profile \
    "$tree"/etc/init.d/S01syslogd "$tree"/etc/init.d/S02klogd "$tree"/etc/init.d/S40network \
    "$tree"/usr/share/licenses/ereaderos-* "$tree"/lib/modules/$release/bd71827*.ko
# English only: KOReader carries every interface translation in l10n.
find "$tree/opt/koreader/l10n" -mindepth 1 -maxdepth 1 -type d -exec rm -rf {} +
make -s -C "$root/src/runtime" install DESTDIR="$tree"
persistent=$root/platform/buildroot/package/ereaderos-apps/persistent
install -m 0644 "$persistent/etc/inittab" "$tree/etc/inittab"
install -m 0644 "$persistent/etc/fstab" "$tree/etc/fstab"
install -m 0755 "$persistent/usr/bin/ereaderos-boot" "$tree/usr/bin/ereaderos-boot"
install -D -m 0644 "$root/src/runtime/COPYING" "$tree/usr/share/licenses/ereaderos/COPYING"
# KOReader entry with the ereaderOS reading state, fonts, touch and battery hooks.
luajit -e "package.path=\"$root/platform/buildroot/package/koreader-ereaderos/?.lua;\"..package.path
  local M = require(\"reader-source\")
  local f = assert(io.open(\"$tree/opt/koreader/reader.lua\")); local s = f:read(\"*a\"); f:close()
  f = assert(io.open(\"$tree/opt/koreader/ereaderos-reader-main.lua\", \"w\")); f:write(M.transform(s)); f:close()"
chown -R 0:0 "$tree"
find "$tree" -exec touch -h -d @0 {} +
size=$(( ($(du -sk --apparent-size "$tree" | cut -f1) * 115 / 100 / 1024 + 8) ))
mke2fs -q -t ext4 -O ^has_journal,^metadata_csum_seed -b 4096 -L ereaderos \
    -U 6e7f0000-0000-4000-8000-000000000001 -E hash_seed=6e7f0000-0000-4000-8000-000000000002,root_owner=0:0 \
    -d "$tree" "$work/system.ext4" "${size}M"
e2fsck -fn "$work/system.ext4" >/dev/null

# Initramfs: BusyBox and glibc from the proven boot, the PMIC drivers and the keys.
ird=$work/initramfs
mkdir -p "$ird"/{bin,lib,dev,proc,sys,run,newroot,mnt/us,modules,etc/ereaderos}
( cd "$work" && mkdir base-initrd && cd base-initrd && cpio -idm --quiet < "$6" )
cp -a "$work"/base-initrd/bin/busybox "$ird/bin/"
for lib in ld-2.20.so ld-linux-armhf.so.3 libc-2.20.so libc.so.6 libresolv-2.20.so libresolv.so.2; do
    cp -a "$work/base-initrd/lib/$lib" "$ird/lib/"
done
install -m 0755 "$8" "$ird/bin/fsck.fat"
install -m 0644 "$modules/bd71827.ko" "$ird/modules/bd71827.ko"
install -m 0644 "$work/base-initrd/modules/bd71827-regulator.ko" "$ird/modules/"
install -m 0755 "$root/kernel/kindle-paperwhite-4/native/boot/init" "$ird/init"
install -m 0600 "$7/host-key" "$7/authorized_keys" "$ird/etc/ereaderos/"
mknod -m 600 "$ird/dev/console" c 5 1
chown -R 0:0 "$ird"
find "$ird" -exec touch -h -d @0 {} +
( cd "$ird" && find . -mindepth 1 | sort | cpio -o -H newc -R 0:0 --quiet --reproducible ) | zstd -19 -q > "$work/initramfs.cpio.zst"
' _ "$work" "$base" "$root" "$modules" "$release" "$initrd_base" "$access" "$fsck"

hash=$(sha256sum "$work/system.ext4" | cut -d" " -f1)
image=system-$hash.ext4
mv "$work/system.ext4" "$out/$image"
mv "$work/initramfs.cpio.zst" "$out/boot/initramfs.cpio.zst"
cp "$kernel" "$out/boot/zImage"
cp "$dtb" "$out/boot/board.dtb"

# U-Boot slot: the proven load, size and CRC pattern, then the trial entry
# that falls back to the previous slot unless ereaderosd confirms this one.
python3 - "$out" "$slot" "$image" <<'PY'
import sys, zlib, pathlib
out, slot, image = pathlib.Path(sys.argv[1]), sys.argv[2], sys.argv[3]
files = [("zImage", "83008000"), ("board.dtb", "88010000"), ("initramfs.cpio.zst", "88100000")]
lines, steps = [], []
for i, (name, address) in enumerate(files):
    data = (out / "boot" / name).read_bytes()
    lines += [f"{slot}_l{i}=ext4load mmc 1:9 {address} /root/ereaderos-boot/{slot}/{name}",
              f"{slot}_s{i}=itest.l ${{filesize}} == {len(data):x}",
              f"{slot}_c{i}=crc32 {address} {len(data):x} 87000000",
              f"{slot}_k{i}=itest.l *87000000 == {zlib.crc32(data):08x}"]
    steps += [f"{slot}_l{i}", f"{slot}_s{i}", f"{slot}_c{i}", f"{slot}_k{i}"]
initrd = len((out / "boot" / "initramfs.cpio.zst").read_bytes())
args = f"console=ttymxc0,115200 rdinit=/init quiet panic=5 watchdog.open_timeout=90 ereaderos.root={image}"
boot = f"setenv fdt_high ffffffff; setenv initrd_high ffffffff; setenv bootargs {args}"
lines += [f"{slot}_files=run {' '.join(steps)}",
          f"{slot}_boot={boot}; bootz 83008000 88100000:{initrd:x} 88010000",
          f"{slot}_trial={boot} ereaderos.trial={slot}; bootz 83008000 88100000:{initrd:x} 88010000",
          f"{slot}=if run {slot}_files; then run {slot}_boot; fi; run loadfailed",
          f"{slot}_try=if run {slot}_files; then run {slot}_trial; fi; run loadfailed"]
(out / "uboot.env").write_text("\n".join(lines) + "\n")
PY
( cd "$out" && sha256sum "$image" boot/* uboot.env > SHA256SUMS )
rm -rf "$work"
du -sh "$out"/* "$out"/boot/*
