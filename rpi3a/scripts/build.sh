#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
APP_DIR="$(cd "$SCRIPT_DIR/../app" && pwd)"

# Use Buildroot AArch64 toolchain if present
if [ -d "$HOME/buildroot/output/host/bin" ]; then
    export PATH="$HOME/buildroot/output/host/bin:$PATH"
fi

# Build inside Linux FS by default when repo is on /mnt/* (much faster I/O in WSL)
if [ -z "${BUILD_DIR:-}" ] && [[ "$APP_DIR" == /mnt/* ]]; then
    BUILD_DIR="$HOME/pi-vesc-display-build"
else
    BUILD_DIR="${BUILD_DIR:-$APP_DIR/build}"
fi

echo "Building vesc-display for RPi 3A+ (BUILD_DIR=$BUILD_DIR)..."
make -C "$APP_DIR" BUILD_DIR="$BUILD_DIR" -j"$(nproc)" "$@"
echo "Binary ready: $BUILD_DIR/bin/vesc-display"
