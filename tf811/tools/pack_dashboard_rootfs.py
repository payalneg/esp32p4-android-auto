from pathlib import Path
import shutil,subprocess,hashlib
work=Path.home()/'tf811-work'; src=work/'demo-rootfs'; dst=work/'dashboard-rootfs'; root=Path('/mnt/d/work/podofo'); test=root/'dashboard-image'; test.mkdir(exist_ok=True)
if dst.exists(): raise SystemExit('dashboard-rootfs exists; not overwriting')
shutil.copytree(src,dst,symlinks=True)
shutil.copy2(root/'vesc-display-tf811',dst/'usr/bin/vesc-display'); (dst/'usr/bin/vesc-display').chmod(0o755)
(dst/'vescfs').mkdir(exist_ok=True)
script='''#!/bin/sh
case "$1" in
 start|restart|reload)
  echo "TF811: starting Super VESC Display" >/dev/console
  [ ! -w /sys/kernel/bright_ctrl/bright ] || echo 85 >/sys/kernel/bright_ctrl/bright
  for i in 1 2 3 4 5 6 7 8 9 10; do
   [ -c /dev/fb0 ] && break
   sleep 1
  done
  /usr/bin/tf811-fb-splash </usr/share/tf811/splash.fb >/dev/console 2>&1
  mount -t tmpfs -o size=4m tmpfs /vescfs 2>/dev/null || true
  /usr/bin/vesc-display >/dev/console 2>&1 &
  echo $! >/tmp/vesc-display.pid
  ;;
 stop)
  [ ! -r /tmp/vesc-display.pid ] || kill "$(cat /tmp/vesc-display.pid)" 2>/dev/null
  ;;
esac
exit 0
'''
(test/'S01app').write_text(script,newline='\n'); (dst/'etc/init.d/S01app').write_text(script,newline='\n'); (dst/'etc/init.d/S01app').chmod(0o755)
out=test/'rootfs-dashboard.squashfs'; subprocess.run(['mksquashfs',str(dst),str(out),'-noappend','-comp','xz','-b','262144','-all-root','-no-xattrs','-processors','2'],check=True)
b=out.read_bytes(); assert b[:4]==b'hsqs'; assert len(b)<=0xcc0000
padded=b+b'\xff'*((-len(b))%0x10000); (test/'rootfs-dashboard-aligned.bin').write_bytes(padded)
for name,srcfile in [('usr/bin/vesc-display',root/'vesc-display-tf811'),('etc/init.d/S01app',test/'S01app')]:
 data=subprocess.check_output(['unsquashfs','-cat',str(out),name]); assert data==srcfile.read_bytes(),name
print('VERIFIED DASHBOARD ROOTFS:',len(b),'aligned:',len(padded),'sha256:',hashlib.sha256(padded).hexdigest())
