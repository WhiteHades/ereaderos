#!/usr/bin/env bash
# Installs a release from scripts/release.sh on the paired Kindle as a trial,
# through the Kindle's own updater. The next boot runs it once: ereaderosd keeps
# it when Home runs steadily, otherwise the Kindle starts the slot it ran before.
# Success means one new boot, of exactly this slot, that ereaderosd confirmed;
# all three are read together, and the whole wait has one deadline. A slot that
# fails the simulator first (scripts/gate.sh) is never sent.
#   scripts/install.sh SLOT
set -euo pipefail
slot=${1:?usage: scripts/install.sh SLOT}
root=$(cd "$(dirname "$0")/.." && pwd)
k() { "$root/scripts/kindle.py" "$@"; }
"$root/scripts/gate.sh" "$slot"
boot=$(k "cat /proc/sys/kernel/random/boot_id")
"$root/scripts/update.sh" "$slot" | k "ereaderos-update install -" | tail -1
echo "installed $slot as a trial; rebooting"
k "(sleep 1; ereaderosctl reboot) >/dev/null 2>&1 &"
# The boot, its trial slot and its verdict, from one look at the Kindle, cut off at the deadline.
deadline=$((SECONDS + 240))
look() {
    local left=$((deadline - SECONDS)); [ "$left" -gt 0 ] || return 1
    timeout "$((left < 15 ? left : 15))" "$root/scripts/kindle.py" \
        "cat /proc/sys/kernel/random/boot_id; grep -o 'ereaderos.trial=[a-z0-9]*' /proc/cmdline || echo none; dmesg | grep -o 'trial boot \(healthy: confirmed\|unhealthy\)' | tail -1" 2>/dev/null
}
# The computer's DHCP client may give up while the Kindle boots; one more request brings the link back.
bare() { ip -o link | awk '/link\/ether ee:49:/ { sub(":", "", $2); print $2 }' | while read -r i; do ip -4 -o addr show dev "$i" | grep -q . || echo "$i"; done; }
seen=""
while [ "$SECONDS" -lt "$deadline" ]; do
    state=$(look) || state=""
    now=$(sed -n 1p <<< "$state") trial=$(sed -n 2p <<< "$state") verdict=$(sed -n 3p <<< "$state")
    if [ -n "$now" ] && [ "$now" != "$boot" ]; then
        [ -z "$seen" ] && seen=$now
        [ "$now" = "$seen" ] || { echo "the Kindle started again: $slot did not hold" >&2; exit 1; }
        [ "$trial" = "ereaderos.trial=$slot" ] || { echo "the Kindle started, but not $slot: it returned to the slot before" >&2; exit 1; }
        case $verdict in
            *confirmed) left=$((deadline - SECONDS)); [ "$left" -gt 0 ] && timeout "$((left < 15 ? left : 15))" "$root/scripts/kindle.py" "ereaderosctl status" || true; exit 0 ;;
            *unhealthy) echo "$slot was unhealthy; the Kindle returns to the slot before" >&2; exit 1 ;;
        esac
    else
        for l in $(bare); do left=$((deadline - SECONDS)); [ "$left" -gt 1 ] || break; timeout "$((left < 10 ? left : 10))" nmcli --wait 8 device connect "$l" >/dev/null 2>&1 || true; done # never past the deadline
    fi
    [ $((deadline - SECONDS)) -gt 2 ] && sleep 2
done
echo "$slot was not confirmed within 4 minutes" >&2
exit 1
