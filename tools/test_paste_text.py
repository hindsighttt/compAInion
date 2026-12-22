import time
import unittest

from paste_text import Outcome, Paster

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
    def __init__(self, takes_text=True, admin=False, accepted=True, held=()):
        self.takes_text, self.admin, self.accepted = takes_text, admin, accepted
        self.held, self.sent = list(held), 0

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
