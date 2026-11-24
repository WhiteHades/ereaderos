# SPDX-License-Identifier: GPL-3.0-or-later
# Shared by the ereaderOS menu items in KUAL, run as root on the Kindle software.
ext=$(cd "$(dirname "$0")/.." && pwd)
payload=$ext/payload
log=/mnt/us/ereaderos-install.log
backup=/mnt/us/ereaderos-backup
store=/mnt/us/.ereaderos
bootdir=/var/local/root/ereaderos-boot
row=2

# One line on the screen and in the log.
say() {
    echo "$(date '+%H:%M:%S') $*" >> "$log"
    eips 1 "$row" "$*" >/dev/null 2>&1
    row=$((row + 2))
}

stop() {
    say "Stopped: $*"
    say "Your Kindle was not changed. Details: ereaderos-install.log"
    exit 1
}

# Writes NAME=VALUE lines into the U-Boot environment with the tool from the
# payload; --create also starts one on a Kindle that has none saved yet.
env_write() {
    LD_LIBRARY_PATH= "$payload/ereaderosctl" boot-env "$@"
}
