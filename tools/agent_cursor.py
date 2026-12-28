"""Her click-through marker for pointing and background actions."""

import ctypes
from ctypes import wintypes
from math import cos, tau
from queue import Empty, SimpleQueue
import sys
import threading
import time

import numpy as np

if sys.platform != "darwin":
    from screen_tools import BITMAPINFOHEADER, gdi32, kernel32, user32

CLASS_NAME = "WaifuAI.AgentCursor"
BACKGROUND_SIZE = 44
LINGER_SECONDS = 2.5
POINT_SECONDS = 5.0
PULSE_SECONDS = 1.45
FADE_IN_SECONDS = 0.18
FADE_OUT_SECONDS = 0.36

if sys.platform != "darwin":
    WS_POPUP = 0x80000000
    WS_EX_LAYERED, WS_EX_TRANSPARENT, WS_EX_TOPMOST, WS_EX_TOOLWINDOW, WS_EX_NOACTIVATE = (
        0x80000, 0x20, 0x8, 0x80, 0x08000000)
    WM_DESTROY, WM_TIMER, WM_MARKER = 0x0002, 0x0113, 0x0401
    SWP_NOACTIVATE, SWP_NOMOVE, SWP_NOSIZE, SWP_SHOWWINDOW = 0x10, 0x2, 0x1, 0x40
    HWND_TOPMOST = -1
    LRESULT = ctypes.c_ssize_t
    WNDPROC = ctypes.WINFUNCTYPE(LRESULT, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)

    class BLENDFUNCTION(ctypes.Structure):
        _fields_ = [("operation", wintypes.BYTE), ("flags", wintypes.BYTE),
                    ("opacity", wintypes.BYTE), ("alpha_format", wintypes.BYTE)]

    class WNDCLASS(ctypes.Structure):
        _fields_ = [("style", wintypes.UINT), ("proc", WNDPROC), ("extra", ctypes.c_int), ("window_extra", ctypes.c_int),
                    ("instance", wintypes.HINSTANCE), ("icon", wintypes.HANDLE), ("cursor", wintypes.HANDLE),
                    ("background", wintypes.HBRUSH), ("menu", wintypes.LPCWSTR), ("name", wintypes.LPCWSTR)]

    user32.DefWindowProcW.restype = LRESULT
    user32.DefWindowProcW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    user32.CreateWindowExW.restype = wintypes.HWND
    user32.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
                                       ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                       wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID]
    user32.RegisterClassW.argtypes = [ctypes.POINTER(WNDCLASS)]
    user32.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                    ctypes.c_int, wintypes.UINT]
    user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
    user32.SetTimer.argtypes = [wintypes.HWND, ctypes.c_size_t, wintypes.UINT, ctypes.c_void_p]
    user32.SetTimer.restype = ctypes.c_size_t
    user32.KillTimer.argtypes = [wintypes.HWND, ctypes.c_size_t]
    user32.SetWindowDisplayAffinity.argtypes = [wintypes.HWND, wintypes.DWORD]
    user32.GetDpiForWindow.argtypes = [wintypes.HWND]
    user32.UpdateLayeredWindow.argtypes = [
        wintypes.HWND, wintypes.HDC, ctypes.POINTER(wintypes.POINT), ctypes.POINTER(wintypes.SIZE),
        wintypes.HDC, ctypes.POINTER(wintypes.POINT), wintypes.COLORREF,
        ctypes.POINTER(BLENDFUNCTION), wintypes.DWORD,
    ]
    kernel32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
    kernel32.GetModuleHandleW.restype = wintypes.HMODULE


class MarkerSurface:
    """Top-down premultiplied BGRA picture of the marker. The layered window shows its bitmap."""

    def __init__(self, left, top, width, height, point, scale):
        half_width, half_height = width / 2, height / 2
        if not point:
            half_width = half_height = 16
        elif max(width, height) <= 48 * scale and max(width, height) <= 1.25 * min(width, height):
            half_width = half_height = max(width, height) * 0.71 + 2 * scale
        else:
            half_width += 5 * scale
            half_height += 5 * scale
        radius = min(half_width, half_height) if half_width == half_height else min(10 * scale, half_height)
        self.travel = 17 * scale
        self.stroke = 3 * scale  # half the bright white stroke
        self.glow = 5 * scale
        padding = self.travel + self.stroke + self.glow + 2 if point else 6
        bitmap_width = int(2 * (half_width + padding) + 1)
        bitmap_height = int(2 * (half_height + padding) + 1)
        self.size = wintypes.SIZE(bitmap_width, bitmap_height)
        self.position = wintypes.POINT(left + (width - bitmap_width) // 2, top + (height - bitmap_height) // 2)
        self.point = point

        y, x = np.ogrid[:bitmap_height, :bitmap_width]
        dx = np.abs(x.astype(np.float32) + 0.5 - bitmap_width / 2) - half_width + radius
        dy = np.abs(y.astype(np.float32) + 0.5 - bitmap_height / 2) - half_height + radius
        distance = np.hypot(np.maximum(dx, 0), np.maximum(dy, 0)) + np.minimum(np.maximum(dx, dy), 0) - radius
        # Repaint only the pixels the outline can reach.
        reach = self.stroke + self.glow + 1 if point else 3
        self.indices = np.flatnonzero((distance >= -reach) & (distance <= reach + (self.travel if point else 0)))
        self.distance = distance.ravel()[self.indices]

        self.allocate(bitmap_width, bitmap_height)
        self.pixels.fill(0)

    def allocate(self, bitmap_width, bitmap_height):
        self.dc = gdi32.CreateCompatibleDC(None)
        if not self.dc:
            raise OSError("Could not create the marker drawing context")
        header = BITMAPINFOHEADER(ctypes.sizeof(BITMAPINFOHEADER), bitmap_width, -bitmap_height,
                                  1, 32, 0, 0, 0, 0, 0, 0)
        bits = ctypes.c_void_p()
        self.bitmap = gdi32.CreateDIBSection(self.dc, ctypes.byref(header), 0, ctypes.byref(bits), None, 0)
        if not self.bitmap:
            gdi32.DeleteDC(self.dc)
            raise OSError("Could not create the marker bitmap")
        self.previous = gdi32.SelectObject(self.dc, self.bitmap)
        self.pixels = np.ctypeslib.as_array(ctypes.cast(bits, ctypes.POINTER(ctypes.c_uint8)),
                                            (bitmap_width * bitmap_height, 4))

    def draw(self, hwnd, elapsed):
        opacity = 255
        if self.point:
            fade = max(0, min(1, elapsed / FADE_IN_SECONDS, (POINT_SECONDS - elapsed) / FADE_OUT_SECONDS))
            opacity = round(255 * fade * fade * (3 - 2 * fade))
            spread = self.travel * (1 - cos(tau * elapsed / PULSE_SECONDS)) / 2
            edge = np.abs(self.distance - spread) - self.stroke
            core = np.clip(0.5 - edge, 0, 1)
            glow = 0.28 * np.clip(1 - np.maximum(edge, 0) / self.glow, 0, 1) ** 2
            alpha = np.rint(255 * np.maximum(core, glow)).astype(np.uint8)
            self.pixels[self.indices] = alpha[:, None]
        else:
            distance = np.abs(self.distance)
            alpha = np.clip(2.5 - distance, 0, 1)
            tint = np.clip(distance - 0.5, 0, 1)
            color = np.array([122, 60, 230, 255]) + tint[:, None] * np.array([133, 195, 25, 0])
            self.pixels[self.indices] = np.rint(color * alpha[:, None]).astype(np.uint8)
        return self.present(hwnd, opacity)

    def present(self, hwnd, opacity):
        return bool(user32.UpdateLayeredWindow(hwnd, None, ctypes.byref(self.position), ctypes.byref(self.size),
                                              self.dc, ctypes.byref(wintypes.POINT()), 0,
                                              ctypes.byref(BLENDFUNCTION(0, 0, opacity, 1)), 2))

    def close(self):
        gdi32.SelectObject(self.dc, self.previous)
        gdi32.DeleteObject(self.bitmap)
        gdi32.DeleteDC(self.dc)


if sys.platform == "darwin":
    from mac_cursor import AgentCursor
else:
    class AgentCursor:
        """Marshal marker updates onto the Win32 window's message-loop thread."""

        def __init__(self):
            self.hwnd = None
            self.ready = threading.Event()
            self.commands = SimpleQueue()
            self.excluded_from_capture = False
            self.thread = threading.Thread(target=self.run, name="agent-cursor", daemon=True)
            self.thread.start()
            self.ready.wait(2)

        def run(self):
            surface = None
            started = expires = 0.0

            def hide(hwnd):
                nonlocal surface
                user32.KillTimer(hwnd, 1)
                if user32.IsWindowVisible(hwnd):
                    user32.ShowWindow(hwnd, 0)
                    ctypes.windll.dwmapi.DwmFlush()
                if surface:
                    surface.close()
                    surface = None

            def show(hwnd, box, point):
                nonlocal surface, started, expires
                if surface:
                    surface.close()
                    surface = None
                left, top, right, bottom = box
                # Move the marker to the target display before asking Windows for its scale.
                user32.SetWindowPos(hwnd, HWND_TOPMOST, left, top, 1, 1, SWP_NOACTIVATE)
                scale = max(1, user32.GetDpiForWindow(hwnd) / 96)
                try:
                    surface = MarkerSurface(left, top, right - left, bottom - top, point, scale)
                except (OSError, MemoryError):
                    hide(hwnd)
                    return False
                started = time.monotonic()
                expires = started + (POINT_SECONDS if point else LINGER_SECONDS)
                if (not surface.draw(hwnd, 0)
                        or not user32.SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                                   SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW)
                        or not user32.SetTimer(hwnd, 1, 30 if point else 80, None)):
                    hide(hwnd)
                    return False
                return bool(user32.IsWindowVisible(hwnd))

            def proc(hwnd, message, wparam, lparam):
                if message == WM_MARKER:
                    while True:
                        try:
                            box, point, result = self.commands.get_nowait()
                        except Empty:
                            break
                        if result and result[0].is_set():
                            continue
                        if box is None:
                            hide(hwnd)
                            shown = True
                        else:
                            shown = show(hwnd, box, point)
                        if result:
                            result.append(shown)
                            result[0].set()
                    return 0
                if message == WM_TIMER:
                    now = time.monotonic()
                    if now >= expires or (surface and surface.point and not surface.draw(hwnd, now - started)):
                        hide(hwnd)
                    return 0
                if message == WM_DESTROY:
                    hide(hwnd)
                    user32.PostQuitMessage(0)
                    return 0
                return user32.DefWindowProcW(hwnd, message, wparam, lparam)

            self.proc = WNDPROC(proc)
            instance = kernel32.GetModuleHandleW(None)
            wc = WNDCLASS(0, self.proc, 0, 0, instance, None, None, None, None, CLASS_NAME)
            user32.RegisterClassW(ctypes.byref(wc))
            self.hwnd = user32.CreateWindowExW(
                WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                CLASS_NAME, "compAInion pointer", WS_POPUP, 0, 0, 1, 1, None, None, instance, None)
            if self.hwnd:
                self.excluded_from_capture = bool(user32.SetWindowDisplayAffinity(self.hwnd, 0x11))
            self.ready.set()
            if not self.hwnd:
                return
            message = wintypes.MSG()
            while user32.GetMessageW(ctypes.byref(message), None, 0, 0) > 0:
                user32.TranslateMessage(ctypes.byref(message))
                user32.DispatchMessageW(ctypes.byref(message))

        def move(self, x, y, _label=""):
            left, top = x - BACKGROUND_SIZE // 2, y - BACKGROUND_SIZE // 2
            self.submit((left, top, left + BACKGROUND_SIZE, top + BACKGROUND_SIZE), point=False, wait=False)

        def highlight(self, box):
            return self.submit(box, point=True, wait=True)

        def hide(self):
            return self.submit(None, point=False, wait=True)

        def submit(self, box, point, wait):
            if not self.hwnd:
                return False
            result = [threading.Event()] if wait else None
            self.commands.put((box, point, result))
            if not user32.PostMessageW(self.hwnd, WM_MARKER, 0, 0):
                if result:
                    result[0].set()
                return False
            if not result:
                return True
            if not result[0].wait(1):
                result[0].set()
                return False
            return result[1]
