import serial,time,re,sys
from pathlib import Path
out=Path(r'D:\work\podofo\carplay\sd49')
def capture(s,seconds):
 t=time.monotonic();buf=b'';sent=False
 log=out/('boot-'+time.strftime('%Y%m%d-%H%M%S')+'.log')
 with log.open('x',encoding='utf8') as f:
  while time.monotonic()-t<seconds:
   q=s.read(s.in_waiting or 1)
   if not q:continue
   buf+=q
   if not sent and b'Trying to boot from MMC1' in buf and (b'U-Boot SPL 2024.10' in buf or locals().get('head',False)):
    s.write(b'TF49!');s.flush();sent=True
    print('TF49 selected',flush=True)
   while b'\n' in buf:
    line,buf=buf.split(b'\n',1)
    if b'U-Boot SPL 2024.10' in line:head=True
    if not sent and b'Trying to boot from MMC1' in line and locals().get('head',False):
     s.write(b'TF49!');s.flush();sent=True
     print('TF49 selected',flush=True)
    msg=line.decode('utf8','replace').strip()
    if not re.search(r'TF49:|check49:|Error relocating|Error loading shared library|U-Boot SPL|DRAM:|Trying to boot|Linux version|Kernel panic|VFS:|mmcblk|root device|Failed to execute|ttyS0|Restarting system|reboot:|watchdog|Starting kernel|Booting Linux|^4\.9\.191|Unable to|SQUASHFS error|Call trace|Oops:',msg,re.I):continue
    if re.search('password|macaddr|serialno|key=|ssid|token',msg,re.I):continue
    msg=msg[:225];print(msg,flush=True);f.write(msg+'\n');f.flush()
    if 'TF49: preflight failed' in msg or 'TF49: observation complete' in msg or 'Kernel panic' in msg or 'Linux version 7.2.7' in msg:return
 print('capture ended; token sent',sent,flush=True)
if __name__=='__main__':
 with serial.Serial('COM1',115200,timeout=.05) as s:capture(s,1800)
