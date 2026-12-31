from pathlib import Path
import struct,zlib
root=Path(__file__).parent
p=root/'stock-extracted'/'env.bin'; b=p.read_bytes(); assert len(b)==0x20000
assert struct.unpack_from('<I',b)[0]==zlib.crc32(b[4:])
a=b[4:]; n=a.index(b'\0\0'); assert set(a[n+2:])=={0}
entries=a[:n].split(b'\0'); changes={b'console=':b'console=ttyS0,115200',b'loglevel=0':b'loglevel=7',b'bootdelay=0':b'bootdelay=3'}
assert all(entries.count(k)==1 for k in changes)
new=b'\0'.join(changes.get(e,e) for e in entries)+b'\0\0'; new=new.ljust(len(a),b'\0'); assert len(new)==len(a)
crc=zlib.crc32(new); out=struct.pack('<I',crc)+new
assert len(out)==len(b) and zlib.crc32(out[4:])==struct.unpack_from('<I',out)[0]
(root/'env-uart.bin').write_bytes(out)
print('old CRC',hex(struct.unpack_from('<I',b)[0]),'new CRC',hex(crc))
for before,after in changes.items(): print(before.decode(),'->',after.decode())
