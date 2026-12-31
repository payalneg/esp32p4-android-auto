d=root/'sd49'
old=(d/'root49.bin').read_bytes()
new=(d/'root-bt.sqfs').read_bytes()
assert sha(new)=='ca427f3d9565999a5c7c470ea70fba619cf373a780c3644debb4111b4099b668'
new=new.ljust(len(old),b'\0')
assert len(new)==len(old)==16777216 and sha(old)=='d509bc7edccbfee7e61ed5be43c64c10e2e1d0442583b53f8b4def556cdbbf69'
assert run('uname -r;cat /sys/block/mmcblk0/mmcblk0p4/start /sys/block/mmcblk0/mmcblk0p4/size').split()==[b'7.2.7-tf811',b'147456',b'32768']
def verify():
 assert not run("grep -E 'mmcblk0p4| 179:4 ' /proc/self/mountinfo || true")
verify()
assert run("sha256sum /dev/mmcblk0p4").startswith(sha(old).encode())
for i in [1,2,3,4,5,6,7,0]:
 b=new[i*2097152:(i+1)*2097152]
 if b==old[i*2097152:(i+1)*2097152]:continue
 run('cat >/tmp/bench49.part',b)
 assert run('sha256sum /tmp/bench49.part').startswith(sha(b).encode())
 verify()
 run("dd if=/tmp/bench49.part of=/dev/mmcblk0p4 bs=65536 seek=%d conv=notrunc 2>/dev/null && sync"%(i*32))
 print('block',i,flush=True)
assert run('sha256sum /dev/mmcblk0p4').startswith(sha(new).encode())
print('verified',sha(new))
(d/'root-bt.bin').write_bytes(new)
