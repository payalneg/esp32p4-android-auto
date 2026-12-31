from pathlib import Path
p=Path('D:/work/podofo/linux-port/sd-fastboot31')
ssh=['ssh', '-o', 'StrictHostKeyChecking=yes', '-o', 'UserKnownHostsFile=C:\\Users\\payal\\.ssh\\tf811_known_hosts', '-o', 'IdentitiesOnly=yes', '-o', 'ConnectTimeout=5', '-i', 'C:\\Users\\payal\\.ssh\\tf811_ed25519', 'root@192.168.1.26']
from pathlib import Path
import subprocess as sp,hashlib,sys
def sha(x):return hashlib.sha256(x).hexdigest()
def run(cmd,data=None):return sp.check_output(ssh+[cmd],input=data)
def write(path,s):path.write_bytes(s.encode())
q=p/'live'
q.mkdir(exist_ok=True)
t='S20tf811touch';z='S99vesc-display';a='S00tf811prepare';e='S40earlydash'
before={t:'1f3217c5bcd39c90076b542e01bb0337bd9927ee5ac31eb4d17b20403b21bb3b',z:'f8bd0d8a63cb639207aea67af7e6cd403e6931e57e080c055ca6fde506497937'}
guard="""[ "$(uname -r)" = 7.2.7-tf811 ] && grep -q ' 179:2 / / rw.* - ext4 ' /proc/self/mountinfo && grep -q 'root=/dev/mmcblk0p2 ' /proc/cmdline"""
run('set -e; '+guard+' || exit 1; command -v usleep; test -b /dev/mmcblk0p3')
for name,h in before.items():
 data=run('cat /etc/init.d/'+name)
 assert sha(data)==h
 (q/(name+'.orig')).write_bytes(data)
pre=(p/a).read_text().replace("grep -q '^/dev/mmcblk0p2 / ext4 ' /proc/mounts",guard)
pre=pre.replace('    stamp verify-start','    stamp verify-start').replace('(\n    stamp verify-start',"""[ -x /etc/init.d/S40earlydash ] || exit 0
: >/run/tf811-defer-touch
(
    stamp verify-start""")
write(q/a,pre)
write(q/t,(q/(t+'.orig')).read_text().replace('case "$1"',"""if [ "$1" = start ] && [ -f /run/tf811-defer-touch ]; then exit 0; fi
case "$1" """).replace('"$1"  in','"$1" in'))
write(q/e,"""#!/bin/sh
[ "$1" = start ] && [ -e /run/tf811-defer-touch ] || exit 0
/etc/init.d/S99vesc-display early </dev/null >/run/tf811-early.log 2>&1 &
echo "$!" >/run/tf811-early.pid
""")
app=(p/z).read_text().replace(' start)\n',''' start|early)
   if [ "$1" = start ] && [ -s /run/tf811-early.pid ]; then
     read -r p </run/tf811-early.pid
     : >/run/tf811-early.pid
     # Join only the actual early init process, never a recycled PID.
     while [ -r /proc/$p/cmdline ] && grep -q 'S99vesc-display' /proc/$p/cmdline; do
       usleep 50000
     done
     if pidof vesc-display >/dev/null && [ -L /sys/bus/i2c/devices/0-0055/driver ]; then exit 0; fi
   fi
''').replace('   [ -d /sys/module/tf811_sitronix16 ]','   rm -f /run/tf811-defer-touch\n   [ -d /sys/module/tf811_sitronix16 ]')
app=app.replace('while [ -r /proc/$p/cmdline ] && grep -q \'S99vesc-display\' /proc/$p/cmdline; do','n=0\n     while [ "$n" -lt 440 ] && kill -0 "$p" 2>/dev/null; do\n       n=$((n+1))')
app=app.replace('# Join only the actual early init process, never a recycled PID.', '# Join the early launcher with a bounded wait.')
write(q/z,app)
assert 'start|early)' in app and 'rm -f /run/tf811-defer-touch' in app
files=[z,t,e,a]
for name in files:
 data=(q/name).read_bytes()
 run('set -e; mkdir -p /tmp/fast31; cat >/tmp/fast31/'+name+'; sh -n /tmp/fast31/'+name,data)
 assert run('sha256sum /tmp/fast31/'+name).decode().split()[0]==sha(data)
 print(name,sha(data))
cmd="""set -e
cd /etc/init.d
test ! -e S40earlydash
test ! -e S00tf811prepare
test ! -e .fast31
mkdir .fast31
"""
for name,h in before.items():
 cmd+=f'test "$(sha256sum {name}|cut -d" " -f1)" = {h}\ncp -p {name} .fast31/{name}\n'
cmd+='sync\n'
for name in files:
 cmd+=f'cp /tmp/fast31/{name} .fast31/new\nchmod 755 .fast31/new\ntest "$(sha256sum .fast31/new|cut -d" " -f1)" = {sha((q/name).read_bytes())}\nmv .fast31/new {name}\n'
cmd+='sync\nsha256sum '+' '.join(files)+'\n'
write(q/'install.sh',cmd)
write(q/'rollback.sh',"""set -e
cd /etc/init.d
mv S00tf811prepare .fast31/
mv S40earlydash .fast31/
cp -p .fast31/S20tf811touch .fast31/old20
mv .fast31/old20 S20tf811touch
cp -p .fast31/S99vesc-display .fast31/old99
mv .fast31/old99 S99vesc-display
sync
""")
print(run('sh -n',cmd.encode()))

