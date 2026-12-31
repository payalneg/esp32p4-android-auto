d=root/'sd49';M=1<<20
def check(f,h):
 b=(d/f).read_bytes()
 if sha(b)!=h:raise RuntimeError('unexpected '+f)
 return b
om=check('mbr-spl.bin','17a2ab6d3526a9b8783723c535713e67542955e06921118fafdc04e3c6960231')
op=check('p1.bin','8ee508a70693ffd806342c2bd10ba100f4a2e2aa1d27ec325c3e9cb77315919c')
tm=check('trial.mbr','8ca02a74d2e965d9709fb8d203c302b7a28dc4d050e0ce5cd0c34d127eaa3235')
ti=check('trial.uimg','a3d60eff5c5c73efad60fbf159e8f5e2cef39885c9cccf173f3f57e252678f62')
tr=check('root49.bin','d509bc7edccbfee7e61ed5be43c64c10e2e1d0442583b53f8b4def556cdbbf69')
assert tm[:494]==om[:494] and tm[510:]==om[510:512] and ti[64:0x480000]==op[M+64:M+0x480000]
assert run('uname -r;cat /sys/block/mmcblk0/size /sys/block/mmcblk0/mmcblk0p*/start').split()==[b'7.2.7-tf811',b'15218688',b'2048',b'40960',b'131072']
assert b'mmcblk0p1' not in run('cat /proc/mounts')
def read(off,n):
 assert not (off%512 or n%512)
 return run('dd if=/dev/mmcblk0 bs=512 skip=%d count=%d 2>/dev/null'%(off//512,n//512))
def wr(off,buf):
 assert (off,len(buf)) in [(0,512),(2*M,512),(2*M+0x480000,len(ti)-0x480000),(72*M,16*M)]
 for i in range(0,len(buf),2*M):
  b=buf[i:i+2*M]
  run('cat >/tmp/sd49.part',b)
  assert run('sha256sum /tmp/sd49.part').startswith(sha(b).encode())
  run("dd if=/tmp/sd49.part of=/dev/mmcblk0 bs=512 seek=%d conv=notrunc 2>/dev/null && sync"%((off+i)//512))
  assert read(off+i,len(b))==b
 print("verified",off,len(buf),flush=True)
