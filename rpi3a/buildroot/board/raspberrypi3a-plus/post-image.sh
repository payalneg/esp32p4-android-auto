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

# 3. Generate DMA-fixed + MCP2515-enabled DTBs for Pi 3A+, Pi 3B, and Pi 3B+:
#    - Adds peripheral bus window <0x7e000000 0x3f000000 0x01000000> to /soc/dma-ranges
#      so bcm2835-sdhost DMA works reliably on Pi 3 with 64-bit kernel.
#    - Enables SPI0 (spi@7e204000) with Microchip MCP2515 (8 MHz crystal, CE0=GPIO8,
#      INT=GPIO25 falling-edge, 2 MHz SPI clock for 1k/2k 5V->3.3V dividers).
LINUX_DTS_DIR="${BUILD_DIR}/linux-custom/arch/arm64/boot/dts/broadcom"
TMP_DTS="$(mktemp)"
trap 'rm -f "${TMP_DTS}"' EXIT

patch_pi3_dtb() {
    local src_dtb="$1"
    local dst_dtb="$2"
    local use_dwc_otg="${3:-0}"
    [ -f "${src_dtb}" ] || return 0
    "${DTC}" -q -I dtb -O dts -o "${TMP_DTS}" "${src_dtb}"
    python3 - "${TMP_DTS}" "${use_dwc_otg}" <<'PY'
import re, sys

path = sys.argv[1]
use_dwc_otg = (len(sys.argv) > 2 and sys.argv[2] == "1")
text = open(path, "r", encoding="utf-8").read()

# 3a. Patch /soc/dma-ranges (NOTE: /soc/ranges already contains "0x7e000000 0x3f000000 0x1000000",
#     so always match dma-ranges explicitly!)
pat = re.compile(r'(dma-ranges\s*=\s*<0xc0000000\s+0x00?\s+0x3f000000)(>;)')
text, n = pat.subn(r'\1 0x7e000000 0x3f000000 0x1000000\2', text, count=1)
if n != 1:
    if not re.search(r'dma-ranges\s*=\s*<0xc0000000\s+0x00?\s+0x3f000000\s+0x7e000000', text):
        sys.stderr.write("post-image: failed to patch /soc/dma-ranges in DTB\n")
        sys.exit(1)

# 3b. Enable SPI0 + MCP2515 (8 MHz crystal, CE0=GPIO8, INT=GPIO25)
if "microchip,mcp2515" not in text:
    phandles = [int(x, 0) for x in re.findall(r'phandle\s*=\s*<(0x[0-9a-fA-F]+|\d+)>;', text)]
    next_ph = (max(phandles) if phandles else 0x100) + 1
    ph_osc = next_ph
    ph_spi_pins = next_ph + 1
    ph_spi_cs = next_ph + 2
    ph_mcp_int = next_ph + 3

    m_gpio = re.search(r'gpio@7e200000\s*\{.*?\bphandle\s*=\s*<(0x[0-9a-fA-F]+|\d+)>;', text, re.S)
    if not m_gpio:
        sys.stderr.write("post-image: failed to find gpio@7e200000 phandle\n")
        sys.exit(1)
    gpio_ph = int(m_gpio.group(1), 0)

    # Insert pinmux children inside gpio@7e200000 right after its phandle line
    gpio_children = (
        f"\n\n\t\t\tspi0-mcp-pins {{\n"
        f"\t\t\t\tbrcm,pins = <0x09 0x0a 0x0b>;\n"
        f"\t\t\t\tbrcm,function = <0x04>;\n"
        f"\t\t\t\tphandle = <0x{ph_spi_pins:x}>;\n"
        f"\t\t\t}};\n\n"
        f"\t\t\tspi0-mcp-cs {{\n"
        f"\t\t\t\tbrcm,pins = <0x08>;\n"
        f"\t\t\t\tbrcm,function = <0x01>;\n"
        f"\t\t\t\tphandle = <0x{ph_spi_cs:x}>;\n"
        f"\t\t\t}};\n\n"
        f"\t\t\tmcp2515-int-pin {{\n"
        f"\t\t\t\tbrcm,pins = <0x19>;\n"
        f"\t\t\t\tbrcm,function = <0x00>;\n"
        f"\t\t\t\tbrcm,pull = <0x00>;\n"
        f"\t\t\t\tphandle = <0x{ph_mcp_int:x}>;\n"
        f"\t\t\t}};"
    )
    text = text[:m_gpio.end()] + gpio_children + text[m_gpio.end():]

    # Insert 8 MHz fixed-clock node under root /
    osc_node = (
        f"\n\tcan0-osc {{\n"
        f"\t\tcompatible = \"fixed-clock\";\n"
        f"\t\t#clock-cells = <0x00>;\n"
        f"\t\tclock-frequency = <0x7a1200>;\n"
        f"\t\tphandle = <0x{ph_osc:x}>;\n"
        f"\t}};\n"
    )
    m_root = re.search(r'(\n\t__symbols__\s*\{|\n\};\s*$)', text)
    if not m_root:
        sys.stderr.write("post-image: failed to find root insertion point for can0-osc\n")
        sys.exit(1)
    text = text[:m_root.start()] + osc_node + text[m_root.start():]

    # Patch spi@7e204000 block
    m_spi = re.search(r'(spi@7e204000\s*\{)(.*?)(\n\t\t\};)', text, re.S)
    if not m_spi:
        sys.stderr.write("post-image: failed to find spi@7e204000 node\n")
        sys.exit(1)
    spi_body = re.sub(r'status\s*=\s*"disabled";', 'status = "okay";', m_spi.group(2), count=1)
    spi_extra = (
        f"\n\t\t\tpinctrl-names = \"default\";"
        f"\n\t\t\tpinctrl-0 = <0x{ph_spi_pins:x} 0x{ph_spi_cs:x}>;"
        f"\n\t\t\tcs-gpios = <0x{gpio_ph:x} 0x08 0x01>;"
        f"\n\n\t\t\tmcp2515@0 {{"
        f"\n\t\t\t\tcompatible = \"microchip,mcp2515\";"
        f"\n\t\t\t\treg = <0x00>;"
        f"\n\t\t\t\tpinctrl-names = \"default\";"
        f"\n\t\t\t\tpinctrl-0 = <0x{ph_mcp_int:x}>;"
        f"\n\t\t\t\tclocks = <0x{ph_osc:x}>;"
        f"\n\t\t\t\tinterrupt-parent = <0x{gpio_ph:x}>;"
        f"\n\t\t\t\tinterrupts = <0x19 0x02>;"
        f"\n\t\t\t\tspi-max-frequency = <0x1e8480>;"
        f"\n\t\t\t}};"
    )
    text = text[:m_spi.start()] + m_spi.group(1) + spi_body + spi_extra + m_spi.group(3) + text[m_spi.end():]

# 3c. On Pi 3B / 3B+ switch usb@7e980000 from bcm2835-usb (captured by peripheral-only dwc2)
#     to bcm2708-usb so native dwc_otg host driver brings up the onboard USB hub + 4 USB ports.
if use_dwc_otg:
    m_usb = re.search(r'(usb@7e980000\s*\{)(.*?)(\n\t\t\};)', text, re.S)
    if m_usb:
        ub = m_usb.group(2)
        ub = re.sub(r'compatible\s*=\s*"brcm,bcm2835-usb";', 'compatible = "brcm,bcm2708-usb";', ub, count=1)
        ub = re.sub(r'reg\s*=\s*<0x7e980000\s+0x10000>;',
                    'reg = <0x7e980000 0x10000 0x7e006000 0x1000>;', ub, count=1)
        ub = re.sub(r'interrupts\s*=\s*<0x01\s+0x09>;',
                    'interrupt-names = "usb", "soft";\n\t\t\tinterrupts = <0x01 0x09 0x02 0x00>;', ub, count=1)
        text = text[:m_usb.start()] + m_usb.group(1) + ub + m_usb.group(3) + text[m_usb.end():]

open(path, "w", encoding="utf-8").write(text)
PY
    "${DTC}" -q -@ -I dts -O dtb -o "${dst_dtb}" "${TMP_DTS}"
}

for name in bcm2837-rpi-3-a-plus bcm2837-rpi-3-b bcm2837-rpi-3-b-plus; do
    SRC_DTB="${LINUX_DTS_DIR}/${name}.dtb"
    [ -f "${SRC_DTB}" ] || SRC_DTB="${BINARIES_DIR}/${name}.dtb"
    USE_OTG=0
    case "${name}" in
        bcm2837-rpi-3-b|bcm2837-rpi-3-b-plus) USE_OTG=1 ;;
    esac
    patch_pi3_dtb "${SRC_DTB}" "${BINARIES_DIR}/${name}.dtb" "${USE_OTG}"
done
cp -f "${BINARIES_DIR}/bcm2837-rpi-3-a-plus.dtb" "${BINARIES_DIR}/bcm2837-rpi-3-a-plus-sd-dma.dtb"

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
