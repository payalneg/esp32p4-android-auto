#!/bin/bash
set -euo pipefail

BOARD_DIR="$(cd "$(dirname "$0")" && pwd)"
RPI_COMMON_DIR="$(cd "${BOARD_DIR}/../raspberrypi" && pwd)"
DTC="${HOST_DIR}/bin/dtc"
GENIMAGE_CFG="${BINARIES_DIR}/genimage.cfg"
GENIMAGE_TMP="${BUILD_DIR}/genimage.tmp"

# 1. Install working config.txt and cmdline.txt into rpi-firmware/
install -m 0644 "${BOARD_DIR}/config.txt"  "${BINARIES_DIR}/rpi-firmware/config.txt"
install -m 0644 "${BOARD_DIR}/cmdline.txt" "${BINARIES_DIR}/rpi-firmware/cmdline.txt"

# 2. Compile mini-UART console overlay & copy MCP2515 CAN overlay into rpi-firmware/overlays/
mkdir -p "${BINARIES_DIR}/rpi-firmware/overlays"
"${DTC}" -q -@ -I dts -O dtb \
    -o "${BINARIES_DIR}/rpi-firmware/overlays/pi3a-mini-uart-console.dtbo" \
    "${BOARD_DIR}/pi3a-mini-uart-console.dts"
MCP_DTBO="${BUILD_DIR}/linux-custom/arch/arm/boot/dts/overlays/mcp2515-can0.dtbo"
if [ -f "${MCP_DTBO}" ]; then
    install -m 0644 "${MCP_DTBO}" "${BINARIES_DIR}/rpi-firmware/overlays/mcp2515-can0.dtbo"
fi

# 3. Generate DMA-fixed DTB (bcm2837-rpi-3-a-plus-sd-dma.dtb) from the freshly built DTB.
#    Adds peripheral bus window <0x7e000000 0x3f000000 0x01000000> to /soc/dma-ranges
#    so bcm2835-sdhost DMA works reliably on Pi 3A+ with 64-bit kernel.
ORIG_DTB="${BINARIES_DIR}/bcm2837-rpi-3-a-plus.dtb"
DMA_DTB="${BINARIES_DIR}/bcm2837-rpi-3-a-plus-sd-dma.dtb"
TMP_DTS="$(mktemp)"
trap 'rm -f "${TMP_DTS}"' EXIT

"${DTC}" -q -I dtb -O dts -o "${TMP_DTS}" "${ORIG_DTB}"
python3 - "${TMP_DTS}" <<'PY'
import re, sys
path = sys.argv[1]
text = open(path, "r", encoding="utf-8").read()
pat = re.compile(r'(dma-ranges\s*=\s*<0xc0000000\s+0x00?\s+0x3f000000)(>;)')
new_text, n = pat.subn(r'\1 0x7e000000 0x3f000000 0x1000000\2', text, count=1)
if n != 1:
    if "0x7e000000 0x3f000000 0x1000000" in text:
        sys.exit(0)
    sys.stderr.write("post-image: failed to patch /soc/dma-ranges in DTB\n")
    sys.exit(1)
open(path, "w", encoding="utf-8").write(new_text)
PY
"${DTC}" -q -I dts -O dtb -o "${DMA_DTB}" "${TMP_DTS}"

# 4. Generate genimage.cfg including both DTBs, rpi-firmware/*, and Image
FILES=()
for i in "${BINARIES_DIR}"/*.dtb "${BINARIES_DIR}"/rpi-firmware/*; do
    [ -e "${i}" ] || continue
    FILES+=( "${i#${BINARIES_DIR}/}" )
done

KERNEL="$(sed -n 's/^kernel=//p' "${BINARIES_DIR}/rpi-firmware/config.txt")"
FILES+=( "${KERNEL}" )

BOOT_FILES="$(printf '\\t\\t\\t"%s",\\n' "${FILES[@]}")"
sed "s|#BOOT_FILES#|${BOOT_FILES}|" "${RPI_COMMON_DIR}/genimage.cfg.in" > "${GENIMAGE_CFG}"

# 5. Build sdcard.img
ROOTPATH_TMP="$(mktemp -d)"
trap 'rm -f "${TMP_DTS}"; rm -rf "${ROOTPATH_TMP}"' EXIT
rm -rf "${GENIMAGE_TMP}"

genimage \
    --rootpath "${ROOTPATH_TMP}" \
    --tmppath "${GENIMAGE_TMP}" \
    --inputpath "${BINARIES_DIR}" \
    --outputpath "${BINARIES_DIR}" \
    --config "${GENIMAGE_CFG}"
