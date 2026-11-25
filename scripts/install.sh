#!/usr/bin/env bash
# Installs a release from scripts/release.sh on the paired Kindle as a trial,
# through the Kindle's own updater. The next boot runs it once: ereaderosd keeps
# it when Home runs steadily, otherwise the Kindle starts the slot it ran before.
# Success means a new boot of exactly this slot that ereaderosd confirmed.
#   scripts/install.sh SLOT
set -euo pipefail
slot=${1:?usage: scripts/install.sh SLOT}
root=$(cd "$(dirname "$0")/.." && pwd)
k() { "$root/scripts/kindle.py" "$@"; }
boot=$(k "cat /proc/sys/kernel/random/boot_id")
"$root/scripts/update.sh" "$slot" | k "ereaderos-update install -" | tail -1
echo "installed $slot as a trial; rebooting"
k "(sleep 1; ereaderosctl reboot) >/dev/null 2>&1 &"
# The computer's DHCP client may give up while the Kindle boots; one more request brings the link back.
bare() { ip -o link | awk '/link\/ether ee:49:/ { sub(":", "", $2); print $2 }' | while read -r i; do ip -4 -o addr show dev "$i" | grep -q . || echo "$i"; done; }
for i in $(seq 90); do
    sleep 2
    now=$(k "cat /proc/sys/kernel/random/boot_id" 2>/dev/null) && [ "$now" != "$boot" ] && break
    [ $((i % 15)) = 0 ] && for l in $(bare); do nmcli device connect "$l" >/dev/null 2>&1 || true; done
    [ "$i" = 90 ] && { echo "the Kindle did not come back within 3 minutes" >&2; exit 1; }
done
k "grep -q 'ereaderos.trial=$slot\( \|$\)' /proc/cmdline" || { echo "the Kindle started, but not $slot: it returned to the slot before" >&2; exit 1; }
for _ in $(seq 45); do
    state=$(k "dmesg | grep -o 'trial boot \(healthy: confirmed\|unhealthy\)' | tail -1" 2>/dev/null || true)
    case $state in *confirmed) k "ereaderosctl status"; exit 0 ;; *unhealthy) echo "$slot was unhealthy; the Kindle returns to the slot before" >&2; exit 1 ;; esac
    sleep 2
done
echo "$slot booted but was not confirmed within 90 s" >&2
exit 1
