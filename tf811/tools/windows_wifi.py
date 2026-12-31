"""Read only the chosen/current Windows WLAN profile; never log or persist PSKs."""
import ctypes as C
from ctypes import wintypes as W
from dataclasses import dataclass
import xml.etree.ElementTree as ET

class WifiError(RuntimeError):
    pass

class GUID(C.Structure):
    _fields_ = [("Data1", W.DWORD), ("Data2", W.WORD), ("Data3", W.WORD),
                ("Data4", C.c_ubyte * 8)]

class InterfaceInfo(C.Structure):
    _fields_ = [("guid", GUID), ("description", W.WCHAR * 256), ("state", C.c_int)]

class ConnectionPrefix(C.Structure):
    _fields_ = [("state", C.c_int), ("mode", C.c_int), ("name", W.WCHAR * 256)]

@dataclass(frozen=True)
class Profile:
    name: str
    ssid: str

def parse_profile(xml, plaintext=False):
    root = ET.fromstring(xml)
    name = root.findtext("{*}name")
    ssid = root.findtext("{*}SSIDConfig/{*}SSID/{*}name")
    if ssid is None:
        hex_ssid = root.findtext("{*}SSIDConfig/{*}SSID/{*}hex")
        if hex_ssid:
            ssid = bytes.fromhex(hex_ssid).decode("utf-8")
    if not ssid or not name:
        raise WifiError("Windows profile has no Wi-Fi SSID")
    key = None
    if plaintext:
        security = root.find("{*}MSM/{*}security")
        if security is None:
            raise WifiError("No compatible WPA/WPA2 password in Windows profile")
        auth = security.findtext("{*}authEncryption/{*}authentication")
        shared = security.find("{*}sharedKey")
        if auth not in ("WPAPSK", "WPA2PSK") or shared is None:
            raise WifiError("Windows profile is not WPA/WPA2 Personal")
        if shared.findtext("{*}protected", "").lower() != "false":
            raise WifiError("Windows did not grant plaintext-key access")
        key = shared.findtext("{*}keyMaterial")
        if not key:
            raise WifiError("Windows did not return the saved Wi-Fi key")
    return Profile(name, ssid), key

class Wlan:
    def __init__(self):
        if not hasattr(C, "WinDLL"):
            raise WifiError("Windows WLAN API is unavailable")
        self.lib = C.WinDLL("wlanapi.dll")
        self.handle = W.HANDLE()
        self.version = W.DWORD()
        P = C.POINTER
        for name, args in {
            "WlanOpenHandle": [W.DWORD, C.c_void_p, P(W.DWORD), P(W.HANDLE)],
            "WlanCloseHandle": [W.HANDLE, C.c_void_p],
            "WlanEnumInterfaces": [W.HANDLE, C.c_void_p, P(C.c_void_p)],
            "WlanQueryInterface": [W.HANDLE, P(GUID), C.c_int, C.c_void_p, P(W.DWORD), P(C.c_void_p), P(C.c_int)],
            "WlanGetProfile": [W.HANDLE, P(GUID), W.LPCWSTR, C.c_void_p, P(C.c_void_p), P(W.DWORD), P(W.DWORD)],
            "WlanFreeMemory": [C.c_void_p],
        }.items():
            f = getattr(self.lib, name)
            f.argtypes = args
            f.restype = None if name == "WlanFreeMemory" else W.DWORD
        self.check(self.lib.WlanOpenHandle(2, None, C.byref(self.version), C.byref(self.handle)), "WlanOpenHandle")

    @staticmethod
    def check(code, name):
        if code:
            raise WifiError(f"{name} returned Windows error {code}")

    def close(self):
        if self.handle:
            self.lib.WlanCloseHandle(self.handle, None)
            self.handle = W.HANDLE()

    def interfaces(self):
        ptr = C.c_void_p()
        self.check(self.lib.WlanEnumInterfaces(self.handle, None, C.byref(ptr)), "WlanEnumInterfaces")
        try:
            count = W.DWORD.from_address(ptr.value).value
            return [InterfaceInfo.from_buffer_copy(C.string_at(ptr.value + 8 + n*C.sizeof(InterfaceInfo), C.sizeof(InterfaceInfo))) for n in range(count)]
        finally:
            self.lib.WlanFreeMemory(ptr)

    def current_name(self, info):
        ptr, size, op_type = C.c_void_p(), W.DWORD(), C.c_int()
        self.check(self.lib.WlanQueryInterface(self.handle, C.byref(info.guid), 7, None, C.byref(size), C.byref(ptr), C.byref(op_type)), "WlanQueryInterface")
        try:
            if size.value < C.sizeof(ConnectionPrefix):
                raise WifiError("Invalid WLAN connection response")
            return ConnectionPrefix.from_address(ptr.value).name
        finally:
            self.lib.WlanFreeMemory(ptr)

    def get(self, info, name, plaintext=False):
        ptr = C.c_void_p()
        flags = W.DWORD(4 if plaintext else 0)
        access = W.DWORD()
        self.check(self.lib.WlanGetProfile(self.handle, C.byref(info.guid), name, None, C.byref(ptr), C.byref(flags), C.byref(access)), "WlanGetProfile")
        try:
            return parse_profile(C.wstring_at(ptr.value), plaintext)
        finally:
            self.lib.WlanFreeMemory(ptr)

def get_profile(name=None, plaintext=False, expected_ssid=None):
    """No profile enumeration: only active connection or exact supplied profile."""
    wlan = Wlan()
    try:
        last = None
        for info in wlan.interfaces():
            try:
                selected = name
                if selected is None:
                    if info.state != 1:
                        continue
                    selected = wlan.current_name(info)
                if not selected:
                    continue
                profile, key = wlan.get(info, selected, plaintext)
                if expected_ssid is not None and profile.ssid != expected_ssid:
                    raise WifiError("Saved profile SSID differs from requested network")
                return profile, key
            except WifiError as exc:
                last = exc
        raise last or WifiError("No matching connected Wi-Fi interface or saved profile")
    finally:
        wlan.close()
