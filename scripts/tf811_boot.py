"""Repack only offline TF811 images; no block devices are accessed."""
import hashlib
from pathlib import Path
import re
import struct
import subprocess as sp
import sys
import zlib


def check(cond, msg):
    if not cond:
        raise SystemExit(f'tf811_boot: {msg}')


kit, tmp = map(Path, sys.argv[1:])
root = tmp / 'root'
nor = root / 'usr/libexec/tf811-nor'
display = '/display@5000000'
B = 65536
raw = int(re.search(r'podofo,max-backlight-raw\s*=\s*<(\d+)>',
                     Path('tf811/buildroot/board/tf811/tf811.dts').read_text())[1])
check(1 <= raw <= 255, f'invalid backlight raw limit: {raw}')


def sha(b):
    return hashlib.sha256(b).hexdigest()


def tree(path, original):
    check(len(original) == B and original[:4] == bytes.fromhex('d00dfeed'),
          f'invalid DTB header/size for {path}')
    path.write_bytes(original)
    for prop, value in [('podofo,max-backlight-raw', raw),
                        ('podofo,max-backlight-percent', max(1, raw*100//255))]:
        sp.run(['fdtput', '-t', 'u', path, display, prop, str(value)], check=True)
        got = int(sp.check_output(['fdtget', '-tu', path, display, prop]))
        check(got == value, f'fdtget mismatch for {prop}: {got} != {value}')
    updated = path.read_bytes().ljust(B, b'\0')
    check(len(updated) == B, f'updated DTB exceeds {B} bytes: {len(updated)}')
    path.write_bytes(updated)
    return updated


kernel = (kit/'zImage').read_bytes()
check(kernel[36:40] == bytes.fromhex('18286f01'), 'invalid zImage magic')
check(struct.unpack_from('<I', kernel, 44)[0] == len(kernel), 'zImage length mismatch')
sd = bytearray((kit/'sd-p1-backup.bin').read_bytes())
safe = tree(root/'etc/tf811-safe.dt', sd[:B])
sd[:B] = safe
installer = tree(nor/'installer.dt', (tmp/'installer.orig').read_bytes())
old_dt = (kit/'nor-base.dt').read_bytes()
new_dt = tree(tmp/'nor.dt', old_dt)
# Keep the verified SPL load/entry addresses. Replace only the uImage data.
i = 16*B
header = bytearray(sd[i:i+64])
magic, _, _, size, addr, entry, _ = struct.unpack_from('>7I', header)
check((magic, addr, entry) == (0x27051956, 0x41000000, 0x41000000), 'unexpected uImage header')
check(len(kernel) <= size, f'kernel {len(kernel)} > slot {size}')
struct.pack_into('>I', header, 12, len(kernel))
struct.pack_into('>I', header, 24, zlib.crc32(kernel))
header[4:8] = bytes(4)
struct.pack_into('>I', header, 4, zlib.crc32(header))
sd[i:i+64+size] = header + kernel.ljust(size, b'\0')
(tmp/'boot').write_bytes(sd)
# Preserve the existing NOR machine's entry shim (r2 = DTB at 0x40f00000).
payload = bytearray((kit/'ota.payload').read_bytes())
boot = payload[B:72*B]
check(boot[:8] == b'ANDROID!' and boot[2048:2060] == bytes.fromhex('00209fe5000000ea0000f040'),
      'invalid NOR Android boot header or entry shim')
ks, _, rs, _, ss, _, _, page = struct.unpack_from('<8I', boot, 8)
check((page, ss, rs) == (2048, 0, 12), f'unexpected bootimg geometry {(page, ss, rs)}')
ramdisk = boot[page+((ks+page-1)//page)*page:][:rs]
check(ramdisk == b'ramdisk.img\n', 'unexpected ramdisk marker')


def boot_id(k):
    return hashlib.sha1(k + struct.pack('<I', len(k)) + ramdisk + struct.pack('<II', rs, 0)).digest()


check(boot_id(boot[page:page+ks]) == boot[576:596], 'original NOR bootimg SHA-1 mismatch')
k = boot[page:page+12] + kernel[12:]
boot = boot[:page]
struct.pack_into('<I', boot, 8, len(k))
boot[576:596] = boot_id(k)
boot += k + bytes(-len(k)%page) + ramdisk
check(len(boot) <= 71*B, f'repacked NOR bootimg too large: {len(boot)}')
payload[:B] = new_dt
payload[B:72*B] = boot.ljust(71*B, b'\xff')
(tmp/'payload').write_bytes(payload)
script = Path('tf811/tools/nor31/sd-install').read_text()
for key, data in dict(SAFE=safe, INSTALL=installer, OLD_DTB=old_dt, NOR_DTB=new_dt,
                      BOOT=sd, PAYLOAD=payload, SYSTEM=payload[B:225*B],
                      STARTUP=(root/'etc/init.d/S01backlight').read_bytes(),
                      WRITER=(nor/'writer').read_bytes()).items():
    check('@'+key+'@' in script, f'missing placeholder @{key}@')
    script = script.replace('@'+key+'@', sha(data))
check(not re.search('@[A-Z_]+@', script), 'unresolved placeholder in sd-install')
path = root/'usr/libexec/tf811-install'
path.write_text(script)
path.chmod(0o755)
print('Backlight raw limit:', raw, 'SD, installer, NOR trees verified')
