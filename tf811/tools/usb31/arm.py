import serial, time, re,sys
from pathlib import Path
with serial.Serial('COM1',115200,timeout=.025) as s, (Path('D:/work/podofo/usb31')/'usb-uart.log').open('ab') as log:
 print('armed',flush=True)
 start=time.monotonic();done=False;buf=b'';end=0
 while time.monotonic()-start<600:
  v=s.read(256)
  if v:
   buf+=v
   if b'U-Boot SPL' in buf and not done:
    done=True;end=time.monotonic()+1.8
   if b'Booting Linux' in buf or b'Linux version' in buf: end=0
   while b'\n' in buf:
    l,buf=buf.split(b'\n',1)
    if re.search(rb'SPL|USB31|musb|ttyGS|g_serial|usb |USB |panic|Failed to execute|Trying to boot|Linux version|login:|Starting syslog|restarting|Restarting|[Ee]rror',l):
     print(l[:155],flush=True);log.write(l+b'\n');log.flush()
    if b'USB31 ttyGS0 ready' in l or b'Starting syslog' in l or b'Kernel panic' in l:sys.exit()
  if time.monotonic()<end:s.write(b'TFUS!'*2)
