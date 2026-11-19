#!/usr/bin/env bash
# Builds one ereaderOS release for the Kindle Paperwhite 4 into
# build/kindle-paperwhite-4/release/SLOT: Buildroot builds the system from
# platform/buildroot, then this script packs the read-only system image, the
# initramfs and the U-Boot slot that loads them. No root needed (fakeroot).
#   scripts/release.sh SLOT
set -euo pipefail
slot=${1:?usage: scripts/release.sh SLOT}
[[ $slot =~ ^[a-z][a-z0-9]{0,15}$ ]] || { echo "slot: lowercase letters and digits" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
k=$root/build/kindle-paperwhite-4
out=$k/release/$slot
br=$k/buildroot
work=$root/.tmp/release-$slot
kernel=$k/kernel
release=7.2.9-ereaderos-native-display1
export SOURCE_DATE_EPOCH=0 E2FSPROGS_FAKE_TIME=1 LC_ALL=C TZ=UTC PATH=$root/build/bin:$PATH
export BR2_DL_DIR=$root/build/downloads BR2_EXTERNAL=$root/platform/buildroot

# A clean Buildroot build each release (about 3 minutes): no stale target files.
rm -rf "$work" "$out" "$br"
mkdir -p "$work" "$out/boot"
make -s -C "$root/build/buildroot-2025.02.18" O="$br" kindle-paperwhite-4_defconfig >/dev/null
make -s -C "$br" -j"$(nproc)" > "$work/buildroot.log" 2>&1 || { tail -30 "$work/buildroot.log" >&2; exit 1; }

fakeroot -- bash -euo pipefail -c '
work=$1 br=$2 root=$3 kernel=$4 release=$5 access=$6
tree=$work/system
mkdir "$tree" && tar -xpf "$br/images/rootfs.tar" -C "$tree"
# Board drivers and the panel waveform; the PMIC drivers load from the initramfs.
for module in lm3695-backlight max14656_charger_detector mxc_epdc phy-mxs-usb pxp_dma_v3; do
    install -D -m 0644 "$kernel/modules/$module.ko" "$tree/lib/modules/$release/$module.ko"
done
install -D -m 0644 "$root/private/assets/kindle-paperwhite-4/firmware/epdc_ED060KC4.fw" \
    "$tree/lib/firmware/imx/epdc/epdc_ED060KC4.fw"
# Buildroot stamps its own git state here; the image names only its content.
printf "NAME=ereaderOS\nID=ereaderos\nVERSION_ID=0.0.1\nPRETTY_NAME=\"ereaderOS 0.0.1 alpha\"\n" > "$tree/usr/lib/os-release"
chown -R 0:0 "$tree/lib/modules" "$tree/lib/firmware" "$tree/usr/lib/os-release"
find "$tree" -exec touch -h -d @0 {} +
size=$(( ($(du -sk --apparent-size "$tree" | cut -f1) * 115 / 100 / 1024 + 8) ))
mke2fs -q -t ext4 -O ^has_journal,^metadata_csum_seed -b 4096 -L ereaderos \
    -U 6e7f0000-0000-4000-8000-000000000001 -E hash_seed=6e7f0000-0000-4000-8000-000000000002,root_owner=0:0 \
    -d "$tree" "$work/system.ext4" "${size}M"
e2fsck -fn "$work/system.ext4" >/dev/null

# Initramfs: BusyBox, glibc and fsck.fat from the same build, the PMIC drivers and the keys.
ird=$work/initramfs
mkdir -p "$ird"/{bin,lib,dev,proc,sys,run,newroot,mnt/us,modules,etc/ereaderos}
cp -a "$tree/bin/busybox" "$tree/sbin/fsck.fat" "$ird/bin/"
cp -a "$tree"/lib/{ld-2.20.so,ld-linux-armhf.so.3,libc-2.20.so,libc.so.6,libresolv-2.20.so,libresolv.so.2} "$ird/lib/"
install -m 0644 "$kernel/modules/bd71827.ko" "$kernel/modules/bd71827-regulator.ko" "$ird/modules/"
install -m 0755 "$root/kernel/kindle-paperwhite-4/native/boot/init" "$ird/init"
install -m 0600 "$access/host-key" "$access/authorized_keys" "$ird/etc/ereaderos/"
mknod -m 600 "$ird/dev/console" c 5 1
chown -R 0:0 "$ird"
find "$ird" -exec touch -h -d @0 {} +
( cd "$ird" && find . -mindepth 1 | sort | cpio -o -H newc -R 0:0 --quiet --reproducible ) | zstd -19 -q > "$work/initramfs.cpio.zst"
' _ "$work" "$br" "$root" "$kernel" "$release" "$root/private/access/kindle-paperwhite-4"

hash=$(sha256sum "$work/system.ext4" | cut -d" " -f1)
image=system-$hash.ext4
mv "$work/system.ext4" "$out/$image"
mv "$work/initramfs.cpio.zst" "$out/boot/initramfs.cpio.zst"
cp "$kernel/zImage" "$kernel/board.dtb" "$out/boot/"

# U-Boot slot: load, size and CRC checks for each file, then the trial entry
# that falls back to the previous slot unless ereaderosd confirms this one.
steps=() i=0
{
    for file in zImage:83008000 board.dtb:88010000 initramfs.cpio.zst:88100000; do
        name=${file%%:*} address=${file#*:}
        bytes=$(printf %x "$(stat -c %s "$out/boot/$name")")
        crc=$(gzip -c "$out/boot/$name" | tail -c 8 | od -An -tx4 -N4 | tr -d ' ')
        echo "${slot}_l$i=ext4load mmc 1:9 $address /root/ereaderos-boot/$slot/$name"
        echo "${slot}_s$i=itest.l \${filesize} == $bytes"
        echo "${slot}_c$i=crc32 $address $bytes 87000000"
        echo "${slot}_k$i=itest.l *87000000 == $crc"
        steps+=("${slot}_l$i" "${slot}_s$i" "${slot}_c$i" "${slot}_k$i")
        i=$((i + 1))
    done
    initrd=$(printf %x "$(stat -c %s "$out/boot/initramfs.cpio.zst")")
    args="console=ttymxc0,115200 rdinit=/init quiet panic=5 watchdog.open_timeout=90 ereaderos.root=$image"
    boot="setenv fdt_high ffffffff; setenv initrd_high ffffffff; setenv bootargs $args"
    echo "${slot}_files=run ${steps[*]}"
    echo "${slot}_boot=$boot; bootz 83008000 88100000:$initrd 88010000"
    echo "${slot}_trial=$boot ereaderos.trial=$slot; bootz 83008000 88100000:$initrd 88010000"
    echo "$slot=if run ${slot}_files; then run ${slot}_boot; fi; run loadfailed"
    echo "${slot}_try=if run ${slot}_files; then run ${slot}_trial; fi; run loadfailed"
} > "$out/uboot.env"
( cd "$out" && sha256sum "$image" boot/* uboot.env > SHA256SUMS )
rm -rf "$work"
du -sh "$out"/* "$out"/boot/*
