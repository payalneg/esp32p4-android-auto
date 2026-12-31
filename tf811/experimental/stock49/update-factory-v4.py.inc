d=root/'sd49'
old=(d/'factory.bin').read_bytes()
new=(d/'factory-v4.sqfs').read_bytes()
assert sha(new)=='f6fc6ccf8cde9fc64d8fcf267e74c6269462b09fa5ef7e74f9d3215e165c15ed'
new=new.ljust(len(old),b'\0')
assert len(new)==len(old)==16777216 and sha(old)=='5123d52cc797215a6fd08944d5513b33fcea02ca83fecb6908a23c25f323014d'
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
(d/'factory-v4.bin').write_bytes(new)

