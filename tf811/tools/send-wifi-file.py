#!/usr/bin/env python3
"""Bootstrap a tiny RAM receiver via UART, then send one file by Wi-Fi TCP."""
import argparse
import hashlib
import importlib.util
import ipaddress
import lzma
from pathlib import Path
import re
import secrets
import socket
import sys
import time

import serial

TOOLS = Path(__file__).resolve().parent
RECEIVER = "/tmp/tf811-net-recv"
BOOTSTRAP = "/tmp/tf811-net-bootstrap.lzma"
LOG = "/tmp/tf811-net-recv.log"
spec = importlib.util.spec_from_file_location("tf811_wifi", TOOLS / "connect-wifi.py")
wifi = importlib.util.module_from_spec(spec)
spec.loader.exec_module(wifi)

def md5(data):
    return hashlib.md5(data).hexdigest()

def remote_md5(uart, remote):
    _, output = uart.run("md5sum " + remote, check=False)
    m = re.search(r"(?m)^([a-f0-9]{32})\s+" + re.escape(remote) + r"$", output)
    return m.group(1) if m else None

def bootstrap(uart):
    data = (TOOLS / "wifi_recv.elf").read_bytes()
    if remote_md5(uart, RECEIVER) == md5(data):
        print("RAM receiver already available.")
        return
    compressed = lzma.compress(data, format=lzma.FORMAT_ALONE,
                               filters=[{"id": lzma.FILTER_LZMA1, "dict_size": 1024*1024}])
    print(f"Bootstrapping receiver by UART: {len(compressed)} bytes...", flush=True)
    uart.run("umask 077; : > " + BOOTSTRAP, stage="Create bootstrap file")
    for pos in range(0, len(compressed), 24):
        chunk = compressed[pos:pos+24]
        octal = "".join("\\0%03o" % b for b in chunk)
        uart.run("printf '%b' '" + octal + "' >> " + BOOTSTRAP,
                 stage="Upload bootstrap chunk")
        if pos and pos % 480 == 0:
            print(f"  {pos}/{len(compressed)}", flush=True)
    if remote_md5(uart, BOOTSTRAP) != md5(compressed):
        raise RuntimeError("UART bootstrap checksum mismatch")
    uart.run("unlzma -c " + BOOTSTRAP + " > " + RECEIVER,
             timeout=20, stage="Unpack receiver")
    if remote_md5(uart, RECEIVER) != md5(data):
        raise RuntimeError("Receiver executable checksum mismatch")
    uart.run("chmod 700 " + RECEIVER, stage="Set receiver mode")
    print("Receiver verified.", flush=True)

def transfer(uart, host, data, remote):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.connect((host, 9))
        peer = probe.getsockname()[0]
    port = 20000 + secrets.randbelow(30000)
    token = secrets.token_hex(16)
    cmd = f"{RECEIVER} {host} {port} {peer} {token} {len(data)} {remote} >{LOG} 2>&1 & echo $!"
    uart.run(cmd, stage="Start one-shot receiver")
    sock = None
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        try:
            sock = socket.create_connection((host, port), timeout=1)
            break
        except OSError:
            time.sleep(.25)
    if sock is None:
        _, log = uart.run("cat " + LOG, check=False)
        # Exclude echoed shell commands; only show receiver log if useful.
        raise RuntimeError("TCP receiver did not listen; check target log " + LOG)
    with sock:
        sock.settimeout(30)
        t = time.monotonic()
        sock.sendall(token.encode("ascii"))
        sock.sendall(data)
        sock.shutdown(socket.SHUT_WR)
        reply = bytearray()
        while len(reply) < 3:
            chunk = sock.recv(3-len(reply))
            if not chunk:
                break
            reply.extend(chunk)
        elapsed = time.monotonic() - t
        if reply != b"OK\n":
            raise RuntimeError("TCP receiver did not confirm delivery")
    expected = md5(data)
    if remote_md5(uart, remote) != expected:
        raise RuntimeError("Transferred file MD5 mismatch")
    print(f"VERIFIED {expected} bytes={len(data)} seconds={elapsed:.2f} speed={len(data)/elapsed/1024:.1f} KiB/s")
    print(f"Remote RAM file: {remote}")

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path)
    parser.add_argument("--host", default="192.168.1.26")
    parser.add_argument("--port", default="COM1", help="UART port")
    parser.add_argument("--remote", default=None, help="New /tmp/tf811-net-* target file")
    args = parser.parse_args()
    host = str(ipaddress.IPv4Address(args.host))
    data = args.file.read_bytes()
    if not 0 < len(data) <= 20*1024*1024:
        parser.error("File must be between 1 byte and 20 MiB (RAM only)")
    remote = args.remote or "/tmp/tf811-net-" + secrets.token_hex(4)
    if not re.fullmatch(r"/tmp/tf811-net-[a-zA-Z0-9._-]{1,24}", remote):
        parser.error("Unsafe remote path")
    try:
        with serial.Serial(args.port, 115200, timeout=.15, write_timeout=3) as port:
            uart = wifi.Uart(port)
            uart.initialize()
            bootstrap(uart)
            transfer(uart, host, data, remote)
    except (OSError, RuntimeError, TimeoutError, ValueError, serial.SerialException) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1
    return 0

if __name__ == "__main__":
    sys.exit(main())
