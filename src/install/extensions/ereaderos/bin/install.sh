#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Installs ereaderOS beside the Kindle software. The first start is a trial:
# if ereaderOS does not run steadily, the Kindle starts its own software again.
. "$(dirname "$0")/common.sh"
eips -c >/dev/null 2>&1
say "Installing ereaderOS"

say "1 of 6  Checking this Kindle"
code=$(cut -c4-6 /proc/usid 2>/dev/null)
case "$code" in
    0PP|0T1|0T2|0T3|0T4|0T5|0T6|0T7|0TJ|0TK|0TL|0TM|0TN|102|103|16Q|16R|16S|16T|16U|16V) ;;
    *) sh "$ext/bin/probe.sh" > /mnt/us/ereaderos-this-kindle.txt 2>/dev/null
       stop "this Kindle is not supported yet. Its description is in ereaderos-this-kindle.txt: the installer on a computer can share it." ;;
esac
[ -e /proc/device-tree/wifi_brcm/wan_module ] && stop "the 4G model is not supported yet."
command -v idme >/dev/null || stop "this Kindle software has no idme tool."
battery=$(gasgauge-info -c 2>/dev/null | tr -dc 0-9)
[ -n "$battery" ] && [ "$battery" -lt 40 ] && stop "charge to at least 40% first."

say "2 of 6  Checking the download"
(cd "$payload" && sha256sum -c -s SHA256SUMS) || stop "the download is incomplete. Copy it to the Kindle again."
slot=$(cat "$payload/slot")
image=$(cd "$payload" && ls system-*)
need=$(( $(wc -c < "$payload/$image") / 1024 + 51200 ))
free=$(( $(df -k /mnt/us | awk 'NR == 2 { print $4 }') + $(du -sk "$store" 2>/dev/null | cut -f1 || echo 0) ))
[ "$free" -ge "$need" ] || stop "free $((need / 1024)) MB on the Kindle first."
bootfree=$(( $(df -k /var/local | awk 'NR == 2 { print $4 }') + $(du -sk "$bootdir" 2>/dev/null | cut -f1 || echo 0) ))
[ "$bootfree" -ge 9216 ] || stop "the Kindle system partition is full."

say "3 of 6  Keeping a backup"
if [ ! -f "$backup/environment.img" ]; then
    mkdir -p "$backup"
    dd if=/dev/mmcblk1 of="$backup/environment.img" bs=512 skip=1024 count=16 2>/dev/null || stop "the backup failed."
    dd if=/dev/mmcblk1boot1 of="$backup/idme.img" 2>/dev/null || stop "the backup failed."
    LD_LIBRARY_PATH= "$payload/ereaderosctl" idme bootmode > "$backup/bootmode.txt"
    sync
fi

say "4 of 6  Copying ereaderOS"
# Earlier versions make room: until this one is confirmed, the Kindle software is the fallback.
for old in "$bootdir"/* "$store"/system-*; do
    case "$old" in "$bootdir/$slot"|"$store/$image"|*"*") ;; *) rm -rf "$old" ;; esac
done
mkdir -p "$store" "$bootdir/$slot"
cp "$payload/$image" "$store/$image.part" && mv "$store/$image.part" "$store/$image" || stop "copying the system failed."
for f in zImage board.dtb initramfs.cpio.zst; do cp "$payload/boot/$f" "$bootdir/$slot/$f" || stop "copying the start files failed."; done
sync
(cd "$payload/boot" && sha256sum zImage board.dtb initramfs.cpio.zst) > /tmp/ereaderos-boot.sums
(cd "$bootdir/$slot" && sha256sum -c -s /tmp/ereaderos-boot.sums) || stop "the start files did not copy correctly."
echo "$slot" > "$store/slot"
# The copy in this folder is no longer needed: Start and Remove use only the tools.
rm -rf "$payload/$image" "$payload/boot"

say "5 of 6  Preparing the first start"
{
    cat "$payload/defaults.env" "$payload/uboot.env"
    echo "ereaderos_back=setenv bootcmd run loadfailed"
    echo "ereaderos_trying=$slot"
    echo "bootcmd=run ereaderos_back savefallback ${slot}_try"
} > /tmp/ereaderos.env
env_write --create /tmp/ereaderos.env || stop "writing the start settings failed."
idme -d --bootmode 5 >> "$log" 2>&1 || stop "selecting the start mode failed."

say "6 of 6  Restarting into ereaderOS"
say "This takes about a minute."
sync
sleep 3
reboot
