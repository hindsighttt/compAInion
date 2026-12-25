"""Drives the test build of compAInion Setup in a folder of its own: no real install, registry entry or mouse is touched."""
import ctypes
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import tempfile
import time
import winreg
import zlib

ROOT = Path(__file__).resolve().parent.parent
BUILD = Path(os.environ.get("SETUP_BUILD", ROOT / "build/package/cmake/setup/Release"))
SCREENS = ("welcome options running space working stop failed done installed remove removing removed broken").split()
ENTRY = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\{6B4E2C7A-3D1F-4E58-9A0B-C0A1F7E5D2B3}_is1"
RUN = r"Software\Microsoft\Windows\CurrentVersion\Run"
kernel32 = ctypes.WinDLL("kernel32")
kernel32.OpenProcess.restype = ctypes.c_void_p
user32 = ctypes.WinDLL("user32")
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))  # Otherwise Windows moves the clicks on a scaled screen.
user32.FindWindowExW.restype = ctypes.c_void_p
user32.FindWindowExW.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_wchar_p]
user32.GetWindow.restype = ctypes.c_void_p
user32.GetWindow.argtypes = [ctypes.c_void_p, ctypes.c_uint]
user32.SetWindowPos.argtypes = [ctypes.c_void_p, ctypes.c_void_p, *[ctypes.c_int] * 4, ctypes.c_uint]
user32.PostMessageW.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t, ctypes.c_ssize_t]
user32.GetWindowThreadProcessId.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong)]


def until(check, seconds=10, what="that"):
    end = time.monotonic() + seconds
    while True:
        value = check()
        if value:
            return value
        if time.monotonic() > end:
            raise AssertionError(f"Timed out waiting for {what}")
        time.sleep(0.02)


def make_app(folder, version="1.0.0", extra=None):
    """A small stand-in with the same layout as the real one. Its programs keep running until they are closed."""
    ping = Path(os.environ["SystemRoot"]) / "System32/PING.EXE"
    files = {
        "README.md": f"compAInion {version}\n".encode(),
        "build/Release/compAInion.exe": ping.read_bytes(),
        "build/Release/assets/empty.txt": b"",
        "runtime/python/python.exe": ping.read_bytes(),
        "runtime/big.bin": bytes(range(256)) * 4096 * 8 + random.Random(version).randbytes(2 << 20),
        "tools/voice_chat.py": f"VERSION = '{version}'\n".encode(),
        "tools/remote_stage/index.html": "<p>héllo</p>".encode(),
        **(extra or {}),
    }
    for name, content in files.items():
        path = folder / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
    return files


def pack(folder, version, output, program=None):
    subprocess.run([BUILD / "waifu_setup_pack.exe", program or BUILD / "waifu_setup_test.exe", folder, version, output], check=True, capture_output=True, timeout=300)
    return output


class Sandbox:
    def __init__(self):
        self.root = Path(tempfile.mkdtemp(prefix="setup-test-")).resolve()
        self.profile = self.root / "Profile"
        self.temp = self.root / "Temp"
        self.profile.mkdir()
        self.temp.mkdir()
        self.default = self.root / "Local/Programs/compAInion"
        self.desktop = self.root / "Desktop/compAInion.lnk"
        self.menu = self.root / "Start menu/compAInion.lnk"
        self.key = r"Software\compAInion setup test" + "\\" + self.root.name
        self.env = dict(os.environ, SETUP_SANDBOX=str(self.root), LOCALAPPDATA=str(self.profile), TEMP=str(self.temp), TMP=str(self.temp))
        self.windows = []
        self.desktop.parent.mkdir()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        for window in self.windows:
            window.kill()
        for process in self.inside():
            subprocess.run(["taskkill", "/F", "/PID", str(process)], capture_output=True)
        subprocess.run(["reg", "delete", "HKCU\\" + self.key, "/f"], capture_output=True)
        for _ in range(20):
            shutil.rmtree(self.root, ignore_errors=True)
            if not self.root.exists():
                break
            time.sleep(0.1)

    def inside(self):
        """Programs that run from this sandbox."""
        ids, used = (ctypes.c_ulong * 8192)(), ctypes.c_ulong()
        kernel32.K32EnumProcesses(ids, ctypes.sizeof(ids), ctypes.byref(used))
        found = []
        for process in ids[:used.value // 4]:
            if handle := kernel32.OpenProcess(0x1000, False, process):
                path, size = ctypes.create_unicode_buffer(2048), ctypes.c_ulong(2048)
                if kernel32.QueryFullProcessImageNameW(ctypes.c_void_p(handle), 0, path, ctypes.byref(size)) and path.value.lower().startswith(str(self.root).lower() + "\\"):
                    found.append(process)
                kernel32.CloseHandle(ctypes.c_void_p(handle))
        return found

    def value(self, path, name):
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, self.key + "\\" + path) as key:
                return winreg.QueryValueEx(key, name)[0]
        except OSError:  # Not there, or being deleted right now.
            return None

    def set_value(self, path, name, value):
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, self.key + "\\" + path) as key:
            winreg.SetValueEx(key, name, 0, winreg.REG_SZ, value)

    def silent(self, exe, *options, timeout=120):
        return subprocess.run([str(exe), "--silent", *map(str, options)], env=self.env, timeout=timeout, capture_output=True, text=True)

    def open(self, exe, *options, still=False):
        window = Setup(self, exe, options, still)
        self.windows.append(window)
        return window

    def files(self, folder=None):
        folder = folder or self.default
        return {p.relative_to(folder).as_posix(): p.read_bytes() for p in folder.rglob("*") if p.is_file()}


class Setup:
    """The window, by what is written on its controls."""

    def __init__(self, sandbox, exe, options=(), still=False):
        self.sandbox = sandbox
        env = dict(sandbox.env, **({"SETUP_STILL": "1"} if still else {}))
        self.process = subprocess.Popen([str(exe), *map(str, options)], env=env)
        self.handle = until(self.find, 15, "the window")

    def find(self, title=None):
        handle = None
        for name in ("compAInion Setup", "compAInion Uninstall"):
            while handle := user32.FindWindowExW(None, handle, "compAInionSetup", name):
                owner = ctypes.c_ulong()
                user32.GetWindowThreadProcessId(handle, ctypes.byref(owner))
                if owner.value == self.process.pid and user32.IsWindowVisible(ctypes.c_void_p(handle)):
                    return handle
        return None

    def shadow(self):
        """The window that draws the card's shadow."""
        handle = None
        while handle := user32.FindWindowExW(None, handle, "compAInionSetup", ""):
            owner = ctypes.c_ulong()
            user32.GetWindowThreadProcessId(handle, ctypes.byref(owner))
            if owner.value == self.process.pid:
                return handle
        return None

    def darkened(self):
        """Whether the shadow is in front of the card."""
        below = self.shadow()
        while below := user32.GetWindow(below, 2):
            if below == self.handle:
                return True
        return False

    def look(self):
        """Has the window write down its last picture and controls."""
        ask = self.sandbox.root / "look"
        ask.touch()
        until(lambda: not ask.exists(), 10, "a picture")
        self.controls = {}
        for line in (self.sandbox.root / "controls.txt").read_text("utf-8").splitlines():
            first, second, *rest = line.split(" ", 2)
            if first == "screen":
                self.screen = SCREENS[int(second)]
            elif first == "scale":
                self.scale = float(second)
            elif first == "progress":
                self.progress = float(second)
            else:
                name, count = rest[0], 2
                while name in self.controls:  # The second of the same name is "name 2".
                    name, count = f"{rest[0]} {count}", count + 1
                self.controls[name] = (float(first), float(second))
        return self.screen

    def wait(self, screen, seconds=30):
        until(lambda: self.look() == screen, seconds, f"the {screen} screen, still on {getattr(self, 'screen', None)}")
        time.sleep(0.15)  # Its controls take the last screen's place.
        self.look()

    def press(self, label):
        self.look()
        x, y = (round(v * self.scale) for v in self.controls[label])
        at = (y << 16) | x
        for message, keys in ((0x200, 0), (0x201, 1), (0x202, 0)):
            user32.PostMessageW(self.handle, message, keys, at)
        time.sleep(0.12)

    def key(self, code):
        user32.PostMessageW(self.handle, 0x100, code, 1)
        user32.PostMessageW(self.handle, 0x101, code, 0xC0000001 - (1 << 32))
        time.sleep(0.12)

    def type(self, text):
        for letter in text:
            user32.PostMessageW(self.handle, 0x102, ord(letter), 1)
        time.sleep(0.15)

    def close(self):
        user32.PostMessageW(self.handle, 0x10, 0, 0)

    def gone(self, seconds=10):
        self.process.wait(seconds)
        return self.process.returncode

    def kill(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()

    def picture(self, path):
        self.look()
        raw = (self.sandbox.root / "picture.raw").read_bytes()
        width, height = struct.unpack("<ii", raw[:8])
        rows = bytearray()
        for y in range(height):
            row = raw[8 + y * width * 4:8 + (y + 1) * width * 4]
            line = bytearray(width * 4)
            line[0::4], line[1::4], line[2::4], line[3::4] = row[2::4], row[1::4], row[0::4], b"\xff" * width
            rows += b"\0" + line
        chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
        Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b""))
