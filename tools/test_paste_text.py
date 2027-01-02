import ctypes
import sys
import time
import unittest
from unittest.mock import patch

import paste_text
from paste_text import Outcome, Paster

if sys.platform == "win32":
    from paste_text import CF_UNICODETEXT, PRIVATE_FORMATS, WindowsClipboard
else:
    CF_UNICODETEXT, PRIVATE_FORMATS, WindowsClipboard = 13, (0, 0, 0), None
if sys.platform == "darwin":
    import AppKit
    from mac_paste import NOT_TYPED, PRIVATE_TYPES, MacClipboard

OLD = [(13, b"o\x00l\x00d\x00\x00\x00")]


class FakeClipboard:
    def __init__(self, saved=OLD):
        self.data, self.number = saved, 1
        self.writes, self.restored = [], []

    def sequence(self):
        return self.number

    def snapshot(self):
        return self.data

    def write_text(self, text, private):
        self.writes.append((text, private))
        self.data, self.number = text, self.number + 1
        return self.number

    def restore(self, saved):
        self.restored.append(saved)
        self.data, self.number = saved, self.number + 1


class FakeKeyboard:
    def __init__(self, takes_text=True, admin=False, accepted=True, held=(), allowed=True):
        self.takes_text, self.admin, self.accepted, self.allowed = takes_text, admin, accepted, allowed
        self.held, self.sent = list(held), 0

    def permitted(self):
        return self.allowed

    def accepts_text(self):
        return self.takes_text

    def elevated(self):
        return self.admin

    def modifiers_held(self):
        return self.held.pop(0) if self.held else False

    def send_paste(self):
        self.sent += 1
        return self.accepted


class AlwaysHeld(FakeKeyboard):
    def modifiers_held(self):
        return True


def settle():
    time.sleep(0.2)  # Well past the 50 ms restore delay.


class FakeWindows:
    """Stands in for user32 and kernel32 under WindowsClipboard. The real clipboard is never touched."""

    def __init__(self, **held):
        self.blocks = []  # A handle is its position here, plus one.
        self.data = {}
        self.number = 1
        for number, data in held.items():
            self.data[int(number[1:])] = None if data is None else self._store(data)  # None: listed without data.

    def _store(self, data):
        self.blocks.append(ctypes.create_string_buffer(data, len(data)))
        return len(self.blocks)

    def read(self, number):
        return self.blocks[self.data[number] - 1].raw

    def CreateWindowExW(self, *arguments):
        return 1

    def DestroyWindow(self, window):
        return True

    def OpenClipboard(self, window):
        return True

    def CloseClipboard(self):
        return True

    def EmptyClipboard(self):
        self.data = {}
        self.number += 1
        return True

    def GetClipboardSequenceNumber(self):
        return self.number

    def EnumClipboardFormats(self, current):
        formats = list(self.data)
        position = formats.index(current) + 1 if current else 0
        return formats[position] if position < len(formats) else 0

    def GetClipboardData(self, number):
        return self.data[number]

    def SetClipboardData(self, number, handle):
        self.data[number] = handle
        return handle

    def GlobalAlloc(self, flags, size):
        return self._store(bytes(size))

    def GlobalSize(self, handle):
        return len(self.blocks[handle - 1])

    def GlobalLock(self, handle):
        block = self.blocks[handle - 1]
        return ctypes.addressof(block) if len(block) else None  # Windows cannot lock an empty block.

    def GlobalUnlock(self, handle):
        return True

    def GlobalFree(self, handle):
        return None


HISTORY, CLOUD = PRIVATE_FORMATS[1:]
MONITOR = PRIVATE_FORMATS[0]
MARKER = 0xC123  # A registered format that holds nothing, such as a password manager's exclusion marker.
TEXT = b"o\x00l\x00d\x00\x00\x00"


@unittest.skipUnless(sys.platform == "win32", "Windows only")
class WindowsClipboardTests(unittest.TestCase):
    def fake(self, held):
        windows = FakeWindows(**{f"f{number}": data for number, data in held})
        for name in ("user32", "kernel32"):
            replacement = patch.object(paste_text, name, windows)
            replacement.start()
            self.addCleanup(replacement.stop)
        return windows

    def round_trip(self, held):
        windows = self.fake(held)
        clipboard = WindowsClipboard()
        saved = clipboard.snapshot()
        clipboard.write_text("dictated", private=True)
        clipboard.restore(saved)
        return windows, saved

    def test_empty_format_survives_a_restore(self):
        windows, saved = self.round_trip([(CF_UNICODETEXT, TEXT), (MARKER, b"")])
        self.assertEqual(saved, [(CF_UNICODETEXT, TEXT), (MARKER, b"")])
        self.assertEqual(windows.read(MARKER), b"\x00")
        self.assertEqual(windows.read(CF_UNICODETEXT), TEXT)

    def test_exclusion_marker_without_data_survives_a_restore(self):
        other = 0xC124  # Any other format without data is one its owner could not render.
        windows, saved = self.round_trip([(CF_UNICODETEXT, TEXT), (MONITOR, None), (other, None)])
        self.assertEqual(saved, [(CF_UNICODETEXT, TEXT), (MONITOR, b"")])
        self.assertEqual(windows.read(MONITOR), b"\x00")
        self.assertNotIn(other, windows.data)

    def test_restored_content_stays_out_of_history_and_the_cloud(self):
        windows, _ = self.round_trip([(CF_UNICODETEXT, TEXT)])
        self.assertEqual((windows.read(HISTORY), windows.read(CLOUD)), (bytes(4), bytes(4)))
        self.assertNotIn(MONITOR, windows.data)

    def test_history_choice_already_on_the_clipboard_is_kept(self):
        allowed = (1).to_bytes(4, "little")
        windows, _ = self.round_trip([(CF_UNICODETEXT, TEXT), (HISTORY, allowed)])
        self.assertEqual((windows.read(HISTORY), windows.read(CLOUD)), (allowed, bytes(4)))

    def test_empty_clipboard_is_restored_empty(self):
        windows, _ = self.round_trip([])
        self.assertEqual(windows.data, {})


@unittest.skipUnless(sys.platform == "darwin", "macOS only")
class MacClipboardTests(unittest.TestCase):
    """On a clipboard of its own. The real one is never touched."""

    def setUp(self):
        self.board = AppKit.NSPasteboard.pasteboardWithUniqueName()
        self.addCleanup(self.board.releaseGlobally)
        self.clipboard = MacClipboard(self.board)

    def types(self):
        return [str(kind) for kind in self.board.pasteboardItems()[0].types()]

    def test_everything_comes_back(self):
        self.board.clearContents()
        items = []
        for number in (b"1", b"2"):  # Such as two files.
            item = AppKit.NSPasteboardItem.alloc().init()
            for kind, data in (("public.utf8-plain-text", b"old" + number), ("public.html", b"<b>old</b>")):
                item.setData_forType_(AppKit.NSData.dataWithBytes_length_(data, len(data)), kind)
            items.append(item)
        self.board.writeObjects_(items)
        saved = self.clipboard.snapshot()
        self.clipboard.write_text("dictated \u00e9\U0001f600", private=True)
        self.assertEqual(self.board.stringForType_(AppKit.NSPasteboardTypeString), "dictated \u00e9\U0001f600")
        self.clipboard.restore(saved)
        back = self.clipboard.snapshot()
        self.assertEqual([dict(item)["public.utf8-plain-text"] for item in back], [b"old1", b"old2"])
        self.assertEqual(dict(back[0])["public.html"], b"<b>old</b>")
        self.assertIn(NOT_TYPED, self.types())

    def test_only_dictated_text_is_private(self):
        self.clipboard.write_text("dictated", private=True)
        self.assertLessEqual(set(PRIVATE_TYPES), set(self.types()))
        self.clipboard.write_text("copied", private=False)
        self.assertFalse(set(PRIVATE_TYPES) & set(self.types()))

    def test_marker_survives_a_restore(self):
        item = AppKit.NSPasteboardItem.alloc().init()
        item.setString_forType_("secret", AppKit.NSPasteboardTypeString)
        item.setData_forType_(AppKit.NSData.data(), PRIVATE_TYPES[1])
        self.board.clearContents()
        self.board.writeObjects_([item])
        saved = self.clipboard.snapshot()
        self.clipboard.write_text("dictated", private=True)
        self.clipboard.restore(saved)
        self.assertIn(PRIVATE_TYPES[1], self.types())
        self.assertNotIn(PRIVATE_TYPES[0], self.types())

    def test_empty_clipboard_is_restored_empty(self):
        self.board.clearContents()
        saved = self.clipboard.snapshot()
        self.assertEqual(saved, [])
        self.clipboard.write_text("dictated", private=True)
        self.clipboard.restore(saved)
        self.assertFalse(self.board.pasteboardItems())

    def test_every_write_has_its_own_number(self):
        first = self.clipboard.write_text("a", private=True)
        self.assertEqual(first, self.clipboard.sequence())
        self.assertNotEqual(first, self.clipboard.write_text("a", private=True))


class PasterTests(unittest.TestCase):
    def make(self, clipboard=None, keyboard=None, **options):
        self.clipboard = clipboard or FakeClipboard()
        self.keyboard = keyboard or FakeKeyboard()
        return Paster(self.clipboard, self.keyboard, restore_delay=0.05, **options)

    def test_restores_clipboard_after_paste(self):
        self.assertIs(self.make().paste("hi"), Outcome.PASTED)
        self.assertEqual(self.keyboard.sent, 1)
        settle()
        self.assertEqual(self.clipboard.data, OLD)

    def test_text_is_private(self):
        self.make().paste("hi")
        self.assertEqual(self.clipboard.writes, [("hi", True)])

    def test_newer_copy_is_kept(self):
        self.make().paste("hi")
        self.clipboard.write_text("mine", False)
        settle()
        self.assertEqual(self.clipboard.data, "mine")
        self.assertEqual(self.clipboard.restored, [])

    def test_two_quick_pastes_restore_the_first_original(self):
        paster = self.make()
        paster.paste("a")
        paster.paste("b")
        settle()
        self.assertEqual(self.clipboard.data, OLD)
        self.assertEqual(self.clipboard.restored, [OLD])

    def test_unsaveable_clipboard_still_pastes(self):
        self.assertIs(self.make(FakeClipboard(saved=None)).paste("hi"), Outcome.PASTED)
        self.assertEqual(self.keyboard.sent, 1)
        settle()
        self.assertEqual(self.clipboard.restored, [])

    def test_desktop_in_front_keeps_text(self):
        paster = self.make(keyboard=FakeKeyboard(takes_text=False))
        self.assertIs(paster.paste("hi"), Outcome.COPIED)
        self.assertEqual(self.keyboard.sent, 0)
        settle()
        self.assertEqual(self.clipboard.data, "hi")

    def test_blocked_paste_keeps_text(self):
        for keyboard, sent in ((FakeKeyboard(admin=True), 0), (FakeKeyboard(accepted=False), 1)):
            with self.subTest(admin=keyboard.admin):
                self.assertIs(self.make(keyboard=keyboard).paste("hi"), Outcome.BLOCKED)
                self.assertEqual(keyboard.sent, sent)
                settle()
                self.assertEqual(self.clipboard.data, "hi")

    def test_without_permission_the_text_is_kept(self):
        paster = self.make(keyboard=FakeKeyboard(allowed=False))
        self.assertIs(paster.paste("hi"), Outcome.NOT_ALLOWED)
        self.assertEqual(self.keyboard.sent, 0)
        settle()
        self.assertEqual(self.clipboard.data, "hi")

    def test_waits_for_modifiers(self):
        keyboard = FakeKeyboard(held=[True, True])
        polls = []
        self.make(keyboard=keyboard, sleep=lambda _: polls.append(keyboard.sent)).paste("hi")
        self.assertEqual(polls, [0, 0])  # Nothing was sent while they were down.
        self.assertEqual(keyboard.sent, 1)

    def test_held_modifier_gives_up_after_limit(self):
        paster = self.make(keyboard=AlwaysHeld(), modifier_limit=0.05)
        start = time.monotonic()
        self.assertIs(paster.paste("hi"), Outcome.PASTED)
        self.assertGreaterEqual(time.monotonic() - start, 0.04)
        self.assertEqual(self.keyboard.sent, 1)

    def test_copy_is_not_undone_by_pending_restore(self):
        paster = self.make()
        paster.paste("a")
        paster.copy("a")
        settle()
        self.assertEqual(self.clipboard.data, "a")
        self.assertEqual(self.clipboard.writes[-1], ("a", False))
        self.assertEqual(self.clipboard.restored, [])


if __name__ == "__main__":
    unittest.main()
