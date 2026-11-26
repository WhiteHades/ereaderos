#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Describes this Kindle for ereaderOS in ereaderos-this-kindle.txt on its drive:
# hardware names only. The installer on a computer offers to share it.
. "$(dirname "$0")/common.sh"
eips -c >/dev/null 2>&1
out=/mnt/us/ereaderos-this-kindle.txt
sh "$ext/bin/probe.sh" > "$out.part" 2>/dev/null && mv "$out.part" "$out" || { rm -f "$out.part"; stop "describing this Kindle failed."; }
say "This Kindle is described in ereaderos-this-kindle.txt."
say "Connect it to a computer and open the ereaderOS installer to share it."
