from pathlib import Path
import tempfile,subprocess,time,sys
# Simulated SD nodes; no real mounts, physical media or network.
src=Path(sys.argv[1])
for case in ('early','late','bad','disabled'):
    with tempfile.TemporaryDirectory() as td:
        t=Path(td)
        for folder in ('run/aa-sd','tmp','sys/class/block/mmcblk0p3','sys/module/tf811_sitronix16','sys/bus/i2c/devices/0-0055','dev','proc','etc/init.d','usr/bin'):
            (t/folder).mkdir(parents=True,exist_ok=True)
        for path,data in [('proc/mounts','/dev/mmcblk0p2 / ext4 rw 0 0\n'),('sys/class/block/mmcblk0p3/start','131072'),('sys/class/block/mmcblk0p3/size','16384'),('dev/mmcblk0p3',''),('dev/fb0','')]:
            (t/path).write_text(data)
        (t/'sys/bus/i2c/devices/0-0055/driver').symlink_to(t/'tmp')
        if case=='disabled': (t/'etc/disable-aa-sd').touch()
        for f,kind in [('run/aa-sd/start','sd'),('usr/bin/vesc-display','fallback')]:
            p=t/f
            p.write_text('#!/bin/sh\necho '+kind+' >>'+td+'/runs\necho "UI initialized"\nsleep 0.3\n')
            p.chmod(0o755)
        for name in ['S00tf811prepare','S99vesc-display']:
            s=(src/name).read_text()
            for a in ('/run/','/etc/','/tmp/','/sys/','/usr/','/dev/fb0','/proc/mounts'):
                s=s.replace(a,'@ROOT@'+a)
            s=s.replace('@ROOT@',td).replace('-b /dev/mmcblk0p3','-f '+td+'/dev/mmcblk0p3').replace('-e '+td+'/dev/fb0','-e '+td+'/dev/fb0')
            s=s.replace('#!/bin/sh\n','#!/bin/sh\n'+"""
pidof() { return 1; }
usleep() { sleep 0.01; }
sha256sum() { echo hash >>ROOT/hashes; echo HASH; }
mount() { echo "/dev/mmcblk0p3 ROOT/run/aa-sd squashfs ro,relatime 0 0" >>ROOT/proc/mounts; }
""".replace('ROOT',td).replace('HASH','bad' if case=='bad' else '3b2c20b2cef7a2bf38826c1a8297b0a15dee29640abe82afd12f89ea2c8bbe91'))
            p=t/'etc/init.d'/name
            p.write_text(s)
            p.chmod(0o755)
        if case!='late':
            subprocess.run([t/'etc/init.d/S00tf811prepare','start'],check=True)
            time.sleep(.08)
        subprocess.run([t/'etc/init.d/S99vesc-display','start'],check=True,timeout=5)
        assert (t/'runs').read_text().strip()==('sd' if case in ('early','late') else 'fallback')
        if case=='early': assert (t/'hashes').read_text().splitlines()==['hash']
        print('PASS',case)
