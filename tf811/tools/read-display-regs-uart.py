#!/usr/bin/env python3
"""Read TF811 display registers on the UART Linux console without writing hardware."""
import argparse
import re
from pathlib import Path
import serial
from importlib.machinery import SourceFileLoader
from importlib.util import spec_from_loader, module_from_spec
p=argparse.ArgumentParser(); p.add_argument('--port',default='COM1'); p.add_argument('--output',type=Path,required=True); p.add_argument('--stock',action='store_true'); a=p.parse_args()
loader=SourceFileLoader('tf811_wifi',str(Path(__file__).with_name('connect-wifi.py')))
spec=spec_from_loader(loader.name,loader); m=module_from_spec(spec); loader.exec_module(m)
regs='02001040 02001600 02001604 02001610 02001614 02001a0c 0546001c 05461000 05461040 05461044 05461048 0546104c 05461050 05461054 05461058 05461060 05461064 05461068 05461160 05461164 05461168 0546116c 05461170 05450000 05450010 05450014 05450018 0545001c 05450020 05450024 05450028 0545002c 05450030 0545007c 05450080 05450090 05450094 05450098 0545009c 054500a0 05450100 05450104 05450108 0545010c 05450110 05450114 05451000 05451004 05451010 05451014 05451018 0545101c 05451020 05451024'.split()
with serial.Serial(a.port,115200,timeout=.15) as port:
    u=m.Uart(port); u.initialize(); _,version=u.run('uname -r'); print(version)
    if a.stock and '4.9.191' not in version: raise SystemExit('Not stock Linux; no register capture')
    rc,cmd=u.run('ls /sys/class/sunxi_dump/dump',check=False); print(cmd)
    if rc: raise SystemExit('sunxi_dump unavailable')
    rows=[]
    for r in regs:
        _,rx=u.run('echo 0x'+r+' > /sys/class/sunxi_dump/dump; cat /sys/class/sunxi_dump/dump',timeout=6)
        vals=re.findall(r'^\s*(0x[0-9a-fA-F]+)\s*$',rx,re.M)
        if len(vals)!=1: raise RuntimeError(f'Unexpected register output {rx!r}')
        rows.append(f'0x{r} {vals[0].upper().replace("0X","0x")}')
        print(rows[-1],flush=True)
    a.output.write_text('\n'.join(rows)+'\n'); print('\n'.join(rows))

