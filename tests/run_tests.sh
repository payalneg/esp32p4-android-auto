#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-/tmp/vesc-tests-build}"

make -C "$SCRIPT_DIR" BUILD_DIR="$BUILD_DIR" test "$@"
