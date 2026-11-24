#!/usr/bin/env bash
# Builds one ereaderOS release for the Kindle Paperwhite 4 into
# build/kindle-paperwhite-4/release/SLOT: the kernel from stable Linux and
# kernel/kindle-paperwhite-4, the system from platform/buildroot, then the
# read-only system image, the initramfs and the U-Boot slot that loads them.
# No root needed (fakeroot).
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
kin=$root/kernel/kindle-paperwhite-4
linux=7.2.9
release=$linux-ereaderos-native-display1
export SOURCE_DATE_EPOCH=0 E2FSPROGS_FAKE_TIME=1 LC_ALL=C TZ=UTC PATH=$root/build/bin:$PATH
export BR2_DL_DIR=$root/build/downloads BR2_EXTERNAL=$root/platform/buildroot

# The kernel builds only when its inputs change, and then incrementally: the
# patched tree is staged with hard links and synced by content, so only files
# whose bytes changed get a new time and recompile. The two display modules are
# prebuilt until their drivers build from source.
build_kernel() {
    local src=$k/linux-$linux obj=$k/linux-$linux-obj pristine=$k/linux-$linux-pristine stage=$k/linux-stage
    local x=$root/build/c23-toolchain-v2/arm-kindlehf-linux-gnueabihf/bin/arm-kindlehf-linux-gnueabihf-
    local kmake=(make -s -C "$src" O="$obj" ARCH=arm CROSS_COMPILE="$x" LOCALVERSION= PAHOLE=false RUSTC=false)
    if [ ! -d "$pristine" ]; then
        rm -rf "$k"/linux-[0-9]* "$k/linux-$linux" && tar -xJf "$root/build/downloads/linux/linux-$linux.tar.xz" -C "$k"
        mv "$k/linux-$linux" "$pristine"
    fi
    rm -rf "$stage" "$kernel.new" && cp -al "$pristine" "$stage" && mkdir -p "$obj" "$kernel.new/modules"
    for patch in "$kin"/patches/*.patch; do patch -s -p1 -d "$stage" < "$patch"; done
    cp -r --remove-destination "$kin/source/." "$stage/"
    rsync -rlc --delete "$stage/" "$src/" && rm -rf "$stage"
    cp "$kin/defconfig" "$obj/.config"
    "${kmake[@]}" olddefconfig savedefconfig
    cmp -s "$kin/defconfig" "$obj/defconfig" || { echo "kernel defconfig is not minimal: use savedefconfig" >&2; return 1; }
    KBUILD_BUILD_TIMESTAMP=1970-01-01T00:00:00Z KBUILD_BUILD_USER=ereaderos KBUILD_BUILD_HOST=builder \
        KBUILD_BUILD_VERSION=1 "${kmake[@]}" -j"$(nproc)" zImage modules
    cp "$obj/arch/arm/boot/zImage" "$kernel.new/"
    find "$obj" \( -name bd71827.ko -o -name bd71827-regulator.ko -o -name rtc-bd71827.ko -o -name lm3695-backlight.ko \
        -o -name max14656_charger_detector.ko -o -name phy-mxs-usb.ko -o -name cfg80211.ko -o -name 'brcm*.ko' \) \
        -exec cp {} "$kernel.new/modules/" \;
    cp "$root"/private/assets/kindle-paperwhite-4/modules/*.ko "$kernel.new/modules/"
    # U-Boot loads the board tree from Amazon's container, padded as the original.
    dtc -q -I dts -O dtb -o "$kernel.new/board-inner.dtb" "$kin/board.dts"
    printf '/dts-v1/;\n/ { fdts { moonshine { platform_name = "imx6sll-moonshine-wfo.dtb"; data = /incbin/("%s"); }; }; };\n' \
        "$kernel.new/board-inner.dtb" | dtc -q -p 4096 -I dts -O dtb -o "$kernel.new/board.dtb"
    rm -rf "$kernel.new/board-inner.dtb" "$kernel"
    echo "$1" > "$kernel.new/inputs" && mv "$kernel.new" "$kernel"
}
inputs=$( { sha256sum "$root/build/downloads/linux/linux-$linux.tar.xz" "$root"/private/assets/kindle-paperwhite-4/modules/*.ko | cut -c1-64
            (cd "$kin" && find defconfig board.dts patches source -type f | sort | xargs sha256sum); declare -f build_kernel; } |
          sha256sum | cut -c1-16)

# Buildroot's output is kept while Buildroot, the defconfig and the board files
# are unchanged. An ereaderOS package rebuilds only when its recipe or source
# changes, after its old files leave the target tree, so nothing stale ships.
brkey=$( { echo buildroot-2025.02.18; cat "$root"/platform/buildroot/configs/kindle-paperwhite-4_defconfig
           find "$root/platform/buildroot/board" -type f | sort | xargs cat; } | sha256sum | cut -c1-16)
[ "$(cat "$br/key" 2>/dev/null)" = "$brkey" ] || rm -rf "$br"
rm -rf "$work" "$out"
mkdir -p "$work" "$out/boot"
rebuild=() changed=
for pkg in brcmfmac-firmware-ereaderos fbink koreader-ereaderos jetbrains-mono-ereaderos ereaderos-runtime; do
    sources=$root/platform/buildroot/package/$pkg
    [ "$pkg" = ereaderos-runtime ] && sources="$sources $root/src/runtime"
    key=$(find $sources -type f ! -name ereaderos ! -name '*.so' ! -name '*.o' | sort | xargs sha256sum | sha256sum | cut -c1-16)
    # Each package builds on the ones before it: the runtime links FBInk, and
    # the fonts install into KOReader, which replaces its whole tree.
    [ "$(cat "$br/$pkg.key" 2>/dev/null)" = "$key" ] && [ -z "$changed" ] && continue
    rebuild+=("$pkg:$key") changed=1
done
kernel_job=
if [ "$(cat "$kernel/inputs" 2>/dev/null)" != "$inputs" ]; then
    build_kernel "$inputs" > "$work/kernel.log" 2>&1 & kernel_job=$!
fi
if [ ! -f "$br/key" ]; then
    make -s -C "$root/build/buildroot-2025.02.18" O="$br" kindle-paperwhite-4_defconfig >/dev/null
fi
# Buildroot spends 8 s parsing its makefiles on every call, so it runs only
# when a package must rebuild; a package's dirclean is its build folder.
if [ ${#rebuild[@]} -gt 0 ] || [ ! -f "$br/images/rootfs.tar" ]; then
    for entry in "${rebuild[@]}"; do
        pkg=${entry%%:*}
        [ -f "$br/build/packages-file-list.txt" ] && sed -n "s|^$pkg,\./|$br/target/|p" "$br/build/packages-file-list.txt" | xargs -r rm -f
        rm -rf "$br/build/$pkg-"*
    done
    make -s -C "$br" -j"$(nproc)" > "$work/buildroot.log" 2>&1 || { tail -30 "$work/buildroot.log" >&2; exit 1; }
fi
for entry in "${rebuild[@]}"; do echo "${entry#*:}" > "$br/${entry%%:*}.key"; done
echo "$brkey" > "$br/key"
[ -z "$kernel_job" ] || wait "$kernel_job" || { tail -30 "$work/kernel.log" >&2; exit 1; }

fakeroot -- bash -euo pipefail -c '
work=$1 br=$2 root=$3 kernel=$4 release=$5 access=$6
tree=$work/system
mkdir "$tree" && tar -xpf "$br/images/rootfs.tar" -C "$tree"
# Board drivers and the panel waveform; the PMIC drivers load from the initramfs.
for module in "$kernel"/modules/*.ko; do
    case ${module##*/} in bd71827*|rtc-bd71827*) continue;; esac
    install -D -m 0644 "$module" "$tree/lib/modules/$release/${module##*/}"
done
install -D -m 0644 "$root/private/assets/kindle-paperwhite-4/firmware/epdc_ED060KC4.fw" \
    "$tree/lib/firmware/imx/epdc/epdc_ED060KC4.fw"
# The module index, so the kernel can load the vendor parts of a driver on demand.
depmod -b "$tree" "$release"
# The Wi-Fi radio calibration for this board, kept from the stock system.
install -D -m 0644 "$root/private/assets/kindle-paperwhite-4/firmware/brcmfmac43430-sdio.txt" \
    "$tree/lib/firmware/brcm/brcmfmac43430-sdio.txt"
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
install -m 0644 "$kernel"/modules/{bd71827,bd71827-regulator,rtc-bd71827}.ko "$ird/modules/"
install -m 0755 "$root/kernel/kindle-paperwhite-4/init" "$ird/init"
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
