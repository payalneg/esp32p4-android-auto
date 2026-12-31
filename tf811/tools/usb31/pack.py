from pathlib import Path
import zlib,struct,hashlib,sys
p=Path(sys.argv[1])
b=bytearray((p/'p1.before').read_bytes())
assert hashlib.sha256(b).hexdigest()=='6a5568e0b32b90984eabde6350dfab2a54305062e521c850b921281cbcee9272'
k=(p/'usb.zImage').read_bytes()
d=(p/'test.dtb').read_bytes()
sel=(p/'select.bin').read_bytes()
assert k[36:40]==bytes.fromhex('18286f01') and d[:4]==bytes.fromhex('d00dfeed')
assert len(sel)==120 and len(d)<65536 and len(k)<0x800000
assert not any(b[0x820000:])
for off,data in [(0x820040,sel),(0x830040,d),(0x840040,k)]:
    b[off:off+len(data)]=data
h=0x100000
end=0x840040+len(k)
struct.pack_into('>I',b,h+4,0)
struct.pack_into('>I',b,h+12,end-h-64)
struct.pack_into('>II',b,h+20,0x41720000,zlib.crc32(b[h+64:end]))
struct.pack_into('>I',b,h+4,zlib.crc32(b[h:h+64]))
(p/'p1.usb').write_bytes(b)
print('p1.usb',hashlib.sha256(b).hexdigest(),'end',hex(end))