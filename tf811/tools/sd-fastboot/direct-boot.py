from pathlib import Path
import subprocess as sp,hashlib
p=Path('D:/work/podofo/linux-port/sd-fastboot31')
ssh=['ssh', '-o', 'StrictHostKeyChecking=yes', '-o', 'UserKnownHostsFile=C:\\Users\\payal\\.ssh\\tf811_known_hosts', '-o', 'IdentitiesOnly=yes', '-o', 'ConnectTimeout=5', '-i', 'C:\\Users\\payal\\.ssh\\tf811_ed25519', 'root@192.168.1.26']
import zlib,struct,sys
def sha(data): return hashlib.sha256(data).hexdigest()
original=Path('D:/work/podofo/usb31/p1.before').read_bytes()
legacy=Path('D:/work/podofo/carplay/sd49/p1.bin').read_bytes()
assert sha(original)=='6a5568e0b32b90984eabde6350dfab2a54305062e521c850b921281cbcee9272'
i=1048576
fast=original[:i]+legacy[i:i+64]+original[i+64:]
assert legacy[i+64:i+64+0x453f00]==original[i+64:i+64+0x453f00]
for image,ep in [(original,0x41480000),(fast,0x41000000)]:
 h=image[i:i+64]
 magic,crc,ts,n,addr,entry,dcrc=struct.unpack('>7I',h[:28])
 assert (magic,addr,entry)==(0x27051956,0x41000000,ep)
 assert n<0x800000 and zlib.crc32(h[:4]+bytes(4)+h[8:])==crc
 assert zlib.crc32(image[i+64:i+64+n])==dcrc
 assert image[i+64+36:i+64+40]==bytes.fromhex('18286f01')
 print('validated',hex(entry),n,sha(image))
assert fast[i:i+512]==legacy[i:i+512]
assert fast[:65536]==(p/'safe.dtb64').read_bytes()
if sys.argv[1]=='restore': fast,original=original,fast
elif sys.argv[1]!='install':raise SystemExit()
cmd="""set -eu
[ "$(uname -r)" = 7.2.7-tf811 ]
grep -q ' 179:2 / / rw.* - ext4 ' /proc/self/mountinfo
[ "$(cat /sys/class/block/mmcblk0p1/start)" = 2048 ]
[ "$(cat /sys/class/block/mmcblk0p1/size)" = 38912 ]
! grep -q mmcblk0p1 /proc/mounts || exit 2
check(){ [ "$(sha256sum "$1"|cut -d' ' -f1)" = "$2" ]; }
dev=/dev/mmcblk0p1
check "$dev" OLDHASH
check /tmp/tf31-header NEWSECTOR
dd if="$dev" of=/tmp/tf31-prev bs=512 skip=2048 count=1
check /tmp/tf31-prev OLDSECTOR
write(){ dd if="$1" of="$dev" bs=512 seek=2048 count=1 conv=notrunc && sync; }
if write /tmp/tf31-header && check "$dev" NEWHASH; then echo VERIFIED; else write /tmp/tf31-prev; check "$dev" OLDHASH; echo RESTORED; exit 1; fi
""".replace('OLDHASH',sha(original)).replace('NEWHASH',sha(fast)).replace('NEWSECTOR',sha(fast[i:i+512])).replace('OLDSECTOR',sha(original[i:i+512]))
sp.run(ssh+['cat >/tmp/tf31-header'],input=fast[i:i+512],check=True)
sp.run(ssh+['sh -s'],input=cmd.encode(),check=True)