#!/usr/bin/env python3
"""High-speed UART transfer for our own Linux; receive only into /tmp."""
import argparse
import base64
import hashlib
import importlib.util
import lzma
from pathlib import Path
import re
import secrets
import sys
import time
import serial

TOOLS=Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location('tf811_wifi',TOOLS/'connect-wifi.py')
wifi=importlib.util.module_from_spec(spec);spec.loader.exec_module(wifi)
RECV='/tmp/tf811-uart-recv'
PACK='/tmp/tf811-uart-bootstrap.lzma'

def md5(data):return hashlib.md5(data).hexdigest()

def checksum(uart,path):
    rc,out=uart.run(f'md5sum {path}',check=False)
    m=re.search(r'(?m)^([a-f0-9]{32})\s+'+re.escape(path)+r'$',out)
    return m.group(1) if m else None

def bootstrap(uart):
    elf=(TOOLS/'uart_recv.elf').read_bytes()
    if checksum(uart,RECV)==md5(elf):return
    packed=lzma.compress(elf,format=lzma.FORMAT_ALONE,filters=[{'id':lzma.FILTER_LZMA1,'dict_size':1024*1024}])
    print(f'UART bootstrap: {len(packed)} bytes')
    uart.run('umask 077; : > '+PACK)
    for pos in range(0,len(packed),60):
        b64=base64.b64encode(packed[pos:pos+60]).decode('ascii')
        uart.run("printf '%s' '"+b64+"' | base64 -d >> "+PACK, stage='Bootstrap UART receiver')
    if checksum(uart,PACK)!=md5(packed):raise RuntimeError('Bootstrap compressed MD5 mismatch')
    uart.run(f'unlzma -c {PACK} > {RECV}')
    if checksum(uart,RECV)!=md5(elf):raise RuntimeError('Receiver MD5 mismatch')
    uart.run(f'chmod 700 {RECV}')
    print('UART receiver verified')

def send(port,uart,data,remote,baud):
    expect=f'TF811_UART_READY {baud}'.encode()
    port.reset_input_buffer()
    port.write(f'{RECV} {remote} {len(data)} {baud}\n'.encode());port.flush()
    buf=bytearray();deadline=time.monotonic()+5
    while time.monotonic()<deadline:
        buf.extend(port.read(port.in_waiting or 1))
        if re.search(rb'\r?\n'+expect+rb'\r?\n',buf):break
    else:raise RuntimeError('Receiver did not acknowledge start')
    def ack():
        deadline=time.monotonic()+12
        while time.monotonic()<deadline:
            if port.read(1)==b'\x06':return
        raise RuntimeError(f'No ACK at {baud}')
    t=time.monotonic()
    try:
        port.baudrate=baud;time.sleep(.25);port.reset_input_buffer()
        port.write(b'\xa5');port.flush();ack()
        for pos in range(0,len(data),4096):
            port.write(data[pos:pos+4096]);port.flush();ack()
            if pos and pos%524288==0:print(f'  {pos}/{len(data)} bytes',flush=True)
        elapsed=time.monotonic()-t
    finally:
        port.baudrate=115200
        time.sleep(1.3)
    uart.initialize()
    if checksum(uart,remote)!=md5(data):raise RuntimeError('UART file MD5 mismatch')
    print(f'VERIFIED {md5(data)} {len(data)} bytes {elapsed:.2f}s {len(data)/elapsed/1024:.1f} KiB/s at {baud}')

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('file',nargs='?',type=Path)
    parser.add_argument('--port',default='COM1')
    parser.add_argument('--baud',type=int,choices=[115200,230400,460800,921600],default=115200)
    parser.add_argument('--remote',default=None)
    parser.add_argument('--test-speeds',action='store_true')
    a=parser.parse_args()
    if not a.test_speeds and a.file is None:parser.error('File required or --test-speeds')
    try:
        with serial.Serial(a.port,115200,timeout=.15,write_timeout=20) as p:
            u=wifi.Uart(p);u.initialize();bootstrap(u)
            if a.test_speeds:
                for baud in (230400,460800,921600):
                    try:send(p,u,secrets.token_bytes(4096),f'/tmp/tf811-uart-test-{baud}',baud)
                    except (RuntimeError,TimeoutError,serial.SerialException) as exc:print(f'{baud}: {exc}',flush=True)
            else:
                remote=a.remote or '/tmp/tf811-uart-'+secrets.token_hex(4)
                if not re.fullmatch(r'/tmp/tf811-uart-[a-zA-Z0-9._-]{1,24}',remote):parser.error('Invalid remote path')
                data=a.file.read_bytes()
                if not 0<len(data)<=16*1024*1024:parser.error('Invalid size')
                send(p,u,data,remote,a.baud)
        return 0
    except (OSError,RuntimeError,TimeoutError,ValueError) as exc:
        print(f'Error: {exc}',file=sys.stderr);return 1
if __name__=='__main__':sys.exit(main())
