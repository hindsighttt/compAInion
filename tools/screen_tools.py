"""Let Cissia know what is on the user's screen: cursor position, open windows, and screenshots.

Everything here is local Windows API work. Nothing is sent anywhere by this module; a vision model that
describes the screenshots is plugged in separately.
"""

from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import struct
import time
import zlib

import numpy as np

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
kernel32 = ctypes.windll.kernel32
dwmapi = ctypes.windll.dwmapi

# Physical pixels everywhere, so cursor and window coordinates match the captured images.
try:
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))  # PER_MONITOR_AWARE_V2
except (AttributeError, OSError):
    pass

# Handles are 64-bit: declare argument and return types so ctypes does not truncate them to int.
H = wintypes.HANDLE
gdi32.CreateCompatibleDC.argtypes = [H]
gdi32.CreateDIBSection.argtypes = [H, ctypes.c_void_p, wintypes.UINT, ctypes.POINTER(ctypes.c_void_p), H, wintypes.DWORD]
gdi32.SelectObject.argtypes = [H, H]
gdi32.DeleteObject.argtypes = [H]
gdi32.DeleteDC.argtypes = [H]
gdi32.BitBlt.argtypes = [H, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, H, ctypes.c_int, ctypes.c_int,
                         wintypes.DWORD]
user32.PrintWindow.argtypes = [wintypes.HWND, H, wintypes.UINT]
user32.GetDC.argtypes = [wintypes.HWND]
user32.ReleaseDC.argtypes = [wintypes.HWND, H]
user32.GetAncestor.argtypes = [wintypes.HWND, wintypes.UINT]
user32.GetWindow.restype = wintypes.HWND
user32.GetWindow.argtypes = [wintypes.HWND, wintypes.UINT]
user32.WindowFromPoint.argtypes = [wintypes.POINT]
user32.MonitorFromPoint.argtypes = [wintypes.POINT, wintypes.DWORD]
user32.GetForegroundWindow.restype = wintypes.HWND
user32.WindowFromPoint.restype = wintypes.HWND
user32.GetAncestor.restype = wintypes.HWND
user32.MonitorFromPoint.restype = wintypes.HANDLE
user32.GetDC.restype = wintypes.HDC
gdi32.CreateCompatibleDC.restype = wintypes.HDC
gdi32.CreateDIBSection.restype = wintypes.HBITMAP
gdi32.SelectObject.restype = wintypes.HGDIOBJ
kernel32.OpenProcess.restype = wintypes.HANDLE

# compAInion's own windows never show up in her view of the screen.
OWN_WINDOW_CLASSES = {"WaifuAI.DesktopOverlay", "WaifuAI.MicrophoneOverlay", "WaifuAI.AgentCursor"}
OWN_TITLES = ("compAInion Studio", "compAInion Live", "compAInion Microphone")
MAX_IMAGE_SIDE = 1600
WINDOW_LIMIT = 30


class MONITORINFO(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.DWORD), ("rcMonitor", wintypes.RECT), ("rcWork", wintypes.RECT),
                ("dwFlags", wintypes.DWORD)]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", wintypes.DWORD), ("biWidth", wintypes.LONG), ("biHeight", wintypes.LONG),
                ("biPlanes", wintypes.WORD), ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
                ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", wintypes.LONG),
                ("biYPelsPerMeter", wintypes.LONG), ("biClrUsed", wintypes.DWORD),
                ("biClrImportant", wintypes.DWORD)]


def window_text(hwnd):
    length = user32.GetWindowTextLengthW(hwnd)
    buffer = ctypes.create_unicode_buffer(length + 1)
    user32.GetWindowTextW(hwnd, buffer, length + 1)
    return buffer.value


def window_class(hwnd):
    buffer = ctypes.create_unicode_buffer(256)
    user32.GetClassNameW(hwnd, buffer, 256)
    return buffer.value


def process_name(hwnd):
    pid = wintypes.DWORD()
    user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    handle = kernel32.OpenProcess(0x1000, False, pid.value)  # PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return ""
    try:
        size = wintypes.DWORD(1024)
        buffer = ctypes.create_unicode_buffer(size.value)
        if kernel32.QueryFullProcessImageNameW(handle, 0, buffer, ctypes.byref(size)):
            return buffer.value.rsplit("\\", 1)[-1]
        return ""
    finally:
        kernel32.CloseHandle(handle)


def window_rect(hwnd):
    """The visible frame of a window (without the invisible resize borders Windows adds)."""
    rect = wintypes.RECT()
    if dwmapi.DwmGetWindowAttribute(hwnd, 9, ctypes.byref(rect), ctypes.sizeof(rect)) != 0:  # EXTENDED_FRAME_BOUNDS
        user32.GetWindowRect(hwnd, ctypes.byref(rect))
    return rect.left, rect.top, rect.right, rect.bottom


def cloaked(hwnd):
    value = wintypes.DWORD()
    return dwmapi.DwmGetWindowAttribute(hwnd, 14, ctypes.byref(value), ctypes.sizeof(value)) == 0 and value.value != 0


def is_own(hwnd):
    return window_class(hwnd) in OWN_WINDOW_CLASSES or window_text(hwnd).startswith(OWN_TITLES)


def own_windows():
    """compAInion's visible windows (Studio, Live overlay), which show Cissia herself."""
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def visit(hwnd, _):
        if user32.IsWindowVisible(hwnd) and is_own(hwnd):
            found.append(hwnd)
        return True

    user32.EnumWindows(visit, 0)
    return found


def describe(hwnd):
    if not hwnd:
        return None
    return {"title": window_text(hwnd)[:200], "app": process_name(hwnd)}


def top_windows():
    """Visible top-level app windows, front to back, excluding compAInion's own."""
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def visit(hwnd, _):
        if (user32.IsWindowVisible(hwnd) and window_text(hwnd).strip() and not cloaked(hwnd)
                and not user32.GetWindow(hwnd, 4)  # GW_OWNER: skip dialogs owned by other windows
                and not (user32.GetWindowLongW(hwnd, -20) & 0x80)  # WS_EX_TOOLWINDOW
                and not is_own(hwnd)):
            found.append(hwnd)
        return True

    user32.EnumWindows(visit, 0)
    return found


def cursor_position():
    point = wintypes.POINT()
    user32.GetCursorPos(ctypes.byref(point))
    return point.x, point.y


def monitor_rect(x, y):
    monitor = user32.MonitorFromPoint(wintypes.POINT(x, y), 2)  # MONITOR_DEFAULTTONEAREST
    info = MONITORINFO()
    info.cbSize = ctypes.sizeof(info)
    user32.GetMonitorInfoW(monitor, ctypes.byref(info))
    r = info.rcMonitor
    return r.left, r.top, r.right, r.bottom


def capture(source_dc, left, top, width, height, window=None):
    """Copy pixels into a top-down BGRA array, from the screen or (with window) via PrintWindow."""
    memory = gdi32.CreateCompatibleDC(source_dc)
    header = BITMAPINFOHEADER(ctypes.sizeof(BITMAPINFOHEADER), width, -height, 1, 32, 0, 0, 0, 0, 0, 0)
    bits = ctypes.c_void_p()
    bitmap = gdi32.CreateDIBSection(memory, ctypes.byref(header), 0, ctypes.byref(bits), None, 0)
    if not bitmap:
        gdi32.DeleteDC(memory)
        raise ValueError("Could not allocate a screenshot")
    previous = gdi32.SelectObject(memory, bitmap)
    try:
        if window is not None:
            # PW_RENDERFULLCONTENT also captures GPU-drawn content such as browsers and editors.
            ok = user32.PrintWindow(window, memory, 2)
        else:
            ok = gdi32.BitBlt(memory, 0, 0, width, height, source_dc, left, top, 0x00CC0020 | 0x40000000)
        if not ok:
            raise ValueError("Windows would not capture that")
        pixels = np.ctypeslib.as_array(ctypes.cast(bits, ctypes.POINTER(ctypes.c_uint8)), (height, width, 4)).copy()
    finally:
        gdi32.SelectObject(memory, previous)
        gdi32.DeleteObject(bitmap)
        gdi32.DeleteDC(memory)
    return pixels[:, :, 2::-1]  # BGRA to RGB


def shrink(rgb):
    """Average whole blocks of pixels down to at most MAX_IMAGE_SIDE, keeping text as legible as possible."""
    factor = max(1, -(-max(rgb.shape[:2]) // MAX_IMAGE_SIDE))
    if factor == 1:
        return rgb, 1
    height, width = rgb.shape[0] // factor * factor, rgb.shape[1] // factor * factor
    blocks = rgb[:height, :width].reshape(height // factor, factor, width // factor, factor, 3)
    return blocks.mean(axis=(1, 3)).round().astype(np.uint8), factor


def mark_cursor(rgb, x, y):
    """Draw a red ring with a white edge around the cursor so a vision model can point to it."""
    if not (0 <= x < rgb.shape[1] and 0 <= y < rgb.shape[0]):
        return
    yy, xx = np.ogrid[:rgb.shape[0], :rgb.shape[1]]
    distance = np.sqrt((xx - x) ** 2 + (yy - y) ** 2)
    rgb[(distance >= 11) & (distance <= 15)] = (255, 255, 255)
    rgb[(distance >= 12) & (distance <= 14)] = (230, 30, 30)


def encode_png(rgb):
    height, width = rgb.shape[:2]
    rows = np.hstack([np.zeros((height, 1), np.uint8), rgb.reshape(height, width * 3)]).tobytes()

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows, 6)) + chunk(b"IEND", b""))


class ScreenTools:
    def __init__(self, control_directory=None):
        # The viewer watches this folder; it hides compAInion's windows from captures on request.
        self.control_directory = control_directory

    @contextmanager
    def without_cissia(self):
        """Ask compAInion to keep its own windows out of the picture while a screenshot is taken.

        The viewer applies the request within a frame or two and confirms it. Without a running viewer
        (or a confirmation within half a second), the screenshot is taken anyway.
        """
        if self.control_directory is None or not any(is_own(hwnd) for hwnd in own_windows()):
            yield
            return
        request = self.control_directory / "capture-request.txt"
        acknowledged = self.control_directory / "capture-ack.txt"
        hide_id = time.time_ns()

        def send(identifier, mode):
            staging = request.with_suffix(".tmp")
            staging.write_text(f"{identifier} {mode}\n", encoding="ascii")
            staging.replace(request)

        send(hide_id, "hide")
        try:
            deadline = time.monotonic() + 0.5
            while time.monotonic() < deadline:
                try:
                    if acknowledged.read_text(encoding="ascii").strip() == str(hide_id):
                        time.sleep(0.05)  # Let the desktop compositor present a frame without her.
                        break
                except OSError:
                    pass
                time.sleep(0.01)
            yield
        finally:
            send(hide_id + 1, "show")

    def find_window(self, query):
        if not isinstance(query, str) or not query.strip() or len(query) > 200:
            raise ValueError("Name the window by part of its title or app name")
        needle = query.strip().lower()
        active = user32.GetForegroundWindow()
        matches = [hwnd for hwnd in top_windows()
                   if needle in window_text(hwnd).lower() or needle in process_name(hwnd).lower()]
        if not matches:
            raise ValueError(f"No open window matches \"{query.strip()}\". Use screen_status to list windows.")
        # Prefer the window the user is working in, then the front-most match.
        return active if active in matches else matches[0]

    def screen_status(self, _confirm, _cancel):
        x, y = cursor_position()
        under = user32.WindowFromPoint(wintypes.POINT(x, y))
        under = user32.GetAncestor(under, 2) if under else None  # GA_ROOT
        left, top, right, bottom = monitor_rect(x, y)
        windows = top_windows()
        listing = []
        for hwnd in windows[:WINDOW_LIMIT]:
            entry = describe(hwnd)
            if user32.IsIconic(hwnd):
                entry["minimized"] = True
            listing.append(entry)
        status = {
            "cursor": {"x": x, "y": y,
                       "on_monitor": {"left": left, "top": top, "width": right - left, "height": bottom - top},
                       "position_on_monitor": cursor_region(x - left, y - top, right - left, bottom - top)},
            "active_window": describe(user32.GetForegroundWindow()),
            "window_under_cursor": None if under is None or is_own(under) else describe(under),
            "open_windows": listing,
        }
        if under is not None and is_own(under):
            status["note"] = "The cursor is over Cissia herself."
        return status

    def screenshot(self, window=None):
        """PNG bytes plus what was captured. With window, captures that window even if it is covered."""
        x, y = cursor_position()
        if window:
            hwnd = self.find_window(window)
            if user32.IsIconic(hwnd):
                raise ValueError(f"\"{window_text(hwnd)}\" is minimized, so there is nothing to see")
            left, top, right, bottom = window_rect(hwnd)
            outer = wintypes.RECT()
            user32.GetWindowRect(hwnd, ctypes.byref(outer))
            screen = user32.GetDC(None)
            try:
                # PrintWindow draws the full window including invisible borders; crop to the visible frame.
                # It draws only that window, so Cissia floating in front of it is never part of the picture.
                full = capture(screen, 0, 0, outer.right - outer.left, outer.bottom - outer.top, window=hwnd)
            finally:
                user32.ReleaseDC(None, screen)
            rgb = full[top - outer.top:bottom - outer.top, left - outer.left:right - outer.left]
            target = describe(hwnd)
        else:
            left, top, right, bottom = monitor_rect(x, y)
            with self.without_cissia():
                screen = user32.GetDC(None)
                try:
                    rgb = capture(screen, left, top, right - left, bottom - top)
                finally:
                    user32.ReleaseDC(None, screen)
            target = {"title": "the whole screen the cursor is on", "app": ""}
        rgb, factor = shrink(np.ascontiguousarray(rgb))
        cursor_inside = left <= x < right and top <= y < bottom
        if cursor_inside:
            mark_cursor(rgb, (x - left) // factor, (y - top) // factor)
        return encode_png(rgb), {"captured": target, "size": [rgb.shape[1], rgb.shape[0]],
                                 "cursor_in_image": cursor_inside}


def cursor_region(x, y, width, height):
    """Plain words for where the cursor is, like "upper right"."""
    vertical = "top" if y < height / 3 else "bottom" if y > height * 2 / 3 else "middle"
    horizontal = "left" if x < width / 3 else "right" if x > width * 2 / 3 else "center"
    return "center" if vertical == "middle" and horizontal == "center" else f"{vertical} {horizontal}".replace("middle ", "")
