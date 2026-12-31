#!/usr/bin/env python3
"""Compare an extracted previous rootfs against a new Buildroot tar; pack additions/changes only."""
import argparse, hashlib, io, os, posixpath, tarfile
from pathlib import Path
p=argparse.ArgumentParser()
p.add_argument('old',type=Path);p.add_argument('new',type=Path);p.add_argument('output',type=Path)
a=p.parse_args()
def sha(data): return hashlib.sha256(data).digest()
def normalized(n):
    n=posixpath.normpath(n)
    if n.startswith('/') or n=='..' or n.startswith('../'):raise ValueError(n)
    return n
with tarfile.open(a.new,'r:*') as src,tarfile.open(a.output,'w:gz',compresslevel=9,format=tarfile.PAX_FORMAT) as dst:
    for m in src:
        n=normalized(m.name)
        if n=='.' or n.split('/')[0] in ('dev','proc','sys','tmp','run','lost+found','root'):continue
        old=a.old/n
        if m.isdir():
            if not old.is_dir():dst.addfile(m);print('dir',n)
        elif m.issym():
            if not old.is_symlink() or os.readlink(old)!=m.linkname:dst.addfile(m);print('link',n,m.linkname)
        elif m.isfile():
            data=src.extractfile(m).read()
            same=old.is_file() and not old.is_symlink() and old.stat().st_size==m.size and sha(old.read_bytes())==sha(data)
            if not same:dst.addfile(m,io.BytesIO(data));print('file',m.size,n)
        elif m.islnk():
            prior=a.old/normalized(m.linkname)
            if not old.exists() or not prior.exists() or old.stat().st_ino!=prior.stat().st_ino:
                dst.addfile(m);print('hardlink',n,m.linkname)
        else:
            print('skip special',n)
