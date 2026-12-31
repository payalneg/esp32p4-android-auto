from pathlib import Path
import hashlib,sys
def sha(data):
    return hashlib.sha256(data).hexdigest()

def generate(base,dt,out):
    orig=base.read_bytes()
    if sha(orig)!='f8bd0d8a63cb639207aea67af7e6cd403e6931e57e080c055ca6fde506497937':
        raise ValueError('Review updated SD init script before patching')
    script=orig.decode()
    b=dt.read_bytes().ljust(65536,b'\0')
    if sha(b)!='019efec16dd2fc60b9476ec5ad991edcb5b31f2b34c31ea68a396ad014508f54':
        raise ValueError('Not protected SD DTB')
    # Preserve serial console, warnings/errors and dmesg, silence informational UART.
    fast=b.replace(b'loglevel=7',b'loglevel=4')
    assert sum(x!=y for x,y in zip(b,fast))==1
    out.mkdir(exist_ok=True)
    (out/'fast.dtb64').write_bytes(fast)
    (out/'safe.dtb64').write_bytes(b)
    trace="""stamp() { read -r up rest </proc/uptime; echo "$up $1" >>/run/tf811-boot.log; }
"""
    prepare=script[script.index('    [ -b'):script.index('    [ -x /run')]
    pre="""#!/bin/sh
[ "$1" = start ] || exit 0
grep -q '^/dev/mmcblk0p2 / ext4 ' /proc/mounts || exit 0
[ -x /etc/init.d/S99vesc-display ] || exit 0
"""+trace+"prepare() {\n"+prepare+"""}
(
    stamp verify-start
    if prepare; then stamp verified-mounted; else stamp verify-failed; fi
) </dev/null >/run/tf811-prepare.log 2>&1 &
echo "$!" >/run/tf811-prepare.pid
"""
    # Overlap SHA with module probing; never mount before verification.
    wait="""    if read -r worker 2>/dev/null </run/tf811-prepare.pid; then
        count=0
        while kill -0 "$worker" 2>/dev/null; do
            grep -q '^/dev/mmcblk0p3 /run/aa-sd squashfs ro,' /proc/mounts && break
            [ "$count" -lt 100 ] || break
            usleep 20000
            count=$((count+1))
        done
    fi
"""
    script=script.replace('start_sd() {\n',trace+'start_sd() {\n'+wait)
    script=script.replace('    nohup /run','    stamp launch\n    nohup /run')
    script=script.replace('    for tick in 1 2 3; do\n        sleep 1','    tick=0\n    while [ "$tick" -lt 60 ]; do\n        usleep 50000\n        tick=$((tick+1))')
    script=script.replace('   for i in 1 2 3 4 5 6 7 8 9 10; do','   i=0\n   while [ "$i" -lt 100 ]; do\n     i=$((i+1))').replace('     sleep 1\n   done\n   [ -d /sys/module','     usleep 100000\n   done\n   grep -q "UI initialized" /tmp/vesc-display.log && stamp ui-ready\n   [ -d /sys/module')
    script=script.replace('   for i in 1 2 3 4 5; do','   i=0\n   while [ "$i" -lt 50 ]; do\n     i=$((i+1))').replace('     sleep 1\n   done\n   ;;','     usleep 100000\n   done\n   [ -L /sys/bus/i2c/devices/0-0055/driver ] && stamp touch-bound\n   ;;')
    assert 'sleep 1\n' not in script
    for name,data in [('S00tf811prepare',pre),('S99vesc-display',script)]:
        (out/name).write_bytes(data.encode())
    for f in ('S00tf811prepare','S99vesc-display','fast.dtb64','safe.dtb64'):
        print(f,sha((out/f).read_bytes()))
if __name__=='__main__':
    generate(*map(Path,sys.argv[1:]))
