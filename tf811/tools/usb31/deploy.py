from pathlib import Path
import subprocess as sp,hashlib,sys
p=Path('D:/work/podofo/usb31')
ssh=["ssh","-o","StrictHostKeyChecking=yes","-o","UserKnownHostsFile="+str(Path.home()/".ssh/tf811_known_hosts"),"-o","IdentitiesOnly=yes","-o","ConnectTimeout=5","-i",str(Path.home()/".ssh/tf811_ed25519"),"root@192.168.1.26"]
def sha(b):return hashlib.sha256(b).hexdigest()
def run(cmd,data=None):return sp.check_output(ssh+[cmd],input=data).strip().decode()
orig=(p/'p1.before').read_bytes()
test=(p/'p1.usb').read_bytes()
assert sha(orig)=='6a5568e0b32b90984eabde6350dfab2a54305062e521c850b921281cbcee9272'
assert sha(test)=='095d7a413da8fbf65d9b805826034b20a522ce34e2a523dc78abb96338d62dfc'
assert sys.argv[1] in ('install','restore')
a,b=(orig,test) if sys.argv[1]=='install' else (test,orig)
dev='/dev/mmcblk0p1'
assert run('uname -r; cat /sys/class/block/mmcblk0p1/start /sys/class/block/mmcblk0p1/size')=='7.2.7-tf811\n2048\n38912'
assert run('grep mmcblk0p1 /proc/mounts || true')==''
assert run('sha256sum '+dev).split()[0]==sha(a)
parts=[(0x820000,0xd00000),(0x100000,0x100200)]
if sys.argv[1]=='restore':parts.reverse()
for x,y in parts:
    assert run('dd if='+dev+' bs=512 skip=%d count=%d 2>/dev/null | sha256sum'%(x//512,(y-x)//512)).split()[0]==sha(a[x:y])
    s=b[x:y]
    assert run('umask 077; cat >/tmp/tfusb31 && sha256sum /tmp/tfusb31',s).split()[0]==sha(s)
    print(run('dd if=/tmp/tfusb31 of='+dev+' bs=512 seek=%d conv=notrunc && sync && dd if='% (x//512)+dev+' bs=512 skip=%d count=%d 2>/dev/null | sha256sum'%(x//512,len(s)//512)),flush=True)
    assert run('dd if='+dev+' bs=512 skip=%d count=%d 2>/dev/null | sha256sum'%(x//512,len(s)//512)).split()[0]==sha(s)
assert run('sha256sum '+dev).split()[0]==sha(b)
print('Verified',sha(b))