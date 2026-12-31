from pathlib import Path
import argparse,hashlib,os,struct,zlib
import win32crypt
from cryptography.hazmat.primitives import serialization as ser,hashes
from cryptography.hazmat.primitives.asymmetric import ec
secret=Path(os.environ['LOCALAPPDATA'])/'SuperVESC'/'tf811-p256.dpapi'
def digest(data):return hashlib.sha256(data).digest()
def key(init=False):
    if init and not secret.exists():
        secret.parent.mkdir(parents=True,exist_ok=True)
        k=ec.generate_private_key(ec.SECP256R1())
        raw=k.private_bytes(ser.Encoding.DER,ser.PrivateFormat.PKCS8,ser.NoEncryption())
        with secret.open('xb') as f:f.write(win32crypt.CryptProtectData(raw,'TF811',None,None,None,1))
    return ser.load_der_private_key(win32crypt.CryptUnprotectData(secret.read_bytes(),None,None,None,1)[1],None)
def delta(base,target):
    # Literal and COPY tokens referencing the immutable base, never an OTA overlay.
    idx={base[i:i+16]:i for i in range(0,len(base)-15,8)}
    out=bytearray();i=start=0
    def lit(a,b):
        if b>a:out.extend(struct.pack('<I',b-a)+target[a:b])
    while i+16<=len(target):
        j=i if base[i:i+16]==target[i:i+16] else idx.get(target[i:i+16])
        if j is None:i+=1;continue
        n=16
        while i+n<len(target) and j+n<len(base) and target[i+n]==base[j+n]:n+=1
        lit(start,i);out.extend(struct.pack('<II',n|0x80000000,j));i+=n;start=i
    lit(start,len(target))
    return zlib.compress(out,9)
if __name__=='__main__':
    a=argparse.ArgumentParser()
    a.add_argument('--init',type=Path)
    a.add_argument('--base',type=Path);a.add_argument('--target',type=Path);a.add_argument('--out',type=Path)
    a.add_argument('--seq',type=int)
    args=a.parse_args()
    k=key(args.init is not None)
    if args.init:
        pub=k.public_key().public_bytes(ser.Encoding.DER,ser.PublicFormat.SubjectPublicKeyInfo)
        h='static const unsigned char ota_pub[]={'+','.join(map(str,pub))+'};\n'
        if args.init.exists() and args.init.read_text()!=h:raise RuntimeError('Signing identity mismatch')
        args.init.write_text(h);print('Public key fingerprint:',digest(pub).hex())
    else:
        base=args.base.read_bytes();target=args.target.read_bytes()
        for b in (base,target):
            if b[:6]!=b'\x7fELF\x01\x01' or b[18:20]!=b'\x28\x00' or b'TF811UP1' not in b:raise ValueError('TF811 ELF required')
        payload=delta(base,target)
        msg=struct.pack('<8sIII32s32s',b'TF811UP1',args.seq,len(target),len(payload),digest(base),digest(target))+payload
        data=msg+k.sign(msg,ec.ECDSA(hashes.SHA256()))
        if len(data)>524288:raise ValueError('Package exceeds 512 KiB, new base needed')
        args.out.write_bytes(data);print(args.out,len(data),digest(data).hex())
