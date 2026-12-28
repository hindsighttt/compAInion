"""Let her operate permitted apps in the background.

Two ways in, tried in this order:
1. UI Automation (UIA): read an app's controls and invoke/set/toggle them directly. Needs no focus.
2. Posted window messages (WM_LBUTTON*, WM_CHAR, WM_KEYDOWN) sent to one window handle only. Fallback.

On macOS it is Accessibility and events for one app (mac_input.py), behind the same rules.

The user can permit specific apps or every app. Background control must be enabled in either case.
"""

from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import sys
import threading
import time

from screen_tools import window_text, process_name, top_windows

if sys.platform == "darwin":
    from mac_input import MacInput, user32
else:
    from screen_tools import user32

    user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    user32.ChildWindowFromPointEx.restype = wintypes.HWND
    user32.ChildWindowFromPointEx.argtypes = [wintypes.HWND, wintypes.POINT, wintypes.UINT]
    user32.ScreenToClient.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.POINT)]
    user32.MapVirtualKeyW.argtypes = [wintypes.UINT, wintypes.UINT]
    user32.SetForegroundWindow.argtypes = [wintypes.HWND]
    user32.IsIconic.argtypes = [wintypes.HWND]

WM_KEYDOWN, WM_KEYUP, WM_CHAR = 0x0100, 0x0101, 0x0102
WM_LBUTTONDOWN, WM_LBUTTONUP = 0x0201, 0x0202
MK_LBUTTON = 0x0001
KEYS = {"enter": 0x0D, "tab": 0x09, "escape": 0x1B, "esc": 0x1B, "backspace": 0x08, "delete": 0x2E,
        "space": 0x20, "up": 0x26, "down": 0x28, "left": 0x25, "right": 0x27, "home": 0x24, "end": 0x23,
        "pageup": 0x21, "pagedown": 0x22}
FOCUS_WATCH_SECONDS = 0.25
FOCUS_RETURN_SECONDS = 1.0   # give up after this long: Windows can refuse to hand focus back
BROWSERS = {"chrome.exe", "msedge.exe", "brave.exe"}
MAX_ELEMENTS = 150
MAX_TEXT = 4000

# UIA ids (from UIAutomationClient.h) so the module does not depend on generated constant names.
PATTERN_INVOKE, PATTERN_VALUE, PATTERN_TOGGLE, PATTERN_EXPAND, PATTERN_SELECT_ITEM, PATTERN_SCROLL = (
    10000, 10002, 10015, 10005, 10010, 10004)
CONTROL_NAMES = {50000: "button", 50002: "checkbox", 50003: "combobox", 50004: "edit", 50005: "hyperlink",
                 50006: "image", 50007: "listitem", 50008: "list", 50009: "menu", 50010: "menubar",
                 50011: "menuitem", 50013: "radiobutton", 50015: "slider", 50018: "tab", 50019: "tabitem",
                 50020: "text", 50021: "toolbar", 50023: "tree", 50024: "treeitem", 50025: "custom",
                 50026: "group", 50028: "datagrid", 50029: "dataitem", 50030: "document", 50032: "window",
                 50033: "pane"}

_local = threading.local()


def _uia():
    """One IUIAutomation per thread (COM is per-thread). Imported lazily so the module loads without comtypes."""
    if getattr(_local, "uia", None) is None:
        try:
            import comtypes
            import comtypes.client
        except ImportError as error:
            raise ValueError("Background input needs the comtypes package (pip install comtypes)") from error
        comtypes.client.GetModule("UIAutomationCore.dll")
        from comtypes.gen import UIAutomationClient as client
        _local.client = client
        _local.uia = comtypes.CoCreateInstance(client.CUIAutomation._reg_clsid_, interface=client.IUIAutomation,
                                               clsctx=comtypes.CLSCTX_INPROC_SERVER)
    return _local.uia, _local.client


def guarded_focus(method):
    def wrapper(self, *args, **kwargs):
        with self.keep_focus():
            return method(self, *args, **kwargs)
    wrapper.__name__ = method.__name__
    wrapper.__doc__ = method.__doc__
    return wrapper


class BackgroundInput:
    def __init__(self, apps_file, cursor=None, enabled=None):
        self.apps_file = apps_file      # one allowed program per line, e.g. notepad.exe
        self.any_app_file = apps_file.with_name("background-any-app.txt")
        self.enabled = enabled or (lambda: True)   # the Studio toggle; read on every call
        self.cursor = cursor            # optional AgentCursor; shows where she is acting
        self.snapshot = {}              # control number -> (UIA element, window handle)

    # ---- allowlist ----------------------------------------------------------------------------------
    def allowed_apps(self):
        """Return the allowed process names, or None when every app is allowed."""
        if not self.enabled():
            raise ValueError("Background control is off. The user can turn on \"Let her use apps in the "
                             "background\" in settings.")
        try:
            if self.any_app_file.read_bytes() in (b"on\n", b"on\r\n"):
                return None
        except OSError:
            pass
        try:
            lines = self.apps_file.read_text(encoding="utf-8").splitlines()
        except OSError:
            return set()
        return {line.strip().lower() for line in lines if line.strip() and not line.startswith("#")}

    @staticmethod
    def permitted_windows(allowed):
        for hwnd in top_windows():
            app = process_name(hwnd)
            if app and (allowed is None or app.lower() in allowed):
                yield hwnd, app

    def find_window(self, query):
        if not isinstance(query, str) or not query.strip() or len(query) > 200:
            raise ValueError("Name the window by part of its title or app name")
        allowed = self.allowed_apps()
        if allowed is not None and not allowed:
            raise ValueError("No apps are allowed for background control. The user can add apps under "
                             "\"Let her use apps in the background\" or enable \"Allow every app\".")
        needle = query.strip().lower()
        for hwnd, app in self.permitted_windows(allowed):
            if needle in window_text(hwnd).lower() or needle in app.lower():
                return hwnd
        raise ValueError(f"No open window of a permitted app matches \"{query.strip()}\".")

    def require_allowed(self, hwnd):
        # Rechecked on every action: the window could have been replaced since the snapshot.
        allowed = self.allowed_apps()
        app = process_name(hwnd) if user32.IsWindow(hwnd) else ""
        if not app or (allowed is not None and app.lower() not in allowed):
            raise ValueError("That window is gone or its app is not permitted")

    @contextmanager
    def keep_focus(self):
        """Some apps (Chrome, WinForms) take focus when UI Automation acts on them, even from the background.

        Watch briefly after an action and hand focus straight back to the window the user was in. The real
        cursor is never touched either way. This cannot be made invisible: focus may flip for a few
        milliseconds, so keys typed in that instant could land in the wrong window.
        """
        previous = user32.GetForegroundWindow()
        yield
        if not previous or not user32.IsWindow(previous) or user32.IsIconic(previous):
            return
        started = time.monotonic()
        deadline = started + FOCUS_WATCH_SECONDS
        while time.monotonic() < min(deadline, started + FOCUS_RETURN_SECONDS):
            if user32.GetForegroundWindow() != previous:
                user32.SetForegroundWindow(previous)
                deadline = time.monotonic() + 0.1   # keep watching in case the app grabs it again
            time.sleep(0.01)

    @staticmethod
    def post_key_while_active(hwnd, code):
        """Modern apps (Chrome and others) ignore keys sent to an inactive window, so bring the window forward for
        the key press only. The caller's keep_focus() then hands focus straight back to the user's window."""
        if user32.IsIconic(hwnd):
            raise ValueError("That window is minimized, so keys cannot reach it")
        user32.SetForegroundWindow(hwnd)
        deadline = time.monotonic() + 0.5
        while user32.GetForegroundWindow() != hwnd and time.monotonic() < deadline:
            time.sleep(0.005)
        time.sleep(0.03)    # let the app finish its own focus handling before the key arrives
        scan = user32.MapVirtualKeyW(code, 0)
        user32.PostMessageW(hwnd, WM_KEYDOWN, code, 1 | scan << 16)
        if code == 0x0D:
            user32.PostMessageW(hwnd, WM_CHAR, 0x0D, 1 | scan << 16)
        user32.PostMessageW(hwnd, WM_KEYUP, code, 1 | scan << 16 | 0xC0000000)
        time.sleep(0.05)    # the key must be handled before the window goes back

    # ---- reading ------------------------------------------------------------------------------------
    def list_controls(self, window):
        """Number the visible controls of an allowed window so later calls can target them."""
        hwnd = self.find_window(window)
        uia, client = _uia()
        walker = uia.ControlViewWalker
        found = []

        def visit(element, depth):
            if len(found) >= MAX_ELEMENTS or depth > 14:
                return
            child = walker.GetFirstChildElement(element)
            while child and len(found) < MAX_ELEMENTS:   # comtypes gives a falsy NULL pointer, not None
                try:
                    rect = child.CurrentBoundingRectangle
                    visible = not child.CurrentIsOffscreen and rect.right > rect.left and rect.bottom > rect.top
                    kind = CONTROL_NAMES.get(child.CurrentControlType, "control")
                    name = (child.CurrentName or "").strip()
                    if visible and (name or kind in ("edit", "document", "checkbox", "combobox")):
                        found.append((child, kind, name))
                    visit(child, depth + 1)
                except Exception:   # a control that vanished mid-walk is simply skipped
                    pass
                child = walker.GetNextSiblingElement(child)

        visit(uia.ElementFromHandle(hwnd), 0)
        if process_name(hwnd).lower() in BROWSERS:
            # Chromium exposes a page's controls only after a UI Automation client has connected, and an empty
            # "document" is what it shows until then. Retry a few times until the page has content.
            for _ in range(3):
                if any(kind == "document" and walker.GetFirstChildElement(element)
                       for element, kind, _ in found):
                    break
                time.sleep(1.5)
                found.clear()
                visit(uia.ElementFromHandle(hwnd), 0)
        self.snapshot = {}
        controls = []
        for number, (element, kind, name) in enumerate(found, 1):
            self.snapshot[number] = (element, hwnd)
            try:
                enabled = bool(element.CurrentIsEnabled)
            except Exception:   # the control changed or vanished since the walk
                enabled = False
            entry = {"id": number, "type": kind, "name": name[:120], "enabled": enabled}
            try:
                value = element.GetCurrentPattern(PATTERN_VALUE).QueryInterface(client.IUIAutomationValuePattern)
                entry["value"] = (value.CurrentValue or "")[:200]
            except Exception:
                pass
            controls.append(entry)
        return {"window": window_text(hwnd), "app": process_name(hwnd), "controls": controls,
                "truncated": len(found) >= MAX_ELEMENTS}

    def element(self, control):
        if type(control) is not int or control not in self.snapshot:
            raise ValueError("Unknown control. Call list_controls first and use an id from its latest result.")
        element, hwnd = self.snapshot[control]
        self.require_allowed(hwnd)
        return element, hwnd

    def show_cursor(self, element, label):
        if self.cursor is not None:
            try:
                rect = element.CurrentBoundingRectangle
                self.cursor.move((rect.left + rect.right) // 2, (rect.top + rect.bottom) // 2, label)
            except Exception:
                pass

    # ---- acting -------------------------------------------------------------------------------------
    @guarded_focus
    def click(self, control):
        element, hwnd = self.element(control)
        _, client = _uia()
        self.show_cursor(element, "click")
        for pattern, interface, action in (
                (PATTERN_INVOKE, client.IUIAutomationInvokePattern, lambda p: p.Invoke()),
                (PATTERN_TOGGLE, client.IUIAutomationTogglePattern, lambda p: p.Toggle()),
                (PATTERN_SELECT_ITEM, client.IUIAutomationSelectionItemPattern, lambda p: p.Select()),
                (PATTERN_EXPAND, client.IUIAutomationExpandCollapsePattern, lambda p: p.Expand())):
            try:
                action(element.GetCurrentPattern(pattern).QueryInterface(interface))
                return {"clicked": True, "method": "uia"}
            except Exception:
                continue
        return self.post_click(element, hwnd)

    @staticmethod
    def post_click(element, hwnd):
        """Fallback: send a click straight to the control's window. Works for classic Win32 controls only."""
        rect = element.CurrentBoundingRectangle
        center = ((rect.left + rect.right) // 2, (rect.top + rect.bottom) // 2)
        in_window = wintypes.POINT(*center)
        user32.ScreenToClient(hwnd, ctypes.byref(in_window))
        target = user32.ChildWindowFromPointEx(hwnd, in_window, 0x5) or hwnd  # SKIPINVISIBLE | SKIPDISABLED
        point = wintypes.POINT(*center)
        user32.ScreenToClient(target, ctypes.byref(point))
        lparam = (point.y & 0xFFFF) << 16 | (point.x & 0xFFFF)
        user32.PostMessageW(target, WM_LBUTTONDOWN, MK_LBUTTON, lparam)
        user32.PostMessageW(target, WM_LBUTTONUP, 0, lparam)
        return {"clicked": True, "method": "posted message",
                "note": "Sent as a window message. Modern apps may ignore it."}

    @guarded_focus
    def type_text(self, control, text, replace=True, submit=False):
        if not isinstance(text, str) or not text or len(text) > MAX_TEXT:
            raise ValueError(f"Supply text up to {MAX_TEXT} characters")
        element, hwnd = self.element(control)
        _, client = _uia()
        self.show_cursor(element, "type")
        try:
            value = element.GetCurrentPattern(PATTERN_VALUE).QueryInterface(client.IUIAutomationValuePattern)
            if not value.CurrentIsReadOnly:
                value.SetValue(text if replace else (value.CurrentValue or "") + text)
                if submit:
                    self.post_key_while_active(hwnd, KEYS["enter"])
                return {"typed": len(text), "method": "uia", "submitted": bool(submit)}
        except ValueError:
            raise
        except Exception:
            pass
        target = element.CurrentNativeWindowHandle or hwnd
        for character in text:
            user32.PostMessageW(target, WM_CHAR, ord(character), 1)
        if submit:
            self.post_key_while_active(hwnd, KEYS["enter"])
        return {"typed": len(text), "method": "posted message", "submitted": bool(submit),
                "note": "Sent as window messages. Check with list_controls that it arrived."}

    @guarded_focus
    def press_key(self, window, key):
        """Press one key in the window (a name such as enter/tab/escape, or a single character).

        The window is brought forward for a split second so the app accepts the key, then the user's window gets
        focus back. Only the keystroke message goes to that window; the user's own keyboard is never used.
        """
        hwnd = self.find_window(window)
        name = key.strip().lower() if isinstance(key, str) else ""
        code = KEYS.get(name) or (user32.VkKeyScanW(ord(name)) & 0xFF if len(name) == 1 else 0)
        if not code:
            raise ValueError(f"Unknown key. Use one of: {', '.join(sorted(KEYS))} or a single character.")
        self.post_key_while_active(hwnd, code)
        return {"pressed": name, "method": "posted message while briefly active"}

    @guarded_focus
    def scroll(self, control, amount):
        if type(amount) is not int or not -20 <= amount <= 20 or amount == 0:
            raise ValueError("Scroll by a whole number from -20 to 20 (negative is up)")
        element, _ = self.element(control)
        _, client = _uia()
        self.show_cursor(element, "scroll")
        try:
            pattern = element.GetCurrentPattern(PATTERN_SCROLL).QueryInterface(client.IUIAutomationScrollPattern)
        except Exception as error:
            raise ValueError("That control cannot be scrolled in the background") from error
        # ScrollAmount: LargeDecrement 0, SmallDecrement 1, NoAmount 2, LargeIncrement 3, SmallIncrement 4.
        step = 4 if amount > 0 else 1
        for _ in range(abs(amount)):
            pattern.Scroll(2, step)  # vertical only; horizontal NoAmount
        return {"scrolled": amount, "method": "uia"}


if sys.platform == "darwin":
    class BackgroundInput(MacInput, BackgroundInput):
        """The same rules, with macOS's ways into an app."""
