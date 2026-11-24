#!/usr/bin/env bash
# Builds the ereaderOS installer for Linux and Windows into build/installer and
# prints each size raw and compressed. macOS builds in .github/workflows/installer.yml.
#   scripts/installer.sh
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
out=$root/build/installer
mkdir -p "$out"
cd "$root/tools/installer"
export CARGO_TARGET_DIR=$out/target
# Rune is a path dependency, so cargo shows its warnings: quiet unless a build fails.
cargo build --release --quiet 2>/dev/null || cargo build --release
# Fat LTO overflows an LLVM limit on the Windows target; thin LTO builds it.
export CARGO_PROFILE_RELEASE_LTO=thin
cargo build --release --quiet --target x86_64-pc-windows-gnu 2>/dev/null || cargo build --release --target x86_64-pc-windows-gnu
cp "$CARGO_TARGET_DIR"/release/ereaderos-installer "$out/ereaderos-installer-linux-x86_64"
cp "$CARGO_TARGET_DIR"/x86_64-pc-windows-gnu/release/ereaderos-installer.exe "$out/ereaderos-installer-windows-x86_64.exe"
cd "$out"
for f in ereaderos-installer-linux-x86_64 ereaderos-installer-windows-x86_64.exe; do
    rm -f "$f.zip" && zip -q -9 -X "$f.zip" "$f"
    printf '%-40s %9d B, %9d B zipped\n' "$f" "$(stat -c %s "$f")" "$(stat -c %s "$f.zip")"
done
