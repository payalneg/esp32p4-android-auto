from pathlib import Path
import struct,zlib,hashlib
from unicorn import Uc,UC_ARCH_ARM,UC_MODE_ARM,UC_HOOK_MEM_READ
from unicorn.arm_const import *
d=Path(r'D:\work\podofo\carplay\sd49')
def rd(f): return (d/f).read_bytes()
sha=lambda b:hashlib.sha256(b).hexdigest()
M=1<<20
orig=rd('p1.bin')
assert sha(orig)=='8ee508a70693ffd806342c2bd10ba100f4a2e2aa1d27ec325c3e9cb77315919c'
old=orig[M:]
hdr=bytearray(old[:64])
def h(x):return struct.unpack_from('>I',hdr,x)[0]
def put(x,y):struct.pack_into('>I',hdr,x,y)
hc=h(4);put(4,0)
assert h(0)==0x27051956 and h(16)==h(20)==0x41000000 and zlib.crc32(hdr)==hc
kernel=old[64:64+h(12)]
assert len(kernel)<0x480000 and zlib.crc32(kernel)==h(24)
boot=(d.parent.parent/'stock-extracted'/'boot.bin').read_bytes()
z=boot[2048:2048+struct.unpack_from('<I',boot,8)[0]]
assert len(z)==1825320 and struct.unpack_from('<III',z,36)==(0x016f2818,0,len(z))
dt=rd('factory.dtb')
assert len(dt)<0x100000 and struct.unpack_from('>II',dt)==(0xd00dfeed,len(dt))
sw=rd('select.bin')
img=kernel.ljust(0x480000,b'\0')+sw
img=img.ljust(0x500000,b'\0')+z
img=img.ljust(0x700000,b'\0')+dt
put(12,len(img));put(20,0x41480000);put(24,zlib.crc32(img));put(4,zlib.crc32(hdr))
trial=(bytes(hdr)+img)
trial=trial.ljust((len(trial)+4095)//4096*4096,b'\0')
assert not any(old[0x480000:]) and trial[64:64+len(kernel)]==kernel
for seq in (b'',b'boot',b'TF49',b'!TF49!',b'TF49!'):
 u=Uc(UC_ARCH_ARM,UC_MODE_ARM)
 u.mem_map(0x41000000,0x1100000); u.mem_write(0x41000000,img)
 u.mem_map(0x2500000,4096);q=list(seq)
 def onread(u,access,a,size,val,user):
  data=int(bool(q)) if a==0x2500014 else q.pop(0)
  u.mem_write(a,struct.pack('<I',data))
  if not q and a==0x2500014 and u.reg_read(UC_ARM_REG_R4)>4:u.reg_write(UC_ARM_REG_R4,3)
 u.hook_add(UC_HOOK_MEM_READ,onread,begin=0x2500000,end=0x2500fff)
 u.reg_write(UC_ARM_REG_R1,0xffffffff);u.reg_write(UC_ARM_REG_R2,0x42000000)
 stock=seq.endswith(b'TF49!')
 end=0x41500000 if stock else 0x41000000
 u.emu_start(0x41480000,end,count=200)
 assert u.reg_read(UC_ARM_REG_PC)==end and u.reg_read(UC_ARM_REG_R2)==(0x41700000 if stock else 0x42000000)
 assert u.reg_read(UC_ARM_REG_R0)==0 and u.reg_read(UC_ARM_REG_R1)==0xffffffff
 print('PASS',seq,hex(end))
mbr=bytearray(rd('mbr-spl.bin')[:512])
assert sha(mbr)=='487b0157b9ed5893204bd4f3145cc837f69f75cd8b446fb922db66c4334649d8' and not any(mbr[494:510])
assert len(rd('root.sqfs'))<16*M
mbr[494:510]=struct.pack('<B3sB3sII',0,b'\xfe\xff\xff',0x83,b'\xfe\xff\xff',147456,32768)
base=rd('trial.uimg')
assert len(base)==len(trial) and base[64:0x700040]==trial[64:0x700040]
assert sha(rd('factory.dtb'))=='0376a2363298c960aabb5da6e728ae9bea8ec9ef5074d7628d5df116ea92d856'
assert sha(rd('factory.sqfs'))=='f364074712ecb7cd76c71cf671dfd81faf26d05d0ec14a4c6aace72b9ad749eb'
for f,b in [('factory.uimg',trial),('factory.bin',rd('factory.sqfs').ljust(16*M,b'\0'))]:
 (d/f).write_bytes(b);print(f,len(b),sha(b))
