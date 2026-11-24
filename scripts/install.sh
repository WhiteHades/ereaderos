#!/usr/bin/env bash
# Installs a release from scripts/release.sh on the paired Kindle as a trial,
# through the Kindle's own updater. The next boot runs it once: ereaderosd keeps
# it when Home runs steadily, otherwise the Kindle starts the slot it ran before.
#   scripts/install.sh SLOT
set -euo pipefail
slot=${1:?usage: scripts/install.sh SLOT}
root=$(cd "$(dirname "$0")/.." && pwd)
k() { "$root/scripts/kindle.py" "$@"; }
"$root/scripts/update.sh" "$slot" | k "ereaderos-update install -" | tail -1
echo "installed $slot as a trial; rebooting"
k "(sleep 1; ereaderosctl reboot) >/dev/null 2>&1 &"
for _ in $(seq 60); do sleep 5; k "grep -o 'ereaderos.trial=[a-z0-9]*' /proc/cmdline" 2>/dev/null && break; done
k "ereaderosctl status"
