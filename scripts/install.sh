#!/usr/bin/env bash
# Installs a release from scripts/release.sh on the paired Kindle as a trial.
# The next boot runs it once: ereaderosd keeps it when Home runs steadily,
# otherwise the Kindle reboots into the slot it ran before. Older boot slots
# and system images are removed; the running slot stays as the fallback.
#   scripts/install.sh SLOT
set -euo pipefail
slot=${1:?usage: scripts/install.sh SLOT}
root=$(cd "$(dirname "$0")/.." && pwd)
rel=$root/build/kindle-paperwhite-4/release/$slot
k() { "$root/scripts/kindle.py" "$@"; }
image=$(cd "$rel" && ls system-*.ext4)
hash=${image#system-}; hash=${hash%.ext4}

env_read='dd if=/dev/mmcblk1 bs=8192 skip=64 count=1 2>/dev/null | tail -c +5 | tr "\000" "\n"'
prev=$(k "$env_read | sed -n 's/^bootcmd=run \([a-z0-9_]*\)$/\1/p'")
[ -n "$prev" ] || { echo "install: bootcmd is not a plain 'run SLOT'; finish or undo the pending trial first" >&2; exit 1; }
[ "$prev" != "$slot" ] || { echo "install: $slot is already the running slot" >&2; exit 1; }
first_load=$([ "$prev" = persistentboot ] && echo load0 || echo "${prev}_l0")
keep=$(k "$env_read | sed -n 's|^$first_load=.*/root/ereaderos-boot/\([^/]*\)/.*|\1|p'")
[ -n "$keep" ] || { echo "install: cannot find the running slot's boot files" >&2; exit 1; }
keep_image=$(k "cat /sys/block/loop1/loop/backing_file")
echo "running slot $prev ($keep, ${keep_image##*/}); installing $slot"

k "cat > /tmp/ereaderos && chmod 755 /tmp/ereaderos && ln -sf ereaderos /tmp/ereaderosctl" \
    < <(debugfs -R "cat /usr/bin/ereaderos" "$rel/$image" 2>/dev/null)
k "cd /mnt/us/.ereaderos && for f in system-*.ext4 system.*; do [ -e \"\$f\" ] || continue; case \"/mnt/us/.ereaderos/\$f\" in '$keep_image') ;; *) rm -f \"\$f\";; esac; done; rm -rf home-* progress-*"
k "cat > /mnt/us/.ereaderos/$image.part" < "$rel/$image"
k "cd /mnt/us/.ereaderos && [ \"\$(sha256sum $image.part | cut -d' ' -f1)\" = $hash ] && mv $image.part $image && sync"

k "mkdir -p /tmp/p9 && (grep -q ' /tmp/p9 ' /proc/mounts || mount -t ext4 /dev/mmcblk1p9 /tmp/p9) &&
   cd /tmp/p9/root/ereaderos-boot && for d in *; do [ \"\$d\" = '$keep' ] || rm -rf \"\$d\"; done && mkdir -p $slot"
for f in zImage board.dtb initramfs.cpio.zst; do k "cat > /tmp/p9/root/ereaderos-boot/$slot/$f" < "$rel/boot/$f"; done
sums=$(cd "$rel/boot" && sha256sum zImage board.dtb initramfs.cpio.zst)
k "cd /tmp/p9/root/ereaderos-boot/$slot && sync && sha256sum -c -s && cd / && umount /tmp/p9" <<< "$sums"

# Variables of slots that are no longer on the device, and the first
# installer's one-shot helpers, are removed with an empty assignment.
stale=$(k "$env_read" | sed -n 's/^\([a-z0-9_]*\)=.*/\1/p' | while read -r name; do
    owner=${name%%_*}
    case "$name" in
        load[0-9]|size[0-9]|crc[0-9]|check[0-9]|loadfiles|kernelboot|persistentboot|trialboot|onetrial|\
        setfallback|prepareexpected|selectfallback|readfallback|verifyfallback|bootreturned|filesize)
            [ "$prev" = persistentboot ] || echo "$name=" ;;
        eos[0-9]*) [ "$owner" = "$prev" ] || [ "$owner" = "$slot" ] || echo "$name=" ;;
    esac
done)
{ cat "$rel/uboot.env"; echo "$stale"; echo "ereaderos_back=setenv bootcmd run $prev"; echo "ereaderos_trying=$slot"
  echo "bootcmd=run ereaderos_back savefallback ${slot}_try"; } |
    k "cat > /tmp/slot.env && /tmp/ereaderosctl boot-env /tmp/slot.env"
k "$env_read | grep -qx 'bootcmd=run ereaderos_back savefallback ${slot}_try'"
echo "installed $slot as a trial; rebooting"
k "sync; (sleep 1; ereaderosctl reboot || reboot -f) >/dev/null 2>&1 &"
for _ in $(seq 60); do sleep 5; k "grep -o 'ereaderos.trial=[a-z0-9]*\|ereaderos.root=[^ ]*' /proc/cmdline" 2>/dev/null && break; done
k "ereaderosctl status"
