#!/usr/bin/env bash
# Rebuild the ESP32-C6 ESP-Hosted slave firmware that the P4 image embeds and
# OTA-flashes at boot (main/c6_ota.c, components/c6_ota_partition/).
#
# The slave project itself is a scratch copy of the esp_hosted example and is
# NOT in git (see .gitignore: tools/c6_slave_fw/). This script recreates it —
# from the very esp_hosted component the host is built against, so the RPC
# protocol and the version string the host compares really match — applies the
# configuration the head unit needs, builds it and refreshes the embedded blob.
#
# Configuration this script pins (keep in step with sdkconfig.defaults on the
# host side):
#
#   CONFIG_BT_LE_MAX_CONNECTIONS=6   the controller's own link ceiling. The
#       controller-only default is 3, and the host advertises 6
#       (CONFIG_BT_NIMBLE_MAX_CONNECTIONS): with 3 the fourth link is refused
#       by the radio, which shows up as "sometimes the battery will not
#       connect, sometimes the navigator app has no link".
#
# After a successful build, bump C6_CFG_TAG in main/c6_ota.c: the version check
# compares esp_hosted major.minor, and that does not change when only the
# configuration does, so the tag is what makes existing units reflash once.
#
# Usage: scripts/build_c6_slave_fw.sh [--no-pack]
# Requirements: an exported ESP-IDF (idf.py + the riscv32 toolchain) and gzip.
#
# On a busy desktop ~900 files compiled in parallel can exhaust the Windows
# commit charge before they exhaust the CPU (cc1: "out of memory allocating
# 65536 bytes" while plenty of physical RAM is free). Slower but reliable:
#   IDF_PY_BUILD_JOBS=2 scripts/build_c6_slave_fw.sh

set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
proj="$repo/tools/c6_slave_fw"
blob="$repo/components/c6_ota_partition/slave_fw_bin/network_adapter.bin.gz"

pack=1
[[ "${1:-}" == "--no-pack" ]] && pack=0

if ! command -v idf.py >/dev/null; then
    echo "idf.py not in PATH — source ESP-IDF's export.sh first" >&2
    exit 1
fi

# ---- 1. scratch copy of the slave project, same esp_hosted as the host ----
src="$repo/managed_components/espressif__esp_hosted/slave"
if [[ ! -d "$src" ]]; then
    echo "esp_hosted component missing — run 'idf.py reconfigure' in the repo root first" >&2
    exit 1
fi
rm -rf "$proj"
mkdir -p "$(dirname "$proj")"
cp -R "$src" "$proj"

# ---- 2. the link budget ----
cfg="$proj/sdkconfig.defaults.esp32c6"
if ! grep -q '^CONFIG_BT_LE_MAX_CONNECTIONS=' "$cfg"; then
    cat >> "$cfg" <<'EOF'

# Concurrent BLE links the controller will hold (controller-only default: 3).
# Must equal CONFIG_BT_NIMBLE_MAX_CONNECTIONS in the host sdkconfig.defaults.
CONFIG_BT_LE_MAX_CONNECTIONS=6
EOF
fi

# ---- 3. build ----
cd "$proj"
idf.py set-target esp32c6
idf.py build

bin="$proj/build/network_adapter.bin"
ver="$(sed -n 's/^#define PROJECT_VERSION_\(MAJOR\|MINOR\|PATCH\)_1 \([0-9]*\)$/\2/p' \
        main/esp_hosted_coprocessor_fw_ver.h | paste -sd. -)"
echo
echo "C6 slave built: $bin (esp_hosted $ver)"

# Never ship a controller with the old ceiling — it is the whole reason this
# script exists.
if ! grep -q '^CONFIG_BT_LE_MAX_CONNECTIONS=6$' build/config/sdkconfig.h 2>/dev/null \
   && ! grep -q '^#define CONFIG_BT_LE_MAX_CONNECTIONS 6$' build/config/sdkconfig.h; then
    echo "ERROR: CONFIG_BT_LE_MAX_CONNECTIONS=6 is not in the built config" >&2
    grep -n 'BT_LE_MAX_CONNECTIONS' build/config/sdkconfig.h || true
    exit 1
fi
if ! grep -q '^#define CONFIG_BT_NIMBLE_ENABLED 1$' build/config/sdkconfig.h; then
    : # controller-only build, as expected
else
    echo "ERROR: slave built with the NimBLE host — not a controller-only image" >&2
    exit 1
fi

# ---- 4. pack ----
if [[ $pack -eq 1 ]]; then
    gzip -9 -c "$bin" > "$blob"
    echo "packed:         $blob ($(stat -c %s "$blob" 2>/dev/null || stat -f %z "$blob") B)"
    echo
    echo "Next: bump C6_CFG_TAG in main/c6_ota.c so existing units take it."
fi
