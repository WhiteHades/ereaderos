#!/bin/busybox sh
set -eu
set -o pipefail
BB=/bin/busybox
bb() { "$BB" "$@"; }
die() { echo "BOOTSTRAP_REFUSE $*" >&2; exit 1; }
[ "$#" = 8 ] || die arguments
DATA=$1 PARENT=$2 LOOP=$3 SYSTEM=$4
DS=$5 DC=$6 PARENT_SECTORS=$7 IMAGE_SHA=$8
IMAGE=/mnt/us/.ereaderos/system.ext4
PROFILE=/run/ereaderos-staged-system.profile
[ "${#IMAGE_SHA}" = 64 ] || die image-pin
case "$IMAGE_SHA" in *[!0-9a-f]*) die image-pin ;; esac
[ "$LOOP" = /dev/loop0 ] && [ "$SYSTEM" = /dev/loop1 ] || die loop-paths
for path in "$DATA" "$PARENT"; do
    case "$path" in /dev/mmcblk[0-9]|/dev/mmcblk[0-9]p[0-9]|/dev/mmcblk[0-9]p[0-9][0-9]) ;; *) die device-path ;; esac
done
case "$LOOP" in /dev/loop[0-9]) ;; *) die loop-path ;; esac
[ "$DATA" != "$PARENT" ] && [ "$LOOP" != "$SYSTEM" ] || die aliases
for n in "$DS" "$DC" "$PARENT_SECTORS"; do
    case "$n" in ''|*[!0-9]*|0*|??????????*) die sector-number ;; esac
done
[ "$DS" -ge 2048 ] && [ "$DC" -gt 16 ] || die geometry
[ $((DS + DC)) -le "$PARENT_SECTORS" ] || die extents
bb test "$$" -eq 1 || die PID1-required
NEWROOT=/newroot
LOCK=ereaderos-persistent-bootstrap.owner
OWNED=
LOCKED=0
COMMIT=0
mount_source() {
    view=/proc/mounts
    [ -r "$view" ] || view=/newroot/proc/mounts
    bb awk -v target="$1" '$2==target {print $1; exit}' "$view"
}
DATA_ATTACHED=0
SYSTEM_ATTACHED=0
DATA_MOVED=0
PROFILE_WRITTEN=0
PROFILE_ID=
IMAGE_ACCESS=$IMAGE
cleanup() {
    status=$?
    trap - EXIT HUP INT TERM
    failed=0
    refresh_snapshot() {
        for view in /proc/mounts /newroot/proc/mounts; do
            [ -r "$view" ] || continue
            table=$(bb cat "$view" 2>/dev/null) || continue
            [ -n "$table" ] || continue
            proc_base=${view%/mounts}
            [ -d "$proc_base" ] && [ ! -L "$proc_base" ] || continue
            owned=0
            for record in $OWNED; do
                [ "$record" != "$proc_base:proc" ] || owned=1
            done
            [ "$owned" = 1 ] || continue
            printf '%s\n' "$table" | bb awk -v p="$proc_base" '
                NF!=6 {bad=1}
                $1=="proc" && $2==p && $3=="proc" {owned++}
                END {exit (bad || owned!=1)}' || continue
            snapshot=$table
            return 0
        done
        snapshot=
        return 1
    }
    # Unknown/failed mount telemetry is never interpreted as an empty namespace.
    if ! refresh_snapshot; then
        echo BOOTSTRAP_CLEANUP_UNKNOWN_MOUNTS >&2
        echo "BOOTSTRAP_CLEANUP status=$status errors=1 commit=$COMMIT"
        [ "$status" -ne 0 ] || status=1
        exit "$status"
    fi
    loop_cleared() {
        loop_name=$1
        refresh_snapshot || return 1
        for sys_base in /sys /newroot/sys; do
            owned=0
            for record in $OWNED; do
                [ "$record" != "$sys_base:sysfs" ] || owned=1
            done
            [ "$owned" = 1 ] || continue
            printf '%s\n' "$snapshot" | bb awk -v t="$sys_base" '
                $2==t {count++; if($1!="sysfs" || $3!="sysfs")bad=1}
                END {exit (bad || count!=1)}' || continue
            class=$sys_base/class/block/$loop_name
            [ -d "$class" ] || continue
            [ "$(bb readlink -f "$class")" = "$sys_base/devices/virtual/block/$loop_name" ] || continue
            size=$(bb cat "$class/size") || continue
            [ "$size" = 0 ] || continue
            [ ! -e "$class/loop/backing_file" ] && [ ! -L "$class/loop/backing_file" ] || continue
            return 0
        done
        return 1
    }
    clean_unmount() {
        target=$1; expected=$2
        refresh_snapshot || return 1
        current=$(printf '%s\n' "$snapshot" | bb awk -v t="$target" '$2==t {print $1; exit}') || return 1
        [ -n "$current" ] || return 0
        [ "$current" = "$expected" ] || { echo "BOOTSTRAP_CLEANUP_REFUSE $target $current" >&2; return 1; }
        bb umount "$target"
    }
    root_safe=1
    if [ "$PROFILE_WRITTEN" = 1 ]; then
        access=$PROFILE
        [ -f "$access" ] || access=/newroot$PROFILE
        if [ -f "$access" ] && [ ! -L "$access" ] && [ "$(bb stat -c '%d:%i' "$access")" = "$PROFILE_ID" ]; then
            bb rm -f "$access" || failed=1
        else failed=1; fi
    fi
    if [ "$LOCKED" = 1 ]; then
        for base in /newroot/run /run; do
            if [ -d "$base/$LOCK" ] && [ ! -L "$base/$LOCK" ]; then
                bb rm -f "$base/$LOCK/devices" || failed=1
                bb rmdir "$base/$LOCK" || failed=1
            fi
        done
    fi
    # Move nested DATA/runtime mounts out before root release. Keep /dev alive for loop teardown.
    for target in /newroot/mnt/us /newroot/run /newroot/sys /newroot/proc /newroot/dev; do
        source=
        if [ "$target" = /newroot/mnt/us ]; then
            [ "$DATA_MOVED" = 1 ] || continue
            source=$LOOP
        else
            for record in $OWNED; do [ "${record%%:*}" != "$target" ] || source=${record#*:}; done
        fi
        [ -n "$source" ] || continue
        if ! refresh_snapshot; then failed=1; root_safe=0; break; fi
        current=$(printf '%s\n' "$snapshot" | bb awk -v t="$target" '$2==t {print $1; exit}') || current=UNKNOWN
        if [ -z "$current" ]; then
            [ "$target" != /newroot/mnt/us ] || { failed=1; root_safe=0; }
            continue
        fi
        original=${target#/newroot}
        occupied=$(printf '%s\n' "$snapshot" | bb awk -v t="$original" '$2==t {print $1; exit}') || occupied=UNKNOWN
        if [ "$current" = "$source" ] && [ -z "$occupied" ] && bb mount -o move "$target" "$original"; then
            if refresh_snapshot &&
               [ -z "$(printf '%s\n' "$snapshot" | bb awk -v t="$target" '$2==t {print $1; exit}')" ] &&
               [ "$(printf '%s\n' "$snapshot" | bb awk -v t="$original" '$2==t {print $1; exit}')" = "$source" ]; then
                if [ "$target" = /newroot/mnt/us ]; then DATA_MOVED=0; IMAGE_ACCESS=$IMAGE; fi
            else failed=1; root_safe=0; break; fi
        else failed=1; root_safe=0; fi
    done
    for record in $OWNED; do
        if [ "${record%%:*}" = /newroot/tmp ]; then
            clean_unmount /newroot/tmp tmpfs || { failed=1; root_safe=0; }
        fi
    done
    system_unmounted=1
    for record in $OWNED; do
        if [ "${record%%:*}" = /newroot ]; then
            if [ "$root_safe" != 1 ] || ! clean_unmount /newroot "$SYSTEM"; then
                failed=1; system_unmounted=0
            fi
        fi
    done
    system_detached=1
    if [ "$SYSTEM_ATTACHED" = 1 ]; then
        system_detached=0
        access=$SYSTEM
        bb test -b "$access" || access=/newroot$SYSTEM
        backing=$(bb losetup "$access" 2>/dev/null || :)
        if [ "$system_unmounted" = 1 ] && [ "$backing" = "$access: 0 $IMAGE_ACCESS" ] && bb losetup -d "$access" && loop_cleared "$SLN"; then
            system_detached=1
        else echo BOOTSTRAP_CLEANUP_REFUSE_SYSTEM_LOOP >&2; failed=1; fi
    fi
    data_unmounted=1
    if [ "$system_detached" != 1 ] || [ "$DATA_MOVED" = 1 ]; then
        failed=1; data_unmounted=0
    else
        clean_unmount /mnt/us "$LOOP" || { failed=1; data_unmounted=0; }
    fi
    if [ "$DATA_ATTACHED" = 1 ] && [ "$data_unmounted" = 1 ]; then
        access=$LOOP
        bb test -b "$access" || access=/newroot$LOOP
        backing=$(bb losetup "$access" 2>/dev/null || :)
        if [ "$backing" = "$access: 8192 $DATA" ]; then
            if ! bb losetup -d "$access" || ! loop_cleared "$LN"; then failed=1; data_unmounted=0; fi
        else echo BOOTSTRAP_CLEANUP_REFUSE_DATA_LOOP >&2; failed=1; fi
    fi
    if [ "$system_detached" = 1 ] && [ "$data_unmounted" = 1 ]; then
    for target in /run /sys /dev /proc; do
        source=
        for record in $OWNED; do [ "${record%%:*}" != "$target" ] || source=${record#*:}; done
        if [ -n "$source" ]; then clean_unmount "$target" "$source" || failed=1; fi
    done
    fi
    echo "BOOTSTRAP_CLEANUP status=$status errors=$failed commit=$COMMIT"
    [ "$status" -ne 0 ] || status=$failed
    exit "$status"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
own_mount() {
    source=$1 target=$2; shift 2
    [ -z "$(mount_source "$target")" ] || die occupied-target
    OWNED="$target:$source $OWNED"
    bb mount "$@" "$source" "$target"
    [ "$(mount_source "$target")" = "$source" ] || die mount-source
}
# This private PID1 bootstrap requires a fresh initramfs namespace.
[ ! -r /proc/mounts ] || die preexisting-proc
OWNED="/proc:proc $OWNED"
bb mount -t proc proc /proc
for pair in sysfs:/sys devtmpfs:/dev; do
    source=${pair%%:*}; target=${pair#*:}
    own_mount "$source" "$target" -t "$source"
done
own_mount tmpfs /run -t tmpfs -o size=16m,mode=0755,nosuid,nodev
bb mkdir -m 0700 "/run/$LOCK" || die owner-conflict
LOCKED=1
echo "$SYSTEM $DATA $PARENT $LOOP" > "/run/$LOCK/devices"
# Reference tuple has external MFD/regulator providers; exact bytes are host-pinned.
for module in bd71827 bd71827-regulator; do
    sysname=$(printf '%s' "$module" | bb tr '-' '_')
    if [ ! -d "/sys/module/$sysname" ]; then
        [ -f "/modules/$module.ko" ] && [ ! -L "/modules/$module.ko" ] || die foundation-provider-missing
        case "$module" in
            bd71827) expected=ad7efdbce62e73b3206b2130e5d46d724a4c604bd7506fcaa656f2bda4e48e2b ;;
            bd71827-regulator) expected=a3c9eded197be1f1dfaf3159bff12487555f75e456ab8aa686063707ff48db64 ;;
        esac
        digest=$(bb sha256sum "/modules/$module.ko") || die foundation-provider-hash
        [ "${digest%% *}" = "$expected" ] || die foundation-provider-hash
        bb insmod "/modules/$module.ko" || die foundation-provider-load
    fi
done
i=0
while ! bb test -b "$SYSTEM" || ! bb test -b "$DATA"; do
    [ "$i" -lt 25 ] || die block-readiness
    i=$((i + 1)); bb sleep 1
done
for path in "$SYSTEM" "$DATA" "$PARENT" "$LOOP"; do
    bb test -b "$path" && [ ! -L "$path" ] || die block-identity
    [ "$(bb readlink -f "$path")" = "$path" ] || die block-canonical
done
PN=${PARENT##*/}; DN=${DATA##*/}; LN=${LOOP##*/}; SLN=${SYSTEM##*/}
parent_sys=$(bb readlink -f "/sys/class/block/$PN")
for name in "$DN"; do
    resolved=$(bb readlink -f "/sys/class/block/$name")
    [ "${resolved%/*}" = "$parent_sys" ] || die parent-mapping
    [ -r "/sys/class/block/$name/partition" ] || die not-partition
done
[ "$(bb cat "/sys/class/block/$PN/size")" = "$PARENT_SECTORS" ] || die parent-size
[ "$(bb cat "/sys/class/block/$DN/start")" = "$DS" ] && [ "$(bb cat "/sys/class/block/$DN/size")" = "$DC" ] || die data-mapping
for name in "$DN" "$PN"; do
    for holder in /sys/class/block/"$name"/holders/*; do [ ! -e "$holder" ] || die block-holder; done
done
bb awk -v s="$SYSTEM" -v d="$DATA" -v p="$PARENT" '$1==s || $1==d || $1==p {bad=1} END {exit bad}' /proc/mounts || die existing-mount
# mountinfo device numbers also catch a mounted /dev/root or another alias.
data_dev=$(bb cat "/sys/class/block/$DN/dev")
parent_dev=$(bb cat "/sys/class/block/$PN/dev")
for dev in "$data_dev" "$parent_dev"; do
    case "$dev" in *[!0-9:]*|''|:*|*:) die device-number ;; esac
done
bb awk -v d="$data_dev" -v p="$parent_dev" '$3==d || $3==p {bad=1} END {exit bad}' /proc/self/mountinfo || die existing-mount-alias
bb awk '$1=="g_mass_storage" || $1=="g_file_storage" {bad=1} END {exit bad}' /proc/modules || die USB-export-module
for lun in /sys/kernel/config/usb_gadget/*/functions/mass_storage.*/lun.*/file; do
    [ ! -e "$lun" ] || [ -z "$(bb cat "$lun")" ] || die USB-export-LUN
done
# Successful exclusive attach, not a failed vacancy query, grants ownership.
[ -z "$(bb losetup "$LOOP" 2>/dev/null || :)" ] || die loop-occupied
[ -z "$(bb losetup "$SYSTEM" 2>/dev/null || :)" ] || die system-loop-occupied
/usr/bin/ereaderos-storage --device "$DATA" || die data-offset-policy
bb losetup -o 8192 "$LOOP" "$DATA"
DATA_ATTACHED=1
[ "$(bb losetup "$LOOP")" = "$LOOP: 8192 $DATA" ] || die owned-loop-backing
[ "$(bb cat "/sys/class/block/$LN/loop/offset")" = 8192 ] || die owned-loop-offset
own_mount "$LOOP" /mnt/us -t vfat -o rw,nosuid,nodev
bb awk '$2=="/mnt/us" && $3=="vfat" {n=split($4,a,",");for(i=1;i<=n;i++)if(a[i]=="rw")rw=1} END {exit !rw}' /proc/mounts || die data-not-rw
image_identity() {
    for parent in /mnt /mnt/us /mnt/us/.ereaderos; do
        [ -d "$parent" ] && [ ! -L "$parent" ] || die image-parent
        [ "$(bb readlink -f "$parent")" = "$parent" ] || die image-parent-canonical
    done
    [ -f "$IMAGE" ] && [ ! -L "$IMAGE" ] || die image-file
    [ "$(bb readlink -f "$IMAGE")" = "$IMAGE" ] || die image-canonical
    [ "$(bb stat -c '%s' "$IMAGE")" = 536870912 ] || die image-size
    [ "$(bb stat -c '%h' "$IMAGE")" = 1 ] || die image-hardlink
    bb stat -c '%d:%i:%s' "$IMAGE"
}
IMAGE_ID=$(image_identity) || die image-identity
image_hash=$(bb sha256sum "$IMAGE") || die image-hash-read
[ "${image_hash%% *}" = "$IMAGE_SHA" ] || die image-hash
[ "$(image_identity)" = "$IMAGE_ID" ] || die image-identity-changed
bb losetup -r -o 0 "$SYSTEM" "$IMAGE"
SYSTEM_ATTACHED=1
[ "$(bb losetup "$SYSTEM")" = "$SYSTEM: 0 $IMAGE" ] || die owned-system-backing
[ "$(bb cat "/sys/class/block/$SLN/loop/offset")" = 0 ] || die owned-system-offset
[ "$(bb cat "/sys/class/block/$SLN/ro")" = 1 ] || die owned-system-ro
[ "$(bb cat "/sys/class/block/$SLN/size")" = 1048576 ] || die owned-system-size
[ "$(image_identity)" = "$IMAGE_ID" ] || die image-identity-changed
image_hash=$(bb sha256sum "$IMAGE") || die image-hash-read
[ "${image_hash%% *}" = "$IMAGE_SHA" ] || die image-hash-changed
number() { bb dd if="$SYSTEM" bs=1 skip="$1" count="$2" 2>/dev/null | bb od -An "$3" | bb tr -d ' \n'; }
[ "$(number 1080 2 -tu2)" = 61267 ] || die ext4-magic
[ "$(number 1082 2 -tu2)" = 1 ] || die ext4-not-clean
[ "$(number 1028 4 -tu4)" = 131072 ] && [ "$(number 1048 4 -tu4)" = 2 ] || die ext4-geometry
incompat=$(number 1120 4 -tu4)
case "$incompat" in ''|*[!0-9]*) die ext4-flags ;; esac
[ $((incompat & 4)) = 0 ] || die ext4-needs-recovery
own_mount "$SYSTEM" "$NEWROOT" -t ext4 -o ro,noload
bb awk -v t="$NEWROOT" '$2==t && $3=="ext4" {n=split($4,a,",");for(i=1;i<=n;i++)if(a[i]=="ro")ro=1} END {exit !ro}' /proc/mounts || die system-not-ro
bb test -x "$NEWROOT/bin/busybox" && bb test -L "$NEWROOT/sbin/init" || die existing-init
[ "$(bb readlink "$NEWROOT/sbin/init")" = ../bin/busybox ] || die init-target
[ "$(image_identity)" = "$IMAGE_ID" ] || die image-identity-changed
image_hash=$(bb sha256sum "$IMAGE") || die image-hash-read
[ "${image_hash%% *}" = "$IMAGE_SHA" ] || die image-hash-changed
[ ! -e "$PROFILE" ] && [ ! -L "$PROFILE" ] || die staged-profile-occupied
IMAGE_DEV=${IMAGE_ID%%:*}; image_tail=${IMAGE_ID#*:}; IMAGE_INO=${image_tail%%:*}
(umask 077; set -C; printf 'ereaderos-staged-system.v1 %s %s %s %s %s 536870912\n' "$SYSTEM" "$IMAGE" "$IMAGE_SHA" "$IMAGE_DEV" "$IMAGE_INO" > "$PROFILE") || die staged-profile-write
bb chmod 0600 "$PROFILE" || die staged-profile-mode
[ "$(bb stat -c '%u:%g:%a:%h' "$PROFILE")" = 0:0:600:1 ] || die staged-profile-metadata
[ "$(bb stat -c '%s' "$PROFILE")" -le 256 ] || die staged-profile-size
PROFILE_ID=$(bb stat -c '%d:%i' "$PROFILE") || die staged-profile-identity
PROFILE_WRITTEN=1
[ "$(mount_source /mnt/us)" = "$LOOP" ] && [ -z "$(mount_source "$NEWROOT/mnt/us")" ] || die move-data-topology
bb mount -o move /mnt/us "$NEWROOT/mnt/us"
DATA_MOVED=1
[ "$(mount_source "$NEWROOT/mnt/us")" = "$LOOP" ] && [ -z "$(mount_source /mnt/us)" ] || die move-data-readback
IMAGE_ACCESS=$NEWROOT$IMAGE
own_mount tmpfs "$NEWROOT/tmp" -t tmpfs -o size=32m,mode=1777,nosuid,nodev
for source in /dev /sys /proc /run; do
    target="$NEWROOT$source"
    current=$(mount_source "$source")
    [ -n "$current" ] && [ -z "$(mount_source "$target")" ] || die move-topology
    OWNED="$target:$current $OWNED"
    bb mount -o move "$source" "$target"
done
echo BOOTSTRAP_PRECOMMIT_READY
COMMIT=1
# BusyBox deletes the old root here. Shell cleanup cannot cover failures after exec.
exec /bin/busybox switch_root "$NEWROOT" /sbin/init
