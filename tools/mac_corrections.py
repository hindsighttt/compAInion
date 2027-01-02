"""Reads the text field that has the keyboard on macOS, for correction_watch.py."""

import ApplicationServices as AX
import objc

from mac_paste import focused, focused_app

MAX_FIELD = 100_000  # As in correction_watch.py.


class FocusedField:
    """Reads the text field that has the keyboard, with Accessibility. Used on one thread only."""

    def __init__(self):
        self.woken = None

    def read(self):
        """(field, text), or None when nothing readable has the keyboard. Passwords are never read."""
        if not AX.AXIsProcessTrusted():
            return None
        with objc.autorelease_pool():
            app = focused_app()
            if app is None:
                return None
            # An app that hangs must not hold up the next dictation's watch.
            AX.AXUIElementSetMessagingTimeout(app, 1.0)
            element = focused(app, AX.kAXFocusedUIElementAttribute)
            if element is None:
                self.wake(app)
                return None
            return self.text_of(element)

    def wake(self, app):
        """Apps made with Electron only describe their contents once something asks them to."""
        error, process = AX.AXUIElementGetPid(app, None)
        if not error and process != self.woken:
            self.woken = process
            AX.AXUIElementSetAttributeValue(app, "AXManualAccessibility", True)

    def text_of(self, element):
        AX.AXUIElementSetMessagingTimeout(element, 1.0)
        role = focused(element, AX.kAXRoleAttribute)
        # A field that fails to say what it is could be a password. One that says it is nothing special is not.
        error, subrole = AX.AXUIElementCopyAttributeValue(element, AX.kAXSubroleAttribute, None)
        if role is None or error not in (0, AX.kAXErrorNoValue, AX.kAXErrorAttributeUnsupported) \
                or subrole == AX.kAXSecureTextFieldSubrole:
            return None
        length = focused(element, AX.kAXNumberOfCharactersAttribute)
        if isinstance(length, int) and length > MAX_FIELD:
            return None
        text = focused(element, AX.kAXValueAttribute)
        if not isinstance(text, str):
            return None
        text = str(text).replace("\xa0", " ").replace("\r\n", "\n").replace("\r", "\n")
        return (element, text) if len(text) <= MAX_FIELD else None
