"""Validate a TF811 app update before bump, staging and APK distribution."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import struct
import zipfile

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.exceptions import InvalidSignature

ROOT = Path(__file__).resolve().parents[1]
OTA = ROOT / "tf811/ota"
ASSET = ROOT / "flutter-application/assets/firmware/vesc-display-tf811.tf811"
BASE = "50112be849bdb13256f7abf6f424ccef32b66163bf4fbed765b428ac179507dd"


def validate(data):
    if not 150 <= len(data) <= 524288 or data[:8] != b"TF811UP1":
        raise ValueError("invalid TF811UP1 package")
    seq, size, payload = struct.unpack_from("<III", data, 8)
    end = 84 + payload
    if not (seq > 0 and 64 <= size <= 4194304 and 64 <= len(data)-end <= 80):
        raise ValueError("invalid lengths or build")
    if data[20:52].hex() != BASE:
        raise ValueError("different immutable TF811 baseline")
    header = (OTA / "tf811_pub.h").read_text(encoding="ascii")
    der = bytes(map(int, header.split("{")[1].split("}")[0].split(",")))
    key = serialization.load_der_public_key(der)
    key.verify(data[end:], data[:end], ec.ECDSA(hashes.SHA256()))
    return seq


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=["check", "stage", "verify", "release"])
    parser.add_argument("apk", nargs="?", type=Path)
    parser.add_argument("suffix", nargs="?", default="")
    args = parser.parse_args()
    source = Path(os.environ.get("TF811_PACKAGE") or OTA / "current.tf811")
    data = source.read_bytes()
    seq = validate(data)
    label = source.with_suffix(".version")
    metadata = label.read_bytes() if label.exists() else b""
    version = f"TF811-{seq}"
    if metadata:
        version, digest = metadata.decode("ascii").split()
        if not re.fullmatch(rf"[0-9]+[.][0-9]+[.][0-9]+-tf811-{seq}", version) or digest != hashlib.sha256(data).hexdigest():
            raise ValueError("TF811 version metadata does not match package")
    if args.action == "stage":
        ASSET.parent.mkdir(parents=True, exist_ok=True)
        if ASSET.exists() and ASSET.read_bytes() != data and validate(ASSET.read_bytes()) >= seq:
            raise ValueError("refusing stale or conflicting TF811 build")
        if source.resolve() != ASSET.resolve():
            tmp = ASSET.with_suffix(".tmp")
            tmp.write_bytes(data)
            tmp.replace(ASSET)
        if metadata:
            ASSET.with_suffix(".version").write_bytes(metadata)
        else:
            ASSET.with_suffix(".version").unlink(missing_ok=True)
    if args.action in ("verify", "release"):
        if not args.apk:
            parser.error("APK required")
        name = "assets/flutter_assets/assets/firmware/" + ASSET.name
        with zipfile.ZipFile(args.apk) as apk:
            if apk.namelist().count(name) != 1 or apk.read(name) != data:
                raise ValueError("TF811 asset missing or stale in APK")
            if metadata and apk.read(name.removesuffix(".tf811") + ".version") != metadata:
                raise ValueError("TF811 version missing or stale in APK")
    if args.action == "release":
        if not re.fullmatch(r"[a-zA-Z0-9._-]*", args.suffix):
            raise ValueError("invalid branch suffix")
        out = ROOT / "release" / f"vesc-display-{version.lower()}{args.suffix}.tf811"
        out.parent.mkdir(exist_ok=True)
        if out.exists() and out.read_bytes() != data:
            raise ValueError("different package already released for this build")
        out.write_bytes(data)
        print(out)
    print(f"{version}: {args.action} OK ({len(data)} bytes)")


if __name__ == "__main__":
    try:
        main()
    except InvalidSignature:
        raise SystemExit("release: invalid TF811 signature")
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as exc:
        raise SystemExit(f"release: TF811: {exc}")
