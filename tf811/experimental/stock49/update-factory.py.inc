d=root/'sd49'
old=(d/'root-bt.bin').read_bytes()
new=(d/'factory.bin').read_bytes()
before=(d/'trial.uimg').read_bytes()
after=(d/'factory.uimg').read_bytes()
assert sha(old)=='462968fb105543f9d27cdd5a31a35df53490020e6e1a25435b986c66042acda5'
assert sha(new)=='5123d52cc797215a6fd08944d5513b33fcea02ca83fecb6908a23c25f323014d'
assert sha(before)=='a3d60eff5c5c73efad60fbf159e8f5e2cef39885c9cccf173f3f57e252678f62'
assert sha(after)=='a6e7f839e02b701315ccd1d8e843b5c9998a7757e6577beae01cbb1c35c30606'
assert before[64:0x700040]==after[64:0x700040] and len(before)==len(after)
assert run('uname -r;cat /sys/block/mmcblk0/mmcblk0p1/start /sys/block/mmcblk0/mmcblk0p1/size').split()==[b'7.2.7-tf811',b'2048',b'38912']
def image():
 return run('dd if=/dev/mmcblk0p1 bs=4096 skip=256 count=1820 2>/dev/null')
assert image()==before
assert run('uname -r;cat /sys/block/mmcblk0/mmcblk0p4/start /sys/block/mmcblk0/mmcblk0p4/size').split()==[b'7.2.7-tf811',b'147456',b'32768']
def verify():
 assert not run("grep -E 'mmcblk0p[14]| 179:[14] ' /proc/self/mountinfo || true")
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

for off,sz in [(0x700000,len(after)-0x700000),(0,512)]:
 verify()
 b=after[off:off+sz]
 run('cat >/tmp/dt49.part',b)
 assert run('sha256sum /tmp/dt49.part').startswith(sha(b).encode())
 run('dd if=/tmp/dt49.part of=/dev/mmcblk0p1 bs=512 seek=%d conv=notrunc 2>/dev/null && sync'%((1048576+off)//512))
 assert run('dd if=/dev/mmcblk0p1 bs=512 skip=%d count=%d 2>/dev/null'%((1048576+off)//512,sz//512))==b
assert image()==after
print('uImage verified')