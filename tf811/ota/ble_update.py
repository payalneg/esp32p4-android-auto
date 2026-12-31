from pathlib import Path
import asyncio,sys,struct,hashlib
from bleak import BleakClient,BleakScanner
prefix='7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000'
async def run():
 name=sys.argv[1]
 dev=await BleakScanner.find_device_by_filter(lambda d,a:a.local_name==name or d.address.lower()==name.lower(),timeout=12)
 if dev is None:raise SystemExit('Not advertising: '+name)
 print('Found',dev,flush=True)
 async with BleakClient(dev,timeout=20) as c:
  info=bytes(await c.read_gatt_char(prefix+'6')).decode().splitlines()
  if info[-1]!='tf811': raise RuntimeError('Not a TF811 receiver')
  print(info[-2:],c.mtu_size,flush=True)
  if len(sys.argv)<3:return
  buf=Path(sys.argv[2]).read_bytes()
  if buf[:8]!=b'TF811UP1' or len(buf)>524288:raise ValueError('Not a TF811 package')
  if int(info[-2].split('-')[-1])>=struct.unpack_from('<I',buf,8)[0]:raise ValueError('Not a newer build')
  ctrl=prefix+'7';ch=c.services.get_characteristic(prefix+'8')
  queue=asyncio.Queue()
  def notify(_,data):
   if len(data)==5:queue.put_nowait(struct.unpack('<BI',data))
  async def wait(kind,minimum=0):
   while True:
    st,val=await asyncio.wait_for(queue.get(),25)
    print(hex(st),val,flush=True)
    if st==31:raise RuntimeError('Rejected: '+str(val))
    if st==kind and val>=minimum:return
  await c.start_notify(ctrl,notify)
  await c.write_gatt_char(ctrl,struct.pack('<BI',1,len(buf))+hashlib.sha256(buf).digest(),response=True)
  await wait(16)
  step=min(15,c.mtu_size-8)
  print("chunk",step,flush=True)
  for off in range(0,len(buf),step):
   await c.write_gatt_char(ctrl,struct.pack('<BI',4,off)+buf[off:off+step],response=True)
   if off%(step*256)==0:print("sent",off,flush=True)
  await wait(17,len(buf))
  await c.write_gatt_char(ctrl,b'\x02',response=True)
  await wait(18,len(buf))
  print('Accepted; verify build after restart.')
if __name__=='__main__':asyncio.run(run())
