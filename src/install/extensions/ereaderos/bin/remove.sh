#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Removes ereaderOS: the start settings and start mode return to how they were
# before the install, and its files are deleted. Books and notes stay.
. "$(dirname "$0")/common.sh"
eips -c >/dev/null 2>&1
[ -f "$backup/environment.img" ] || stop "there is no backup from the install."
say "Removing ereaderOS"
dd if="$backup/environment.img" of=/dev/mmcblk1 bs=512 seek=1024 count=16 conv=fsync 2>/dev/null || stop "restoring the start settings failed."
mode=$(tr -dc 0-9 < "$backup/bootmode.txt" | cut -c1)
idme -d --bootmode "${mode:-1}" >> "$log" 2>&1
rm -rf "$store" "$bootdir"
sync
say "Done. Restarting into the Kindle software."
sleep 2
reboot
