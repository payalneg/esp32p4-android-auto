#!/usr/bin/env python3
"""Stage the USB recovery "head" of each board's merged image.

USB flashing writes a merged image at 0x0. Instead of bundling a second
~4.8 MB copy of every board, the app bundles only the first 0x20000 bytes: the
0xFF padding and the bootloader (at 0x2000) plus the partition table (at
0x8000). At flash time `FirmwareUpdater.usbImageFor` appends the application
.bin at 0x20000 to rebuild the full image.

Offsets/files come straight from each board's `flasher_args.json`, so this runs
without esptool.

Usage: stage_firmware_heads.py <repo-root> <asset-dir> <board> [<board> ...]
"""
import json
import os
import sys

HEAD = 0x20000


def main(argv):
    if len(argv) < 4:
        print("usage: stage_firmware_heads.py <root> <dest> <board>...", file=sys.stderr)
        return 2
    root, dest, boards = argv[1], argv[2], argv[3:]
    for board in boards:
        bdir = os.path.join(root, "build_%s" % board)
        with open(os.path.join(bdir, "flasher_args.json"), encoding="utf-8") as f:
            args = json.load(f)
        head = bytearray(b"\xff" * HEAD)
        for addr, name in args["flash_files"].items():
            offset = int(addr, 0)
            if offset >= HEAD:
                continue
            with open(os.path.join(bdir, name), "rb") as f:
                data = f.read()
            if offset + len(data) > HEAD:
                raise SystemExit(
                    "stage_firmware_asset: %s/%s overruns the head" % (board, name))
            head[offset:offset + len(data)] = data
        if head[0x2000] != 0xE9:
            raise SystemExit(
                "stage_firmware_asset: %s has no bootloader at 0x2000" % board)
        out = os.path.join(dest, "esp32p4_android_auto-%s-head.bin" % board)
        with open(out, "wb") as f:
            f.write(head)
        print("stage_firmware_asset: recovery head %s: %d bytes" % (board, len(head)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
