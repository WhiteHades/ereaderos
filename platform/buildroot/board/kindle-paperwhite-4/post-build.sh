#!/bin/sh
set -eu

fail()
{
	echo "kindle-paperwhite-4 post-build: $*" >&2
	exit 1
}

[ "$#" -eq 1 ] || fail "expected the Buildroot target directory"
target_dir=$1
[ -d "$target_dir" ] || fail "target directory is missing"
[ -f "$target_dir/etc/issue" ] && [ ! -L "$target_dir/etc/issue" ] ||
	fail "PW4 issue marker is missing or not a regular file"
[ -f "$target_dir/etc/hostname" ] && [ ! -L "$target_dir/etc/hostname" ] ||
	fail "PW4 hostname marker is missing or not a regular file"
grep -Fxq 'ereaderOS development foundation' "$target_dir/etc/issue" ||
	fail "target rootfs is not the Kindle PW4 foundation config"
grep -Fxq 'ereaderos' "$target_dir/etc/hostname" ||
	fail "target hostname is not ereaderos"

[ -d "$target_dir/etc" ] && [ ! -L "$target_dir/etc" ] ||
	fail "target etc directory is missing or not a directory"
fstab=$target_dir/etc/fstab
[ -f "$fstab" ] && [ ! -L "$fstab" ] || fail "target fstab is missing or not a regular file"

devpts_state()
{
	awk '
		/^[[:space:]]*(#|$)/ { next }
		$1 == "devpts" || $2 == "/dev/pts" || $3 == "devpts" {
			count++
			if (NF != 6 || $1 != "devpts" || $2 != "/dev/pts" ||
			    $3 != "devpts" || $5 != "0" || $6 != "0") {
				bad = 1
			} else if ($4 == "defaults,gid=5,mode=620,ptmxmode=0666") {
				state = "before"
			} else if ($4 == "defaults,gid=5,mode=620") {
				state = "after"
			} else {
				bad = 1
			}
		}
		END {
			if (bad || count != 1) exit 1
			print state
		}
	' "$1"
}

state=$(devpts_state "$fstab") || fail "fstab must contain exactly one supported devpts row"
[ "$state" = "after" ] && exit 0

tmp=$(mktemp "$target_dir/etc/.fstab.XXXXXX") || fail "cannot create temporary fstab"
trap 'rm -f "$tmp"' EXIT HUP INT TERM
cp -p "$fstab" "$tmp" || fail "cannot preserve fstab metadata"
sed -E -i \
	's@^([[:space:]]*devpts[[:space:]]+/dev/pts[[:space:]]+devpts[[:space:]]+defaults,gid=5,mode=620),ptmxmode=0666([[:space:]]+0[[:space:]]+0[[:space:]]*)$@\1\2@' \
	"$tmp" || fail "cannot remove unsupported devpts option"
[ "$(devpts_state "$tmp")" = "after" ] ||
	fail "rewritten fstab failed post-build validation"
mv -f "$tmp" "$fstab" || fail "cannot install corrected fstab"
