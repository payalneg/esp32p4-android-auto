from serial.tools.list_ports import comports
import serial, time,os
ports=[p for p in comports() if (p.vid,p.pid)==(0x0525,0xa4a7) and p.serial_number=='TF811USB31']
if len(ports)!=1:
 print('No unique TF811USB31 CDC ACM',[(p.device,p.serial_number) for p in comports() if p.vid==0x525])
 raise SystemExit(2)
with serial.Serial(ports[0].device,115200,timeout=3,write_timeout=3) as s:
 print(s.port,flush=True)
 time.sleep(.25);s.reset_input_buffer()
 total=0; start=time.monotonic()
 for length in [1,63,64,65,511,512,513,1023,1024,1025]+[4096]*1024:
  b=os.urandom(length)
  assert s.write(b)==length
  got=s.read(length)
  if b!=got:raise SystemExit('Mismatch after %d bytes: sent %d got %d'%(total,length,len(got)))
  total+=length
 print('PASS %d bytes both ways, %.3f s'%(total,time.monotonic()-start))
