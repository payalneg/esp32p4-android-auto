#!/usr/bin/env python3
"""Exercise the actual provider CLI in a temp dir with a fake SDK;
no vendor runtime, phone, network or board involved."""
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time

MOCK = r"""
#include <stdio.h>
static void (*state)(int,int,void*);
static void (*mode)(int,int,int,int,int,int,void*);
static void (*video)(char*,int,void*,void*);
static char frame[]={0,0,0,1,0x65,0x22};
void libzlink_session_state_cb_init(void (*f)(int,int,void*)){state=f;}
void libzlink_cp_mode_change_cb_init(void (*f)(int,int,int,int,int,int,void*)){mode=f;}
void libzlink_video_data_cb_init(void (*f)(char*,int,void*,void*)){video=f;}
void libzlink_touch_event(int x,int y,int down){fprintf(stderr,"MOCK TOUCH %d %d %d\\n",x,y,down);}
void libzlink_deinit(void *handle){(void)handle;}
void *libzlink_init(void *user){
    state(3,5,user);
    mode(0,0,0,0,0,0,user);
    video(frame,6,0,user);
    state(4,5,user);
    video(frame,6,0,user);
    state(6,5,user);
    state(3,7,user);
    mode(0,0,0,0,0,0,user);
    state(4,7,user);
    video(frame,6,0,user);
    state(4,5,user);
    video(frame,6,0,user);
    mode(0,0,0,0,0,0,user);
    video(frame,6,0,user);
    return user;
}
"""
MAGIC = 0x31305043
def read_exact(sock, n):
    b = bytearray()
    while len(b) < n:
        chunk = sock.recv(n - len(b))
        if not chunk:
            raise EOFError("provider closed prematurely")
        b += chunk
    return bytes(b)

def read_frame(sock):
    magic, kind, n = struct.unpack("<III", read_exact(sock, 12))
    assert magic == MAGIC and n <= 2 * 1024 * 1024
    return kind, read_exact(sock, n)

def state(s, phone):
    return 1, struct.pack("<II", s, phone)

def main():
    source = Path(__file__).resolve().parent
    include = source.parents[2] / "components/pal/linux/carplay"
    cc = os.environ.get("HOST_CC", "gcc")
    with tempfile.TemporaryDirectory(prefix="tf811-zlink-") as work:
        d = Path(work)
        (d / "mock.c").write_text(MOCK)
        subprocess.run([cc, "-Wall", "-Werror", "-fPIC", "-shared",
                        str(d / "mock.c"), "-o", str(d / "libzlink.so")], check=True)
        provider = d / "tf811_zlink"
        subprocess.run([cc, "-Wall", "-Werror", "-I", str(include),
                        str(source / "tf811_zlink.c"), "-pthread", "-ldl",
                        "-o", str(provider)], check=True)
        path = str(d / "provider.sock")
        env = os.environ.copy()
        env["LD_LIBRARY_PATH"] = work  # temp fake SDK only
        process = subprocess.Popen([str(provider), "--sdk", path], env=env,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                client.settimeout(3)
                for _ in range(100):
                    try:
                        client.connect(path)
                        break
                    except (FileNotFoundError, ConnectionRefusedError):
                        if process.poll() is not None:
                            raise RuntimeError("provider exited before connect")
                        time.sleep(.025)
                else:
                    raise TimeoutError("provider failed to bind")
                video = (2, bytes((0, 0, 0, 1, 0x65, 0x22)))
                expected = [state(3,5), state(4,5), (4,b"\x01"), video,
                            (4,b"\x00"), state(6,5), state(3,7), state(4,7),
                            state(4,5), (4,b"\x01"), video]
                for want in expected:
                    assert read_frame(client) == want
                kind, status = read_frame(client)
                assert kind == 3 and b"SDK client initialized" in status
                client.sendall(struct.pack("<IIIIII", MAGIC,5,12,799,479,1))
                client.sendall(struct.pack("<IIIIII", MAGIC,5,12,800,479,1))
                rc = process.wait(3)
                stderr = process.stderr.read().decode()
                assert rc == 2, (rc,stderr)
                assert stderr.count("MOCK TOUCH 799 479 1") == 1, stderr
                assert "MOCK TOUCH 800" not in stderr
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    print("PASS: actual --sdk CLI, callback ABI, socket framing, touch, bounds")

if __name__ == "__main__":
    main()
