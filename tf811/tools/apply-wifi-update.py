#!/usr/bin/env python3
"""Verify and install only TF811 Wi-Fi rootfs additions and replacement DTB."""
import argparse, hashlib, importlib.util, re, sys, tarfile
from pathlib import Path
import serial
spec=importlib.util.spec_from_file_location('tf811_wifi',Path(__file__).with_name('connect-wifi.py'))
wifi=importlib.util.module_from_spec(spec);spec.loader.exec_module(wifi)

def md5(b):return hashlib.md5(b).hexdigest()
def sha(b):return hashlib.sha256(b).hexdigest()

def verify_tar(path):
    expected={}
    critical={'lib/modules/7.2.7-tf811/updates/8733bs.ko','usr/sbin/dropbear','usr/sbin/wpa_supplicant','etc/default/dropbear','etc/init.d/S30wifi'}
    with tarfile.open(path,'r:gz') as f:
        for m in f:
            n=m.name.removeprefix('./')
            if n.startswith('/') or '..' in n.split('/') or n.split('/')[0] not in ('etc','lib','usr'):
                raise RuntimeError(f'Unexpected package path: {n}')
            if n in critical:
                if not m.isfile():raise RuntimeError('Invalid critical file')
                expected[n]=sha(f.extractfile(m).read())
            if not (m.isfile() or m.issym() or m.isdir() or m.islnk()):
                raise RuntimeError('Unexpected archive entry')
    if set(expected)!=critical:raise RuntimeError('Missing critical package contents')
    return expected

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--port',default='COM1')
    p.add_argument('--artifacts',type=Path,default=Path(r'D:\work\podofo\linux-port'))
    p.add_argument('--apply',action='store_true',help='Actually update TF811 SD (not NOR)')
    a=p.parse_args()
    base=a.artifacts/'images'; new=a.artifacts/'images-wifi-ssh'
    old_dtb=(base/'sun8i-v837s-tf811.dtb').read_bytes()
    new_dtb=(new/'sun8i-v837s-tf811.dtb').read_bytes()
    uimage=(base/'uImage').read_bytes()
    delta=new/'rootfs-delta.tar.gz'
    pkg=delta.read_bytes()
    files=verify_tar(delta)
    if sha((base/'zImage').read_bytes())!=sha((new/'zImage').read_bytes()):
        raise RuntimeError('Kernel changed: delta-only update not safe')
    print(f'New DTB {len(new_dtb)} bytes MD5 {md5(new_dtb)}; package {len(pkg)} bytes MD5 {md5(pkg)}')
    if not a.apply:
        print('Validation only. No SD writes.');return
    with serial.Serial(a.port,115200,timeout=.15,write_timeout=3) as port:
        u=wifi.Uart(port);u.initialize()
        def cmd(c,timeout=25):
            rc,out=u.run(c,timeout=timeout,stage='Wi-Fi delta update')
            print(out,flush=True);return out
        def match(c,pattern,timeout=25):
            out=cmd(c,timeout)
            if not re.search(pattern,out,re.M):raise RuntimeError(f'Verification failed: {c}')
            return out
        match('uname -r',r'^7\.2\.7-tf811$')
        match('cat /proc/cmdline',r'root=/dev/mmcblk0p2')
        match('cat /sys/block/mmcblk0/size',r'^15218688$')
        match('cat /sys/block/mmcblk0/mmcblk0p1/start',r'^2048$')
        match('cat /sys/block/mmcblk0/mmcblk0p1/size',r'^38912$')
        mount=cmd('mount')
        if re.search(r'^/dev/mmcblk0p1 on ',mount,re.M):raise RuntimeError('Raw boot partition is mounted')
        match('md5sum /tmp/tf811-uart-wifi.dtb',r'^'+md5(new_dtb)+r'\s+/tmp/tf811-uart-wifi.dtb$')
        match('md5sum /tmp/tf811-uart-wifi.tar.gz',r'^'+md5(pkg)+r'\s+/tmp/tf811-uart-wifi.tar.gz$')
        match(f'head -c {len(old_dtb)} /dev/mmcblk0p1 | md5sum',r'^'+md5(old_dtb)+r'\s+-')
        # Preserve old boot uImage. Verify before and after the DTB write.
        kernel_check=f'dd if=/dev/mmcblk0p1 bs=1048576 skip=1 count=4 2>/dev/null | head -c {len(uimage)} | md5sum'
        match(kernel_check,r'^'+md5(uimage)+r'\s+-')
        print('All checks passed; install new files on existing ext4 root, with no live rootfs image overwrite.')
        cmd('gzip -dc /tmp/tf811-uart-wifi.tar.gz | tar -xf - -C /',timeout=90)
        for file,digest in files.items():
            match('sha256sum /'+file,r'^'+digest+r'\s+/'+re.escape(file)+r'$')
        cmd('/usr/sbin/wpa_supplicant -v; /usr/sbin/dropbear -V',timeout=20)
        cmd('sync')
        print('Rootfs packages verified. Updating only DTB prefix of unmounted raw SD boot partition.')
        cmd('dd if=/tmp/tf811-uart-wifi.dtb of=/dev/mmcblk0p1 bs=4096 conv=notrunc; sync',timeout=30)
        match(f'head -c {len(new_dtb)} /dev/mmcblk0p1 | md5sum',r'^'+md5(new_dtb)+r'\s+-')
        match(kernel_check,r'^'+md5(uimage)+r'\s+-')
        print('WIFI_UPDATE_VERIFIED. Reboot manually/through UART when ready. NOR unchanged.')
if __name__=='__main__':main()
