"""Cissia's own pointer: a small click-through ring drawn where she is acting.

It is only a picture. It never moves the real cursor and never takes clicks or focus, so the user keeps
working normally. It fades after a moment of inactivity.
"""

import ctypes
from ctypes import wintypes
import threading
import time

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
kernel32 = ctypes.windll.kernel32

CLASS_NAME = "WaifuAI.AgentCursor"   # also listed in screen_tools.OWN_WINDOW_CLASSES so she never sees it
SIZE = 44
KEY = 0x00FF00FF                     # magenta is the transparent color key (COLORREF 0x00BBGGRR)
LINGER_SECONDS = 2.5

WS_POPUP = 0x80000000
WS_EX_LAYERED, WS_EX_TRANSPARENT, WS_EX_TOPMOST, WS_EX_TOOLWINDOW, WS_EX_NOACTIVATE = (
    0x80000, 0x20, 0x8, 0x80, 0x08000000)
WM_PAINT, WM_DESTROY, WM_USER = 0x000F, 0x0002, 0x0400
WM_MOVE_CURSOR, WM_HIDE_CURSOR = WM_USER + 1, WM_USER + 2
LWA_COLORKEY = 0x1
SWP_NOACTIVATE, SWP_NOSIZE, SWP_SHOWWINDOW = 0x10, 0x1, 0x40
HWND_TOPMOST = -1
LRESULT = ctypes.c_ssize_t
WNDPROC = ctypes.WINFUNCTYPE(LRESULT, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)

user32.DefWindowProcW.restype = LRESULT
user32.DefWindowProcW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.CreateWindowExW.restype = wintypes.HWND
user32.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
                                   ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                   wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID]
user32.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                ctypes.c_int, wintypes.UINT]
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.BeginPaint.argtypes = [wintypes.HWND, ctypes.c_void_p]
user32.BeginPaint.restype = wintypes.HDC
user32.EndPaint.argtypes = [wintypes.HWND, ctypes.c_void_p]
user32.SetLayeredWindowAttributes.argtypes = [wintypes.HWND, wintypes.COLORREF, ctypes.c_ubyte, wintypes.DWORD]
user32.FillRect.argtypes = [wintypes.HDC, ctypes.POINTER(wintypes.RECT), wintypes.HBRUSH]
gdi32.CreateSolidBrush.restype = wintypes.HBRUSH
gdi32.CreatePen.restype = wintypes.HANDLE
gdi32.SelectObject.argtypes = [wintypes.HDC, wintypes.HANDLE]
gdi32.SelectObject.restype = wintypes.HANDLE
gdi32.Ellipse.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int]
gdi32.DeleteObject.argtypes = [wintypes.HANDLE]
gdi32.GetStockObject.restype = wintypes.HANDLE


class PAINTSTRUCT(ctypes.Structure):
    _fields_ = [("hdc", wintypes.HDC), ("erase", wintypes.BOOL), ("rect", wintypes.RECT),
                ("restore", wintypes.BOOL), ("update", wintypes.BOOL), ("reserved", ctypes.c_byte * 32)]


class WNDCLASS(ctypes.Structure):
    _fields_ = [("style", wintypes.UINT), ("proc", WNDPROC), ("extra", ctypes.c_int), ("window_extra", ctypes.c_int),
                ("instance", wintypes.HINSTANCE), ("icon", wintypes.HANDLE), ("cursor", wintypes.HANDLE),
                ("background", wintypes.HBRUSH), ("menu", wintypes.LPCWSTR), ("name", wintypes.LPCWSTR)]


class AgentCursor:
    """Runs its own message-loop thread. move() is safe to call from any thread."""

    def __init__(self):
        self.hwnd = None
        self.ready = threading.Event()
        self.last_move = 0.0
        self.thread = threading.Thread(target=self.run, name="agent-cursor", daemon=True)
        self.thread.start()
        self.ready.wait(2)

    def run(self):
        def proc(hwnd, message, wparam, lparam):
            if message == WM_PAINT:
                paint = PAINTSTRUCT()
                hdc = user32.BeginPaint(hwnd, ctypes.byref(paint))
                background = gdi32.CreateSolidBrush(KEY)
                user32.FillRect(hdc, ctypes.byref(wintypes.RECT(0, 0, SIZE, SIZE)), background)
                gdi32.DeleteObject(background)
                for inset, color in ((3, 0x00FFFFFF), (5, 0x007A3CE6)):   # white edge, then a pink ring
                    pen = gdi32.CreatePen(0, 3, color)
                    old_pen = gdi32.SelectObject(hdc, pen)
                    old_brush = gdi32.SelectObject(hdc, gdi32.GetStockObject(5))  # NULL_BRUSH
                    gdi32.Ellipse(hdc, inset, inset, SIZE - inset, SIZE - inset)
                    gdi32.SelectObject(hdc, old_brush)
                    gdi32.SelectObject(hdc, old_pen)
                    gdi32.DeleteObject(pen)
                user32.EndPaint(hwnd, ctypes.byref(paint))
                return 0
            if message == WM_MOVE_CURSOR:
                user32.SetWindowPos(hwnd, HWND_TOPMOST, wparam_x(wparam), wparam_y(wparam), 0, 0,
                                    SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW)
                user32.InvalidateRect(hwnd, None, True)
                return 0
            if message == WM_HIDE_CURSOR:
                user32.ShowWindow(hwnd, 0)
                return 0
            if message == WM_DESTROY:
                user32.PostQuitMessage(0)
                return 0
            return user32.DefWindowProcW(hwnd, message, wparam, lparam)

        def wparam_x(value):
            return ctypes.c_int(value & 0xFFFFFFFF).value - SIZE // 2

        def wparam_y(value):
            return ctypes.c_int((value >> 32) & 0xFFFFFFFF).value - SIZE // 2

        self.proc = WNDPROC(proc)  # keep a reference so it is not garbage collected
        instance = kernel32.GetModuleHandleW(None)
        wc = WNDCLASS(0, self.proc, 0, 0, instance, None, None, None, None, CLASS_NAME)
        user32.RegisterClassW(ctypes.byref(wc))
        self.hwnd = user32.CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            CLASS_NAME, "Cissia pointer", WS_POPUP, 0, 0, SIZE, SIZE, None, None, instance, None)
        user32.SetLayeredWindowAttributes(self.hwnd, KEY, 255, LWA_COLORKEY)
        self.ready.set()
        message = wintypes.MSG()
        while user32.GetMessageW(ctypes.byref(message), None, 0, 0) > 0:
            user32.TranslateMessage(ctypes.byref(message))
            user32.DispatchMessageW(ctypes.byref(message))

    def move(self, x, y, _label=""):
        """Show her pointer at screen position (x, y). Hides itself shortly after the last move."""
        if not self.hwnd:
            return
        # Both coordinates fit in WPARAM (x in the low half, y in the high half).
        packed = (x & 0xFFFFFFFF) | ((y & 0xFFFFFFFF) << 32)
        user32.PostMessageW(self.hwnd, WM_MOVE_CURSOR, packed, 0)
        self.last_move = time.monotonic()
        stamp = self.last_move

        def hide_later():
            time.sleep(LINGER_SECONDS)
            if self.last_move == stamp and self.hwnd:
                user32.PostMessageW(self.hwnd, WM_HIDE_CURSOR, 0, 0)

        threading.Thread(target=hide_later, daemon=True).start()
