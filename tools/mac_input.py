"""How background_input.py operates apps on macOS, in the same order as on Windows:

1. Accessibility: read an app's controls and press, set or select them directly. Needs no focus.
2. Mouse and keyboard events sent to that one app (CGEventPostToPid). Fallback.

Neither moves the user's cursor or uses their keyboard.
"""

import time

import AppKit
import ApplicationServices as AX
import Quartz

from mac_screen import (accessibility, ax_value, ax_window, bounds_of, foreground_window, process_id, process_name,
                        screen_scale, window_info, window_minimized, window_rect, window_text, window_visible)

ACCESSIBILITY_PERMISSION = ("macOS doesn't let compAInion use other apps yet. The user can turn it on in System Settings, "
                            "Privacy & Security, Accessibility.")
KEYS = {"enter": 36, "tab": 48, "escape": 53, "esc": 53, "backspace": 51, "delete": 117, "space": 49, "up": 126,
        "down": 125, "left": 123, "right": 124, "home": 115, "end": 119, "pageup": 116, "pagedown": 121}
# The same words for controls as on Windows.
CONTROL_NAMES = {"AXButton": "button", "AXCheckBox": "checkbox", "AXComboBox": "combobox", "AXPopUpButton": "combobox",
                 "AXTextField": "edit", "AXTextArea": "edit", "AXSearchField": "edit", "AXLink": "hyperlink",
                 "AXImage": "image", "AXList": "list", "AXMenu": "menu", "AXMenuBar": "menubar", "AXMenuItem": "menuitem",
                 "AXMenuButton": "button", "AXRadioButton": "radiobutton", "AXSlider": "slider", "AXTabGroup": "tab",
                 "AXStaticText": "text", "AXHeading": "text", "AXToolbar": "toolbar", "AXOutline": "tree", "AXTable": "datagrid",
                 "AXRow": "dataitem", "AXCell": "dataitem", "AXGroup": "group", "AXWebArea": "document", "AXWindow": "window",
                 "AXScrollArea": "pane", "AXSplitGroup": "pane", "AXDisclosureTriangle": "button"}
VALUE_KINDS = {"edit", "combobox", "slider", "checkbox", "radiobutton"}
BROWSERS = {"google chrome", "microsoft edge", "brave browser", "arc", "chromium"}
MAX_DEPTH = 40       # Web pages are nested deeper here than Windows shows them.
MAX_VISITED = 4000   # A page can have any number of controls without a name.
SCROLL_POINTS = 40   # One step.


def require_accessibility():
    if not accessibility():
        raise ValueError(ACCESSIBILITY_PERMISSION)


def set_value(element, name, value):
    return AX.AXUIElementSetAttributeValue(element, name, value) == 0


def settable(element, name):
    error, answer = AX.AXUIElementIsAttributeSettable(element, name, None)
    return error == 0 and bool(answer)


def perform(element, *actions):
    """Do the first of these the control offers. Returns whether it did."""
    error, offered = AX.AXUIElementCopyActionNames(element, None)
    for action in actions:
        if error == 0 and offered and action in offered:
            return AX.AXUIElementPerformAction(element, action) == 0
    return False


def app_element(window):
    app = AX.AXUIElementCreateApplication(process_id(window))
    AX.AXUIElementSetMessagingTimeout(app, 2.0)  # An app that hangs must not take her with it.
    return app


class Desktop:
    """The few things background_input.py asks Windows itself for."""

    GetForegroundWindow = staticmethod(foreground_window)
    IsWindow = staticmethod(window_visible)
    IsIconic = staticmethod(window_minimized)

    @staticmethod
    def SetForegroundWindow(window):
        element = ax_window(window)
        if element is None:
            return False
        AX.AXUIElementPerformAction(element, "AXRaise")
        # An app in the background may not activate another one, but Accessibility may put it in front.
        return set_value(app_element(window), "AXFrontmost", True)


user32 = Desktop()


class Control:
    """A control as background_input.py and desktop_agent.py know it."""

    def __init__(self, element):
        self.element = element
        self.role = str(ax_value(element, "AXRole") or "")
        self.secret = ax_value(element, "AXSubrole") == "AXSecureTextField"
        self.kind = CONTROL_NAMES.get(self.role, "control")
        if self.kind == "radiobutton" and ax_value(element, "AXSubrole") == "AXTabButton":
            self.kind = "tabitem"

    @property
    def CurrentName(self):
        for name in ("AXTitle", "AXDescription"):
            if text := str(ax_value(self.element, name) or "").strip():
                return text
        label = ax_value(self.element, "AXTitleUIElement")
        if label is not None and (text := str(ax_value(label, "AXValue") or ax_value(label, "AXTitle") or "").strip()):
            return text
        if self.kind == "text" and (text := str(ax_value(self.element, "AXValue") or "").strip()):
            return text
        for name in ("AXPlaceholderValue", "AXHelp"):
            if text := str(ax_value(self.element, name) or "").strip():
                return text
        return ""

    def bounds(self):
        """Left, top, right and bottom in points, or None without a place on the screen."""
        position, size = ax_value(self.element, "AXPosition"), ax_value(self.element, "AXSize")
        if position is None or size is None:
            return None
        found, point = AX.AXValueGetValue(position, AX.kAXValueCGPointType, None)
        measured, extent = AX.AXValueGetValue(size, AX.kAXValueCGSizeType, None)
        if not found or not measured or extent.width <= 0 or extent.height <= 0:
            return None
        return point.x, point.y, point.x + extent.width, point.y + extent.height

    def center(self):
        bounds = self.bounds()
        if bounds is None:
            raise ValueError("That control is no longer on the screen")
        return (bounds[0] + bounds[2]) / 2, (bounds[1] + bounds[3]) / 2

    def value(self):
        """What it holds as text, or None when that isn't something to read."""
        if self.kind not in VALUE_KINDS or self.secret:
            return None
        value = ax_value(self.element, "AXValue")
        return None if value is None else str(value)


class MacInput:
    """BackgroundInput's ways into an app. The rest, such as which apps are allowed, is shared with Windows."""

    def allowed_apps(self):
        apps = super().allowed_apps()
        return apps and {app.removesuffix(".app") for app in apps}  # As Finder may show them.

    @staticmethod
    def permitted_windows(allowed):
        require_accessibility()
        from background_input import BackgroundInput
        yield from super(MacInput, BackgroundInput).permitted_windows(allowed)

    def require_allowed(self, window):
        require_accessibility()
        super().require_allowed(window)

    @staticmethod
    def prepare_window(window):
        """Keys go to an app's own active window, so make this that one, without bringing the app forward."""
        if window_minimized(window):
            raise ValueError("That window is minimized, so keys cannot reach it")
        element, app = ax_window(window), app_element(window)
        if element is None:
            raise ValueError("That window is gone or its app is not permitted")
        if ax_value(app, "AXFocusedWindow") == element:
            return
        set_value(element, "AXMain", True)
        deadline = time.monotonic() + 0.5
        while time.monotonic() < deadline:
            if ax_value(app, "AXFocusedWindow") == element:
                return
            time.sleep(0.02)
        raise ValueError("Another window of that app is active, so the key would go to the wrong one")

    @staticmethod
    def post_key_while_active(window, code, character=None):
        """The name is from Windows, where the window has to come forward for this. Here it stays where it is."""
        MacInput.prepare_window(window)
        for down in (True, False):
            event = Quartz.CGEventCreateKeyboardEvent(None, code, down)
            Quartz.CGEventSetFlags(event, 0)  # Not with a modifier the user happens to hold.
            if character:
                Quartz.CGEventKeyboardSetUnicodeString(event, len(character), character)
            Quartz.CGEventPostToPid(process_id(window), event)
        time.sleep(0.05)

    # ---- reading ------------------------------------------------------------------------------------
    def list_controls(self, window):
        """Number the visible controls of an allowed window so later calls can target them."""
        from background_input import MAX_ELEMENTS

        handle = self.find_window(window)
        root = ax_window(handle)
        if root is None:
            raise ValueError("That window doesn't let other apps read its controls")
        app = process_name(handle)
        # Browsers and apps made with one only describe their pages after being asked to.
        set_value(app_element(handle), "AXManualAccessibility", True)
        browser = app.lower() in BROWSERS
        if browser:
            set_value(app_element(handle), "AXEnhancedUserInterface", True)
        info = window_info(handle)
        frame = bounds_of(info, 1) if info else (0, 0, 0, 0)

        def walk():
            found, visited, pages = [], 0, False

            def visit(element, depth):
                nonlocal visited, pages
                for child in ax_value(element, "AXChildren") or ():
                    if len(found) >= MAX_ELEMENTS or visited >= MAX_VISITED or depth > MAX_DEPTH:
                        return
                    visited += 1
                    control = Control(child)
                    bounds = control.bounds()
                    if bounds is not None and (bounds[0] >= frame[2] or bounds[2] <= frame[0]
                                               or bounds[1] >= frame[3] or bounds[3] <= frame[1]):
                        continue  # Scrolled out of view, with everything in it.
                    if bounds is not None:
                        name = control.CurrentName
                        if name or control.kind in ("edit", "document", "checkbox", "combobox"):
                            found.append((control, name))
                    if control.kind == "document" and ax_value(child, "AXChildren"):
                        pages = True
                    visit(child, depth + 1)

            visit(root, 0)
            return found, visited, pages

        found, visited, pages = walk()
        if browser:
            for _ in range(3):  # An empty page is what a browser shows until its description is ready.
                if pages:
                    break
                time.sleep(1.5)
                found, visited, pages = walk()
        self.snapshot = {}
        controls = []
        for number, (control, name) in enumerate(found, 1):
            self.snapshot[number] = (control, handle)
            entry = {"id": number, "type": control.kind, "name": name[:120],
                     "enabled": ax_value(control.element, "AXEnabled") is not False}
            if (value := control.value()) is not None:
                entry["value"] = value[:200]
            controls.append(entry)
        return {"window": window_text(handle), "app": app, "controls": controls,
                "truncated": len(found) >= MAX_ELEMENTS or visited >= MAX_VISITED}

    def show_cursor(self, control, label):
        if self.cursor is not None:
            try:
                scale = screen_scale()
                x, y = control.center()
                self.cursor.move(int(x * scale), int(y * scale), label)
            except Exception:
                pass

    # ---- acting -------------------------------------------------------------------------------------
    def click(self, number):
        with self.keep_focus():
            control, window = self.element(number)
            self.show_cursor(control, "click")
            element = control.element
            if perform(element, "AXPress", "AXPick"):
                return {"clicked": True, "method": "accessibility"}
            for name in ("AXSelected", "AXExpanded", "AXDisclosing"):
                if settable(element, name) and set_value(element, name, True):
                    return {"clicked": True, "method": "accessibility"}
            return self.post_click(control, window)

    @staticmethod
    def post_click(control, window):
        """Fallback: send a click straight to the app."""
        point = Quartz.CGPointMake(*control.center())
        pid = process_id(window)
        for kind in (Quartz.kCGEventLeftMouseDown, Quartz.kCGEventLeftMouseUp):
            event = Quartz.CGEventCreateMouseEvent(None, kind, point, Quartz.kCGMouseButtonLeft)
            Quartz.CGEventSetFlags(event, 0)
            Quartz.CGEventSetIntegerValueField(event, Quartz.kCGMouseEventClickState, 1)
            # Which window it is for, as other windows may lie over it.
            Quartz.CGEventSetIntegerValueField(event, Quartz.kCGMouseEventWindowUnderMousePointer, window)
            Quartz.CGEventSetIntegerValueField(
                event, Quartz.kCGMouseEventWindowUnderMousePointerThatCanHandleThisEvent, window)
            Quartz.CGEventPostToPid(pid, event)
        return {"clicked": True, "method": "posted event",
                "note": "Sent as a mouse event. Apps in the background may ignore it."}

    def type_text(self, number, text, replace=True, submit=False):
        from background_input import MAX_TEXT
        if not isinstance(text, str) or not text or len(text) > MAX_TEXT:
            raise ValueError(f"Supply text up to {MAX_TEXT} characters")
        with self.keep_focus():
            control, window = self.element(number)
            self.show_cursor(control, "type")
            element = control.element
            # Where Enter goes, and the typed keys when the text can't be set.
            focused = settable(element, "AXFocused") and set_value(element, "AXFocused", True)
            if control.kind in ("edit", "combobox") and settable(element, "AXValue"):
                wanted = text if replace else str(ax_value(element, "AXValue") or "") + text
                if set_value(element, "AXValue", wanted):
                    if submit:
                        self.submit(element, window, focused)
                    return {"typed": len(text), "method": "accessibility", "submitted": bool(submit)}
            if not focused:
                raise ValueError("That control doesn't take text")
            self.prepare_window(window)
            pid = process_id(window)
            for start in range(0, len(text), 16):  # An event holds only a few characters.
                part = text[start:start + 16]
                for down in (True, False):
                    event = Quartz.CGEventCreateKeyboardEvent(None, 0, down)
                    Quartz.CGEventSetFlags(event, 0)
                    Quartz.CGEventKeyboardSetUnicodeString(event, len(part.encode("utf-16-le")) // 2, part)
                    Quartz.CGEventPostToPid(pid, event)
                time.sleep(0.005)
            if submit:
                self.submit(element, window, focused)
            return {"typed": len(text), "method": "posted event", "submitted": bool(submit),
                    "note": "Sent as key presses. Check with list_controls that it arrived."}

    def submit(self, element, window, focused):
        if perform(element, "AXConfirm"):
            return
        if not focused:
            raise ValueError("The text was typed, but Enter could not be pressed there")
        self.post_key_while_active(window, KEYS["enter"])

    def press_key(self, window, key):
        """Press one key in the window (a name such as enter/tab/escape, or a single character).

        It goes to that app only; the user's own keyboard is never used and their window stays in front.
        """
        with self.keep_focus():
            handle = self.find_window(window)
            name = key.strip().lower() if isinstance(key, str) else ""
            if name in KEYS:
                self.post_key_while_active(handle, KEYS[name])
            elif len(name) == 1:
                self.post_key_while_active(handle, *character_key(name))
            else:
                raise ValueError(f"Unknown key. Use one of: {', '.join(sorted(KEYS))} or a single character.")
            return {"pressed": name, "method": "posted event"}

    def scroll(self, number, amount):
        if type(amount) is not int or not -20 <= amount <= 20 or amount == 0:
            raise ValueError("Scroll by a whole number from -20 to 20 (negative is up)")
        with self.keep_focus():
            control, window = self.element(number)
            self.show_cursor(control, "scroll")
            element = control.element
            for _ in range(12):  # The control itself, or the closest thing around it that scrolls.
                if element is None:
                    break
                bar = ax_value(element, "AXVerticalScrollBar")
                if bar is not None and settable(bar, "AXValue"):
                    return self.scroll_bar(element, bar, amount)
                element = ax_value(element, "AXParent")
            event = Quartz.CGEventCreateScrollWheelEvent(None, Quartz.kCGScrollEventUnitPixel, 1, -amount * SCROLL_POINTS)
            Quartz.CGEventSetFlags(event, 0)
            Quartz.CGEventSetLocation(event, Quartz.CGPointMake(*control.center()))
            Quartz.CGEventPostToPid(process_id(window), event)
            return {"scrolled": amount, "method": "posted event",
                    "note": "Sent as a mouse wheel event. Apps in the background may ignore it."}

    @staticmethod
    def scroll_bar(area, bar, amount):
        """A scroll bar goes from 0 to 1, so a step depends on how much there is to scroll."""
        view = Control(area).bounds()
        shown = view[3] - view[1] if view else 0
        contents = [bounds[3] - bounds[1] for part in ax_value(area, "AXContents") or ax_value(area, "AXChildren") or ()
                    if (bounds := Control(part).bounds())]
        hidden = max(contents, default=0) - shown
        step = SCROLL_POINTS / hidden if hidden > SCROLL_POINTS else 0.1
        value = min(1.0, max(0.0, float(ax_value(bar, "AXValue") or 0) + amount * step))
        if not set_value(bar, "AXValue", value):
            raise ValueError("That control cannot be scrolled in the background")
        return {"scrolled": amount, "method": "accessibility"}


# The keys of the US layout. The event also carries the character itself, for every other layout.
CHARACTER_KEYS = dict(zip("asdfhgzxcvbqweryt123465=97-80]ou[ip", (0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 14, 15, 16, 17, 18, 19,
                                                                  20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35)))
CHARACTER_KEYS.update(zip("lj'k;\\,/nm.`", (37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 50)))


def character_key(character):
    return CHARACTER_KEYS.get(character, 0), character
