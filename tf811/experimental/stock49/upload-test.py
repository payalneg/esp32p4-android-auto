from pathlib import Path
import serial,hashlib,time
d=Path(r'D:\work\podofo\carplay\sd49')
with serial.Serial('COM1',115200,timeout=.018) as s:
 def cmd(x,t=3):
  s.write(x.encode()+b'\n');b=b'';end=time.time()+t
  while time.time()<end:
   b+=s.read(s.in_waiting or 1)
   if b.endswith(b'/ # '):return b
  raise RuntimeError(b[-100:])

 cmd('');assert b'4.9.191' in cmd('uname -r')
 assert hashlib.md5(bytes([0,1,128,255])).hexdigest()=='26b21051e7e81a2cc98c05b3862114af'
 for f in ['ap49','bridgewifi','checkwifi']:
  a=(d/f).read_bytes();path='/tmp/'+f
  if hashlib.md5(a).hexdigest().encode() in cmd('md5sum '+path):continue
  assert b'NEWOK' in cmd('umask 077; test ! -e '+path+' && echo NEW''OK').split(b'\n',1)[1]
  for k in range(0,len(a),48):
   out=cmd("printf '"+''.join('\\%03o'%v for v in a[k:k+48])+"' >>"+path)
  res=cmd('md5sum '+path)
  print(f,res[-75:],flush=True)
  assert hashlib.md5(a).hexdigest().encode() in res
  cmd('chmod 700 '+path)
 print(cmd('/tmp/bridgewifi')[-140:])
