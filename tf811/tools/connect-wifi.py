#!/usr/bin/env python3
"""Bring up Wi-Fi on a TF811 Linux console through a Windows serial port."""
import argparse
import getpass
import hashlib
import re
import secrets
import shlex
import sys
import subprocess
from pathlib import Path
import time
import serial
from windows_wifi import get_profile, WifiError

SOCKETS = ("/tmp/wpa_supplicant", "/var/log/wpa_supplicant")
DRIVER = "/lib/modules/4.9.191/8733bs.ko"
CONFIG = "/tmp/wifi.conf"

class Uart:
    def __init__(self, port):
        self.port = port

    def run(self, cmd, timeout=15, check=True, stage="UART command"):
        token = "__TF811_" + secrets.token_hex(4)
        line = f"{cmd}; __tf811_rc=$?; printf '\\n{token}:%s\\n' \"$__tf811_rc\"\n"
        data = line.encode("utf-8")
        if len(data) > 240:
            raise ValueError("Command exceeds the stock console input limit")
        self.port.write(data)
        self.port.flush()
        rx = bytearray()
        deadline = time.monotonic() + timeout
        marker = re.compile(rb"\r?\n" + token.encode() + rb":(\d+)\r?\n")
        while time.monotonic() < deadline:
            rx.extend(self.port.read(self.port.in_waiting or 1))
            m = marker.search(rx)
            if m:
                rc = int(m.group(1))
                output = bytes(rx[:m.start()]).decode("utf-8", errors="replace").replace("\r", "")
                if check and rc:
                    raise RuntimeError(f"{stage} failed (exit {rc})")
                return rc, output
        raise TimeoutError(f"{stage}: no response from Linux UART shell")

    def initialize(self):
        self.port.reset_input_buffer()
        self.port.write(b"\n")
        self.port.flush()
        time.sleep(0.25)
        self.run("true", timeout=5)

    def cli(self, path, command):
        return self.run(f"wpa_cli -p {path} -i wlan0 {command}", check=False)[1]

    def status(self, path):
        return dict(re.findall(r"^([a-zA-Z0-9_]+)=(.*)$", self.cli(path, "status"), re.M))

    def active_socket(self):
        for path in SOCKETS:
            if re.search(r"^PONG$", self.cli(path, "ping"), re.M):
                return path
        return None

    def ip(self):
        output = self.run("ifconfig wlan0", check=False)[1]
        m = re.search(r"\binet (?:addr:)?(\d+\.\d+\.\d+\.\d+)", output)
        return m.group(1) if m and m.group(1) != "0.0.0.0" else None

def wpa_quote(value):
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'

def validate(ssid, password):
    if not 1 <= len(ssid.encode("utf-8")) <= 32 or any(ord(c) < 32 or ord(c) == 127 for c in ssid):
        raise ValueError("SSID must have 1–32 bytes and no control characters")
    if len(password) == 64 and re.fullmatch(r"[a-fA-F0-9]{64}", password):
        return password
    if not 8 <= len(password.encode("utf-8")) <= 63 or any(ord(c) < 32 or ord(c) == 127 for c in password):
        raise ValueError("WPA2 passphrase must have 8–63 bytes (or be a 64-digit PSK)")
    return hashlib.pbkdf2_hmac("sha1", password.encode("utf-8"), ssid.encode("utf-8"), 4096, 32).hex()

def write_config(uart, ssid, password):
    psk = validate(ssid, password)
    lines = ["ctrl_interface=/tmp/wpa_supplicant", "country=PL", "network={",
             "    ssid=" + wpa_quote(ssid), "    psk=" + psk,
             "    key_mgmt=WPA-PSK", "}"]
    # Vendor BusyBox has no stty. Do not require it; transmit only the
    # derived WPA2 PSK rather than the original passphrase, and never print
    # the UART command/echo (the derived PSK must also be kept private).
    stty = uart.run("command -v stty >/dev/null 2>&1", check=False)[0] == 0
    if stty:
        uart.run("stty -echo", stage="Disable console echo")
    try:
        uart.run("umask 077; : > /tmp/wifi.conf", stage="Create RAM Wi-Fi config")
        for line in lines:
            uart.run("printf '%s\\n' " + shlex.quote(line) + " >> " + CONFIG,
                     stage="Write RAM Wi-Fi config")
    finally:
        if stty:
            uart.run("stty echo", check=False)

def connect(uart, ssid, password_provider=None):
    if password_provider is None:
        password_provider = lambda: getpass.getpass("WPA2 password: ")
    uart.initialize()
    print("Enabling RTL8733BS...")
    uart.run("[ -d /sys/class/net/wlan0 ] || (modprobe 8733bs || insmod " + DRIVER + ")", timeout=30, stage="Load RTL8733BS")
    for _ in range(10):
        if uart.run("[ -d /sys/class/net/wlan0 ]", check=False)[0] == 0:
            break
        time.sleep(1)
    else:
        raise RuntimeError("RTL8733BS did not register wlan0")
    uart.run("ifconfig wlan0 up", stage="Enable wlan0")
    path = uart.active_socket()
    if path:
        status = uart.status(path)
        if status.get("wpa_state") == "COMPLETED" and status.get("ssid") == ssid:
            addr = uart.ip()
            if addr:
                print("Already connected:", addr)
                return addr
            print("Already associated; requesting DHCP...")
        elif path != SOCKETS[0]:
            raise RuntimeError("OEM wpa_supplicant owns wlan0; stop it first or connect via the OEM UI")
        else:
            password = password_provider()
            write_config(uart, ssid, password)
            result = uart.cli(path, "reconfigure")
            if not re.search(r"^OK$", result, re.M):
                raise RuntimeError("wpa_supplicant reconfigure failed")
    else:
        if uart.run("busybox pidof wpa_supplicant", check=False)[0] == 0:
            raise RuntimeError("Another wpa_supplicant is running; close it first")
        password = password_provider()
        write_config(uart, ssid, password)
        uart.run("wpa_supplicant -B -D nl80211 -i wlan0 -c /tmp/wifi.conf", timeout=15, stage="Start WPA supplicant")
        path = SOCKETS[0]
    for _ in range(25):
        state = uart.status(path)
        if state.get("wpa_state") == "COMPLETED" and state.get("ssid") == ssid:
            break
        time.sleep(1)
    else:
        raise TimeoutError("Wi-Fi association failed; verify network is 2.4 GHz WPA2")
    print("Requesting DHCP...")
    rc, output = uart.run("udhcpc -i wlan0 -n -q -t 5 -T 3 -s /usr/share/udhcpc/default.script", timeout=40, check=False)
    if rc:
        raise RuntimeError("DHCP failed")
    addr = uart.ip()
    if not addr:
        raise RuntimeError("No IPv4 address after DHCP")
    print("Connected:", addr)
    return addr

def enable_ssh(uart, addr):
    """Install only a local public key; never put the SSH private key on target."""
    if uart.run("[ -x /usr/sbin/dropbear ]", check=False)[0]:
        print("SSH server absent in this image; UART remains required.")
        return
    key = Path.home() / ".ssh" / "tf811_ed25519"
    pub = key.with_suffix(".pub") if key.suffix else Path(str(key) + ".pub")
    key.parent.mkdir(parents=True, exist_ok=True)
    if not key.exists():
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(key),
                        "-C", "tf811-debug"], check=True)
    if not pub.exists():
        public = subprocess.check_output(["ssh-keygen", "-y", "-f", str(key)], text=True).strip()
    else:
        public = pub.read_text(encoding="utf-8").strip()
    fields = public.split()
    if len(fields) < 2 or fields[0] != "ssh-ed25519":
        raise RuntimeError("Unexpected local debug SSH public key type")
    public = " ".join(fields[:2])
    uart.run("mkdir -p /root/.ssh; chmod 700 /root/.ssh; touch /root/.ssh/authorized_keys; chmod 600 /root/.ssh/authorized_keys",
             stage="Prepare SSH authorized_keys")
    if uart.run("grep -Fqx " + shlex.quote(public) + " /root/.ssh/authorized_keys", check=False)[0] != 0:
        uart.run("printf '%s\\n' " + shlex.quote(public) + " >> /root/.ssh/authorized_keys",
                 stage="Install debug public key")
    hostkey = "/etc/dropbear/dropbear_ed25519_host_key"
    created = uart.run("[ -s " + hostkey + " ]", check=False)[0] != 0
    if created:
        uart.run("dropbearkey -t ed25519 -f " + hostkey, timeout=30, stage="Generate device SSH host key")
    _, out = uart.run("dropbearkey -y -f " + hostkey, stage="Read device SSH public host key")
    match = re.search(r"(?m)^ssh-ed25519 ([A-Za-z0-9+/=]+)", out)
    if not match:
        raise RuntimeError("Could not verify device SSH host key")
    known = key.parent / "tf811_known_hosts"
    # This file is dedicated to TF811 and records only the UART-verified host key.
    known.write_text(f"{addr} ssh-ed25519 {match.group(1)}\\n".replace("\\n", "\n"), encoding="ascii")
    if created:
        uart.run("/etc/init.d/S50dropbear restart", timeout=20, stage="Restart Dropbear with host key")
    elif uart.run("busybox pidof dropbear", check=False)[0] != 0:
        uart.run("/etc/init.d/S50dropbear start", timeout=20, stage="Start Dropbear")
    cmd = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10",
           "-o", "StrictHostKeyChecking=yes", "-o", f"UserKnownHostsFile={known}",
           "-o", "IdentitiesOnly=yes", "-o", "KexAlgorithms=curve25519-sha256",
           "-o", "HostKeyAlgorithms=ssh-ed25519", "-i", str(key),
           f"root@{addr}", "uname -r"]
    result = subprocess.run(cmd, check=True, capture_output=True, text=True, timeout=25)
    print("SSH verified:", result.stdout.strip(), "at", addr)
    print("Use tools\\ssh-tf811.bat to connect again.")


def persist_wifi(uart):
    rc, version = uart.run("uname -r", check=False)
    if rc or "-tf811" not in version:
        raise RuntimeError("Persistence is enabled only on our TF811 SD Linux")
    if uart.run("[ -r /tmp/wifi.conf ]", check=False)[0] == 0:
        uart.run("umask 077; cp /tmp/wifi.conf /etc/wpa_supplicant-tf811.conf; chmod 600 /etc/wpa_supplicant-tf811.conf",
                 stage="Save Wi-Fi PSK to our SD rootfs")
        print("Wi-Fi will connect on next boot (PSK stored on our SD).")
    else:
        print("No new RAM Wi-Fi config to persist.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="COM1")
    parser.add_argument("--baud", default=115200, type=int)
    parser.add_argument("--ssid", help="Wi-Fi SSID (default: current Windows Wi-Fi)")
    parser.add_argument("--profile", help="Specific Windows saved Wi-Fi profile name")
    parser.add_argument("--manual", action="store_true", help="Never read Windows saved Wi-Fi profile")
    parser.add_argument("--no-ssh", action="store_true", help="Do not configure Dropbear on the target")
    parser.add_argument("--persist", action="store_true", help="Save the derived Wi-Fi PSK on our SD Linux for reconnect on boot")
    args = parser.parse_args()
    ssid, profile = args.ssid, None
    if not args.manual:
        try:
            profile, _ = get_profile(args.profile or args.ssid, expected_ssid=args.ssid)
            ssid = profile.ssid
            print(f"Windows Wi-Fi profile: {ssid}")
        except (WifiError, OSError, ValueError):
            if not ssid:
                print("Current Windows Wi-Fi unavailable (location permission or disconnected).")
    if not ssid:
        ssid = input("Wi-Fi SSID: ").strip()
        if not args.manual and ssid:
            try:
                profile, _ = get_profile(args.profile or ssid, expected_ssid=ssid)
            except (WifiError, OSError, ValueError):
                pass
    if not ssid:
        parser.error("SSID is required")

    def password_provider():
        if profile is not None:
            try:
                _, password = get_profile(profile.name, plaintext=True, expected_ssid=ssid)
                validate(ssid, password)
                print("Using saved Windows Wi-Fi password (not displayed).")
                return password
            except (WifiError, OSError, ValueError):
                print("Windows key unavailable; enter it manually (administrator may be required).")
        return getpass.getpass("WPA2 password: ")
    try:
        with serial.Serial(args.port, args.baud, timeout=0.15, write_timeout=3,
                           rtscts=False, dsrdtr=False, xonxoff=False) as port:
            uart = Uart(port)
            addr = connect(uart, ssid, password_provider)
            if args.persist:
                persist_wifi(uart)
            if not args.no_ssh:
                enable_ssh(uart, addr)
    except (serial.SerialException, TimeoutError, RuntimeError, ValueError, OSError, subprocess.CalledProcessError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1
    return 0

if __name__ == "__main__":
    sys.exit(main())
