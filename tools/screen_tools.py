"""Let her know what is on the user's screen: cursor position, open windows, and screenshots.

Everything here is local work with Windows, or with macOS through mac_screen.py. Nothing is sent anywhere by this
module; a vision model that describes the screenshots is plugged in separately.
"""

from contextlib import contextmanager
import ctypes
from ctypes import wintypes
from dataclasses import dataclass
import struct
import sys
import time
import zlib

import numpy as np

from common import DEFAULT_CHARACTER, replace_file

# Ordinary desktop captures exclude compAInion's windows. Explicit Studio captures are window-only.
OWN_WINDOW_CLASSES = {"WaifuAI.DesktopOverlay", "WaifuAI.MicrophoneOverlay", "WaifuAI.AgentCursor"}
OWN_TITLES = ("compAInion Studio", "compAInion Live", "compAInion Microphone")
VIEWER_CLASSES = OWN_WINDOW_CLASSES - {"WaifuAI.AgentCursor"}
STUDIO_WINDOW_NAMES = {"compainion studio", "compainion"}
MAX_IMAGE_SIDE = 1600
WINDOW_LIMIT = 30
# The second, closer look at something she points to: at least this much of the screenshot, with room around the target.
ZOOM_WIDTH, ZOOM_HEIGHT, ZOOM_ROOM = 480, 270, 80

if sys.platform == "darwin":
    from mac_screen import (cloaked, cursor_position, desktop_pixels, foreground_window, is_own, monitor_of, monitor_rect, own_windows,
                            process_name, studio_windows, top_windows, window_at, window_class, window_minimized,
                            window_pixels, window_rect, window_text, window_visible)
    user32 = None
else:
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
    user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
    user32.IsWindowVisible.argtypes = [wintypes.HWND]
    user32.IsIconic.argtypes = [wintypes.HWND]
    user32.WindowFromPoint.argtypes = [wintypes.POINT]
    user32.MonitorFromPoint.argtypes = [wintypes.POINT, wintypes.DWORD]
    user32.MonitorFromRect.argtypes = [ctypes.POINTER(wintypes.RECT), wintypes.DWORD]
    user32.GetMonitorInfoW.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    user32.GetForegroundWindow.restype = wintypes.HWND
    user32.WindowFromPoint.restype = wintypes.HWND
    user32.GetAncestor.restype = wintypes.HWND
    user32.MonitorFromPoint.restype = wintypes.HANDLE
    user32.MonitorFromRect.restype = wintypes.HANDLE
    user32.GetDC.restype = wintypes.HDC
    gdi32.CreateCompatibleDC.restype = wintypes.HDC
    gdi32.CreateDIBSection.restype = wintypes.HBITMAP
    gdi32.SelectObject.restype = wintypes.HGDIOBJ
    kernel32.OpenProcess.restype = wintypes.HANDLE
    dwmapi.DwmGetWindowAttribute.argtypes = [wintypes.HWND, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD]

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
        """compAInion's visible windows (Studio, Live overlay), which show her."""
        found = []

        @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
        def visit(hwnd, _):
            if user32.IsWindowVisible(hwnd) and (window_class(hwnd) in VIEWER_CLASSES
                                                 or window_text(hwnd).startswith(OWN_TITLES)):
                found.append(hwnd)
            return True

        user32.EnumWindows(visit, 0)
        return found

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
        if not user32.GetMonitorInfoW(monitor, ctypes.byref(info)):
            raise ValueError("Windows could not identify the display")
        r = info.rcMonitor
        return r.left, r.top, r.right, r.bottom

    def desktop_pixels(left, top, right, bottom):
        screen = user32.GetDC(None)
        if not screen:
            raise ValueError(f"Windows would not let {DEFAULT_CHARACTER['name']} read the desktop")
        try:
            return capture(screen, left, top, right - left, bottom - top)
        finally:
            user32.ReleaseDC(None, screen)

    def window_pixels(hwnd, bounds):
        left, top, right, bottom = bounds
        outer = wintypes.RECT()
        if not user32.GetWindowRect(hwnd, ctypes.byref(outer)):
            raise ValueError("Windows could not read that window's bounds")
        screen = user32.GetDC(None)
        if not screen:
            raise ValueError(f"Windows would not let {DEFAULT_CHARACTER['name']} read the window")
        try:
            # PrintWindow renders only the requested window. Crop off its invisible resize borders.
            full = capture(screen, 0, 0, outer.right - outer.left, outer.bottom - outer.top, window=hwnd)
        finally:
            user32.ReleaseDC(None, screen)
        rgb = full[top - outer.top:bottom - outer.top, left - outer.left:right - outer.left]
        if rgb.shape[:2] != (bottom - top, right - left) or not rgb.size:
            raise ValueError("The window changed during capture. Ask me to look again.")
        return rgb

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

    def foreground_window():
        return user32.GetForegroundWindow()

    def window_at(x, y):
        """The top-level window at this point, or None."""
        under = user32.WindowFromPoint(wintypes.POINT(x, y))
        return user32.GetAncestor(under, 2) if under else None  # GA_ROOT

    def window_minimized(hwnd):
        return bool(user32.IsIconic(hwnd))

    def window_visible(hwnd):
        return bool(user32.IsWindowVisible(hwnd))

    def studio_windows():
        return [hwnd for hwnd in own_windows()
                if window_text(hwnd).startswith("compAInion Studio") and not cloaked(hwnd)]

    def monitor_of(bounds):
        """The display with most of this rectangle, or None when it is on none."""
        rect = wintypes.RECT(*bounds)
        # MONITOR_DEFAULTTONULL chooses the monitor with the largest intersection.
        monitor = user32.MonitorFromRect(ctypes.byref(rect), 0)
        if not monitor:
            return None
        info = MONITORINFO()
        info.cbSize = ctypes.sizeof(info)
        if not user32.GetMonitorInfoW(monitor, ctypes.byref(info)):
            raise ValueError("Windows could not identify the display")
        r = info.rcMonitor
        return r.left, r.top, r.right, r.bottom


def describe(hwnd):
    if not hwnd:
        return None
    return {"title": window_text(hwnd)[:200], "app": process_name(hwnd)}


def shrink(rgb, factor=None):
    """Average whole blocks of pixels down to at most MAX_IMAGE_SIDE, keeping text as legible as possible."""
    if factor is None:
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


@dataclass(frozen=True)
class PointingFrame:
    monitor: tuple[int, int, int, int] | None  # None for a Studio-only window image
    rgb: np.ndarray
    factor: int
    window: int | None
    window_bounds: tuple[int, int, int, int] | None

    def check_box(self, box):
        height, width = self.rgb.shape[:2]
        if not isinstance(box, list) or len(box) != 4 or any(type(value) is not int for value in box):
            raise ValueError("The vision model did not return a valid highlight rectangle")
        x1, y1, x2, y2 = box
        if not (0 <= x1 < x2 <= width and 0 <= y1 < y2 <= height):
            raise ValueError("The highlight rectangle is outside the screenshot")

    def zoom(self, box):
        """The part of the screenshot around box, enlarged. Returns the pixels, their left and top, and the scale.

        The vision model can misplace a box by dozens of pixels in a whole screenshot, mostly vertically and most
        often on wide screens. It is accurate in a small, enlarged part.
        """
        self.check_box(box)
        x1, y1, x2, y2 = box
        height, width = self.rgb.shape[:2]
        zoom_width = min(width, max(ZOOM_WIDTH, x2 - x1 + 2 * ZOOM_ROOM))
        zoom_height = min(height, max(ZOOM_HEIGHT, y2 - y1 + 2 * ZOOM_ROOM))
        left = max(0, min(width - zoom_width, (x1 + x2 - zoom_width) // 2))
        top = max(0, min(height - zoom_height, (y1 + y2 - zoom_height) // 2))
        scale = 2 if 2 * max(zoom_width, zoom_height) <= MAX_IMAGE_SIDE else 1
        part = self.rgb[top:top + zoom_height, left:left + zoom_width]
        return np.ascontiguousarray(part.repeat(scale, axis=0).repeat(scale, axis=1)), left, top, scale

    def desktop_box(self, box):
        self.check_box(box)
        x1, y1, x2, y2 = box
        left, top, _, _ = self.monitor or self.window_bounds
        return (left + x1 * self.factor, top + y1 * self.factor,
                left + x2 * self.factor, top + y2 * self.factor)

    def unchanged(self, box, desktop_box):
        left, top, right, bottom = desktop_box
        x, y = (left + right) // 2, (top + bottom) // 2
        if self.monitor is not None and monitor_rect(x, y) != self.monitor:
            return False
        if self.window:
            if not window_visible(self.window) or window_minimized(self.window):
                return False
            if window_rect(self.window) != self.window_bounds:
                return False
            if user32 is None:
                if self.window != window_at(x, y):
                    return False
            else:
                under = user32.WindowFromPoint(wintypes.POINT(x, y))
                if self.window not in (user32.GetAncestor(under, 2), user32.GetAncestor(under, 3)):
                    return False
        x1, y1, x2, y2 = box
        current, _ = shrink(desktop_pixels(left, top, right, bottom), self.factor)
        previous = self.rgb[y1:y2, x1:x2]
        difference = np.max(np.abs(current.astype(np.int16) - previous), axis=2)
        # Ignore minor changes such as a blinking caret. Compare only the target's pixels.
        return np.mean(difference > 30) <= 0.06


class ScreenTools:
    def __init__(self, control_directory=None):
        # The viewer watches this folder; it hides compAInion's windows from captures on request.
        self.control_directory = control_directory

    @contextmanager
    def without_her(self):
        """Ask compAInion to keep its own windows out of the picture while a screenshot is taken.

        The viewer applies the request within a frame or two and confirms it. Without a running viewer
        (or a confirmation within half a second), the screenshot is taken anyway.
        """
        if self.control_directory is None or not own_windows():
            yield
            return
        request = self.control_directory / "capture-request.txt"
        acknowledged = self.control_directory / "capture-ack.txt"
        hide_id = time.time_ns()

        def send(identifier, mode):
            replace_file(request, f"{identifier} {mode}\n")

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
        active = foreground_window()
        if needle in STUDIO_WINDOW_NAMES:
            studios = studio_windows()
            if not studios:
                raise ValueError("Open compAInion Studio so I can see its controls.")
            if active in studios:
                return active
            return next((hwnd for hwnd in studios if not window_minimized(hwnd)), studios[0])
        matches = [hwnd for hwnd in top_windows()
                   if needle in window_text(hwnd).lower() or needle in process_name(hwnd).lower()]
        if not matches:
            raise ValueError(f"No open window matches \"{query.strip()}\". Use screen_status to list windows.")
        # Prefer the window the user is working in, then the front-most match.
        return active if active in matches else matches[0]

    def screen_status(self, _confirm, _cancel):
        x, y = cursor_position()
        under = window_at(x, y)
        left, top, right, bottom = monitor_rect(x, y)
        windows = top_windows()
        listing = []
        for hwnd in windows[:WINDOW_LIMIT]:
            entry = describe(hwnd)
            if window_minimized(hwnd):
                entry["minimized"] = True
            listing.append(entry)
        status = {
            "cursor": {"x": x, "y": y,
                       "on_monitor": {"left": left, "top": top, "width": right - left, "height": bottom - top},
                       "position_on_monitor": cursor_region(x - left, y - top, right - left, bottom - top)},
            "active_window": describe(foreground_window()),
            "window_under_cursor": None if under is None or is_own(under) else describe(under),
            "open_windows": listing,
        }
        if under is not None and is_own(under):
            status["note"] = f"The cursor is over {DEFAULT_CHARACTER['name']} herself."
        if sys.platform == "darwin":
            from mac_screen import SCREEN_PERMISSION, screen_access
            if not screen_access():
                status["note"] = " ".join(filter(None, (status.get("note"), "Window titles are missing.", SCREEN_PERMISSION)))
        return status

    def screenshot(self, window=None):
        """PNG bytes plus what was captured. With window, captures that window even if it is covered."""
        x, y = cursor_position()
        if window:
            hwnd = self.find_window(window)
            if window_minimized(hwnd):
                raise ValueError(f"\"{window_text(hwnd)}\" is minimized, so there is nothing to see")
            left, top, right, bottom = bounds = window_rect(hwnd)
            rgb = window_pixels(hwnd, bounds)
            target = describe(hwnd)
        else:
            left, top, right, bottom = monitor_rect(x, y)
            with self.without_her():
                rgb = desktop_pixels(left, top, right, bottom)
            target = {"title": "the whole screen the cursor is on", "app": ""}
        rgb, factor = shrink(np.ascontiguousarray(rgb))
        cursor_inside = left <= x < right and top <= y < bottom
        if cursor_inside:
            mark_cursor(rgb, (x - left) // factor, (y - top) // factor)
        return encode_png(rgb), {"captured": target, "size": [rgb.shape[1], rgb.shape[0]],
                                 "cursor_in_image": cursor_inside}

    def pointing_frame(self, window=None):
        hwnd = self.find_window(window) if window else None
        bounds = None
        if hwnd:
            if window_minimized(hwnd):
                raise ValueError(f"Restore {window_text(hwnd)} so I can see what to highlight")
            bounds = window_rect(hwnd)
            if window.strip().lower() in STUDIO_WINDOW_NAMES:
                rgb, factor = shrink(np.ascontiguousarray(window_pixels(hwnd, bounds)))
                return PointingFrame(None, rgb, factor, hwnd, bounds), describe(hwnd)
            display = monitor_of(bounds)
            if not display:
                raise ValueError("That window is outside the visible desktop")
        else:
            display = monitor_rect(*cursor_position())
        with self.without_her():
            rgb, factor = shrink(np.ascontiguousarray(desktop_pixels(*display)))
        return PointingFrame(display, rgb, factor, hwnd, bounds), describe(hwnd)


def cursor_region(x, y, width, height):
    """Plain words for where the cursor is, like "upper right"."""
    vertical = "top" if y < height / 3 else "bottom" if y > height * 2 / 3 else "middle"
    horizontal = "left" if x < width / 3 else "right" if x > width * 2 / 3 else "center"
    return "center" if vertical == "middle" and horizontal == "center" else f"{vertical} {horizontal}".replace("middle ", "")
