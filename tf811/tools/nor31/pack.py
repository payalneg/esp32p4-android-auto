#!/usr/bin/env python3
# Assemble candidate NOR payload and environment, never program a device.
import argparse, hashlib, struct, zlib
from pathlib import Path
ap = argparse.ArgumentParser()
ap.add_argument("--images", type=Path, required=True)
ap.add_argument("--env", type=Path, required=True)
a = ap.parse_args()
out = a.images

# Keep boot0/package [0,0x60000) and factory tail [0xf90000,0x1000000).
start, end = 0x60000, 0xf90000
body = bytearray(b"\xff" * (end-start))
for filename, offset, limit in [
    ("tf811-nor.dtb", 0x60000, 0x70000),
    ("uImage", 0x70000, 0x4e0000),
    ("rootfs.sqsh", 0x4e0000, 0xe70000),
]:
    data = (out/filename).read_bytes()
    assert len(data) <= limit-offset, filename
    body[offset-start:offset-start+len(data)] = data
    print(filename, hex(offset), len(data), hashlib.sha256(data).hexdigest())
# 0xe70000..0xf90000 is erased JFFS2 persist, initialized by S00persist.
(out/"nor-payload-060000-f90000.bin").write_bytes(body)

env = a.env.read_bytes()
assert len(env)==0x20000
assert struct.unpack_from("<I",env)[0]==zlib.crc32(env[4:])
entries = env[4:env.index(b"\0\0", 4)].split(b"\0")
args = "console=ttyS0,115200 earlycon=uart8250,mmio32,0x02500000 clk_ignore_unused root=/dev/mtdblock3 rootfstype=squashfs rootwait ro loglevel=7 f800_drm.fbdev=1"
cmd = "run tfargs tfprobe tfkernel tfdt tfboot"
updates = {
    b"tfargs": ("setenv bootargs "+args).encode(),
    b"tfprobe": b"sf probe 0:0 24000000",
    b"tfkernel": b"sf read 40800000 70000 470000",
    b"tfdt": b"sf read 40f00000 60000 10000",
    b"tfboot": b"bootm 40800000 - 40f00000",
    b"bootcmd": b"run tf811_nor",
    b"boot_normal": b"run tf811_nor",
    b"tf811_nor": cmd.encode(),
    b"setargs_nor": ("setenv bootargs "+args).encode(),
    b"nor_root": b"/dev/mtdblock3",
    b"rootfstype": b"squashfs",
    b"bootdelay": b"3",
}
result=[]
for entry in entries:
    key=entry.split(b"=",1)[0]
    if key in updates:
        result.append(key+b"="+updates.pop(key))
    else:
        result.append(entry)
result += [k+b"="+v for k,v in updates.items()]
payload=b"\0".join(result)+b"\0\0"
assert len(payload)<=len(env)-4
payload=payload.ljust(len(env)-4,b"\0")
candidate=struct.pack("<I",zlib.crc32(payload))+payload
assert len(candidate)==0x20000
(out/"env-nor-candidate.bin").write_bytes(candidate)
for n in ["nor-payload-060000-f90000.bin","env-nor-candidate.bin"]:
    f=out/n
    print(n, f.stat().st_size, hashlib.sha256(f.read_bytes()).hexdigest())
print("Candidate only: bootcmd must be tested on hardware before committing.")
