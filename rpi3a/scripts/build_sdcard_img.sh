#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
BR_DIR="${BUILDROOT_DIR:-$HOME/buildroot}"

"$SCRIPT_DIR/sync_to_buildroot.sh"
make -C "$BR_DIR" -j"$(nproc)"

mkdir -p "$REPO_ROOT/build_rpi3a"
VER="$(tr -d '\r\n' < "$REPO_ROOT/version.txt" 2>/dev/null || echo 1.4.12)"
OUT="$REPO_ROOT/build_rpi3a/vesc-display-rpi3a-sdcard-${VER}.img.xz"
echo "Compressing $BR_DIR/output/images/sdcard.img -> $OUT ..."
xz -T0 -6 -c "$BR_DIR/output/images/sdcard.img" > "$OUT"
ls -lh "$BR_DIR/output/images/sdcard.img" "$OUT"
