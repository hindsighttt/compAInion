"""Paste text into the app in front, then give the user their clipboard back. The text is never logged."""

from contextlib import contextmanager
import ctypes
from enum import Enum
import sys
import threading
import time

WINDOWS = sys.platform == "win32"

class Outcome(Enum):
    PASTED = 1
    COPIED = 2  # Nothing in front takes text.
    BLOCKED = 3
    NOT_ALLOWED = 4  # macOS only lets apps the user has chosen press keys.


if WINDOWS:
    from ctypes import wintypes

    # Private handles: argtypes set on ctypes.windll are shared with every other module in the voice process.
    user32 = ctypes.WinDLL("user32")
    kernel32 = ctypes.WinDLL("kernel32")
    advapi32 = ctypes.WinDLL("advapi32")


    def declare(library, name, result, *arguments):
        function = getattr(library, name)
        function.restype, function.argtypes = result, arguments


    declare(user32, "CreateWindowExW", wintypes.HWND, wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE,
            wintypes.LPVOID)
    declare(user32, "DestroyWindow", wintypes.BOOL, wintypes.HWND)
    declare(user32, "OpenClipboard", wintypes.BOOL, wintypes.HWND)
    declare(user32, "CloseClipboard", wintypes.BOOL)
    declare(user32, "EmptyClipboard", wintypes.BOOL)
    declare(user32, "GetClipboardData", wintypes.HANDLE, wintypes.UINT)
    declare(user32, "SetClipboardData", wintypes.HANDLE, wintypes.UINT, wintypes.HANDLE)
    declare(user32, "EnumClipboardFormats", wintypes.UINT, wintypes.UINT)
    declare(user32, "RegisterClipboardFormatW", wintypes.UINT, wintypes.LPCWSTR)
    declare(user32, "GetClipboardSequenceNumber", wintypes.DWORD)
    declare(user32, "GetForegroundWindow", wintypes.HWND)
    declare(user32, "GetClassNameW", ctypes.c_int, wintypes.HWND, wintypes.LPWSTR, ctypes.c_int)
    declare(user32, "GetWindowThreadProcessId", wintypes.DWORD, wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
    declare(user32, "GetAsyncKeyState", ctypes.c_short, ctypes.c_int)
    declare(user32, "MapVirtualKeyW", wintypes.UINT, wintypes.UINT, wintypes.UINT)
    declare(kernel32, "GlobalAlloc", wintypes.HANDLE, wintypes.UINT, ctypes.c_size_t)
    declare(kernel32, "GlobalFree", wintypes.HANDLE, wintypes.HANDLE)
    declare(kernel32, "GlobalLock", ctypes.c_void_p, wintypes.HANDLE)
    declare(kernel32, "GlobalUnlock", wintypes.BOOL, wintypes.HANDLE)
    declare(kernel32, "GlobalSize", ctypes.c_size_t, wintypes.HANDLE)
    declare(kernel32, "OpenProcess", wintypes.HANDLE, wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    declare(kernel32, "GetCurrentProcess", wintypes.HANDLE)
    declare(kernel32, "CloseHandle", wintypes.BOOL, wintypes.HANDLE)
    declare(advapi32, "OpenProcessToken", wintypes.BOOL, wintypes.HANDLE, wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE))
    declare(advapi32, "GetTokenInformation", wintypes.BOOL, wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p,
            wintypes.DWORD, ctypes.POINTER(wintypes.DWORD))

    CF_UNICODETEXT = 13
    GMEM_MOVEABLE, GMEM_ZEROINIT = 2, 0x40
    HWND_MESSAGE = wintypes.HWND(-3)
    SNAPSHOT_LIMIT = 64 * 1024 * 1024
    # Bitmap, metafile, palette, enhanced metafile, owner-drawn and GDI-object formats are not plain memory blocks.
    HANDLE_FORMATS = {2, 3, 9, 14, *range(0x80, 0x8F), *range(0x300, 0x400)}
    # Keep dictated text out of clipboard history, cloud sync and clipboard managers.
    PRIVATE_FORMATS = tuple(user32.RegisterClipboardFormatW(name) for name in (
        "ExcludeClipboardContentFromMonitorProcessing", "CanIncludeInClipboardHistory", "CanUploadToCloudClipboard"))
    HISTORY_FORMATS = PRIVATE_FORMATS[1:]
    DESKTOP_CLASSES = {"Progman", "WorkerW", "Shell_TrayWnd", "Shell_SecondaryTrayWnd"}
    VK_SHIFT, VK_CONTROL, VK_MENU, VK_V, VK_LWIN, VK_RWIN = 0x10, 0x11, 0x12, 0x56, 0x5B, 0x5C
    INPUT_KEYBOARD, KEYEVENTF_KEYUP = 1, 2
    PROCESS_QUERY_LIMITED_INFORMATION, TOKEN_QUERY, TOKEN_ELEVATION = 0x1000, 8, 20


    class MOUSEINPUT(ctypes.Structure):
        _fields_ = [("dx", wintypes.LONG), ("dy", wintypes.LONG), ("mouseData", wintypes.DWORD),
                    ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD), ("dwExtraInfo", ctypes.c_size_t)]


    class KEYBDINPUT(ctypes.Structure):
        _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD), ("dwFlags", wintypes.DWORD),
                    ("time", wintypes.DWORD), ("dwExtraInfo", ctypes.c_size_t)]


    class _INPUTUNION(ctypes.Union):
        _fields_ = [("mi", MOUSEINPUT), ("ki", KEYBDINPUT)]  # The mouse member sets the size Windows expects.


    class INPUT(ctypes.Structure):
        _anonymous_ = ("union",)
        _fields_ = [("type", wintypes.DWORD), ("union", _INPUTUNION)]


    declare(user32, "SendInput", wintypes.UINT, wintypes.UINT, ctypes.POINTER(INPUT), ctypes.c_int)

    class WindowsClipboard:
        @contextmanager
        def _open(self):
            # With no owner window, SetClipboardData can fail after EmptyClipboard.
            window = user32.CreateWindowExW(0, "STATIC", None, 0, 0, 0, 0, 0, HWND_MESSAGE, None, None, None)
            if not window:
                raise OSError("Could not create the clipboard window")
            try:
                # Another app may hold the clipboard for a moment while it writes; retry briefly.
                for _ in range(20):
                    if user32.OpenClipboard(window):
                        break
                    time.sleep(0.025)
                else:
                    raise ValueError("The clipboard is busy in another app. Try again in a moment.")
                try:
                    yield
                finally:
                    user32.CloseClipboard()
            finally:
                user32.DestroyWindow(window)

        def sequence(self):
            return user32.GetClipboardSequenceNumber()

        def snapshot(self):
            """Every memory-backed format as (format, bytes), or None if the clipboard cannot be saved."""
            with self._open():
                saved, total, current, found = [], 0, 0, False
                while current := user32.EnumClipboardFormats(current):
                    found = True
                    if current in HANDLE_FORMATS:
                        continue
                    handle = user32.GetClipboardData(current)
                    if not handle:
                        # A password manager's "leave this alone" marker can be listed with no data behind it.
                        if current == PRIVATE_FORMATS[0]:
                            saved.append((current, b""))
                        continue
                    size = kernel32.GlobalSize(handle)
                    if total + size > SNAPSHOT_LIMIT:
                        return None
                    if not size:  # It cannot be locked, but being there can matter: password managers mark secrets so.
                        saved.append((current, b""))
                        continue
                    pointer = kernel32.GlobalLock(handle)
                    if not pointer:
                        continue
                    try:
                        saved.append((current, ctypes.string_at(pointer, size)))
                    finally:
                        kernel32.GlobalUnlock(handle)
                    total += size
                return None if found and not saved else saved

        def write_text(self, text, private):
            """Replace the clipboard with text and return the sequence number that identifies this write."""
            data = text.encode("utf-16-le", errors="replace") + b"\x00\x00"
            with self._open():
                if not (user32.EmptyClipboard() and self._put(CF_UNICODETEXT, data)):
                    raise OSError("Could not write to the clipboard")
                if private:
                    for number in PRIVATE_FORMATS:
                        self._put(number, bytes(4))  # DWORD 0: not allowed in history or the cloud.
            return self.sequence()

        def restore(self, saved):
            before = self.sequence()
            with self._open():
                # Opening can wait on another app's write, and that newer copy must survive.
                if self.sequence() != before or not user32.EmptyClipboard():
                    return
                for number, data in saved:
                    self._put(number, data)
                if saved:
                    # This was recorded when the user first copied it. Recording it again could put something its owner
                    # kept out of history into it, and into cloud sync.
                    for number in set(HISTORY_FORMATS) - {number for number, _ in saved}:
                        self._put(number, bytes(4))

        def _put(self, number, data):
            # An empty block cannot be locked, so an empty format gets one zero byte.
            handle = kernel32.GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, max(len(data), 1))
            if not handle:
                return False
            pointer = kernel32.GlobalLock(handle)
            if pointer:
                ctypes.memmove(pointer, data, len(data))
                kernel32.GlobalUnlock(handle)
                if user32.SetClipboardData(number, handle):
                    return True  # The clipboard owns the block now.
            kernel32.GlobalFree(handle)
            return False


    def held(key):
        return bool(user32.GetAsyncKeyState(key) & 0x8000)


    def is_elevated(process):
        """False when it cannot be told."""
        token = wintypes.HANDLE()
        if not advapi32.OpenProcessToken(process, TOKEN_QUERY, ctypes.byref(token)):
            return False
        try:
            elevation, length = wintypes.DWORD(), wintypes.DWORD()
            if not advapi32.GetTokenInformation(token, TOKEN_ELEVATION, ctypes.byref(elevation),
                                                ctypes.sizeof(elevation), ctypes.byref(length)):
                return False
            return bool(elevation.value)
        finally:
            kernel32.CloseHandle(token)


    def key_events(keys):
        events = (INPUT * len(keys))()
        for event, (key, flags) in zip(events, keys):
            # Both codes: apps that read scan codes get one, and Ctrl+V still works on layouts that move V.
            event.type = INPUT_KEYBOARD
            event.ki = KEYBDINPUT(key, user32.MapVirtualKeyW(key, 0), flags, 0, 0)
        return events


    class WindowsKeyboard:
        def permitted(self):
            return True

        def accepts_text(self):
            window = user32.GetForegroundWindow()
            if not window:
                return False
            name = ctypes.create_unicode_buffer(256)
            user32.GetClassNameW(window, name, len(name))
            return name.value not in DESKTOP_CLASSES

        def elevated(self):
            # Windows does not reliably report the input it drops for an administrator window, so ask up front.
            process_id = wintypes.DWORD()
            user32.GetWindowThreadProcessId(user32.GetForegroundWindow(), ctypes.byref(process_id))
            process = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, process_id.value)
            if not process:
                return False
            try:
                return is_elevated(process) and not is_elevated(kernel32.GetCurrentProcess())
            finally:
                kernel32.CloseHandle(process)

        def modifiers_held(self):
            return any(held(key) for key in (VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN))

        def send_paste(self):
            keys = [(VK_V, 0), (VK_V, KEYEVENTF_KEYUP)]
            if not held(VK_CONTROL):  # A Ctrl the user is holding is left alone.
                keys = [(VK_CONTROL, 0), *keys, (VK_CONTROL, KEYEVENTF_KEYUP)]
            events = key_events(keys)
            sent = user32.SendInput(len(events), events, ctypes.sizeof(INPUT))
            if sent == len(events):
                return True
            if sent:  # Never leave a key stuck down after a partial send.
                releases = key_events([key for key in keys if key[1] == KEYEVENTF_KEYUP])
                user32.SendInput(len(releases), releases, ctypes.sizeof(INPUT))
            return False

    Clipboard, Keyboard = WindowsClipboard, WindowsKeyboard
else:
    from mac_paste import MacClipboard as Clipboard, MacKeyboard as Keyboard


class Paster:
    def __init__(self, clipboard=None, keyboard=None, sleep=time.sleep, restore_delay=0.5, modifier_limit=2.0):
        self.clipboard = clipboard or Clipboard()
        self.keyboard = keyboard or Keyboard()
        self.sleep, self.restore_delay, self.modifier_limit = sleep, restore_delay, modifier_limit
        self._lock = threading.Lock()
        self._pending = None  # (timer, saved clipboard, sequence of our write) until the restore has run

    def paste(self, text):
        with self._lock:  # A due restore waits here, so it cannot land between our write and Ctrl+V.
            deadline = time.monotonic() + self.modifier_limit
            while self.keyboard.modifiers_held() and time.monotonic() < deadline:
                self.sleep(0.01)
            if not self.keyboard.permitted():
                return self._keep(text, Outcome.NOT_ALLOWED)
            if not self.keyboard.accepts_text():
                return self._keep(text, Outcome.COPIED)
            if self.keyboard.elevated():
                return self._keep(text, Outcome.BLOCKED)
            # If the clipboard still holds our last paste, the user's own content is the one saved before it.
            if self._pending and self.clipboard.sequence() == self._pending[2]:
                saved = self._pending[1]
            else:
                saved = self.clipboard.snapshot()
            written = self.clipboard.write_text(text, private=True)
            self._forget_pending()
            if not self.keyboard.send_paste():
                return Outcome.BLOCKED
            if saved is not None:
                timer = threading.Timer(self.restore_delay, self._restore)
                timer.daemon = False  # Quitting right after a paste still restores.
                self._pending = (timer, saved, written)
                timer.start()
            return Outcome.PASTED

    def copy(self, text):
        with self._lock:
            self.clipboard.write_text(text, private=False)
            self._forget_pending()

    def _keep(self, text, outcome):
        """Leave the text on the clipboard for the user to paste themselves."""
        self.clipboard.write_text(text, private=True)
        self._forget_pending()
        return outcome

    def _forget_pending(self):
        if self._pending:
            self._pending[0].cancel()
            self._pending = None

    def _restore(self):
        with self._lock:
            # A timer that was replaced while waiting for the lock has nothing left to do.
            if not self._pending or self._pending[0] is not threading.current_thread():
                return
            _, saved, written = self._pending
            self._pending = None
            if self.clipboard.sequence() != written:
                return  # Something else was copied since; it stays.
            try:
                self.clipboard.restore(saved)
            except (OSError, ValueError) as error:
                print(f"Could not restore the clipboard: {error}", file=sys.stderr)
