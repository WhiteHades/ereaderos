#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Starts the installed ereaderOS again after a return to the Kindle software.
. "$(dirname "$0")/common.sh"
eips -c >/dev/null 2>&1
slot=$(cat "$store/slot" 2>/dev/null)
[ -n "$slot" ] && [ -f "$bootdir/$slot/zImage" ] || stop "ereaderOS is not installed. Choose Install ereaderOS."
echo "bootcmd=run $slot" > /tmp/ereaderos.env
env_write /tmp/ereaderos.env || stop "writing the start settings failed."
say "Restarting into ereaderOS"
sync
sleep 2
reboot
