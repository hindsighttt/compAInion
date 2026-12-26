"""Checks the window that asks for approval: what it draws, and that only a clear yes allows anything.

    python tools/run_tests.py approval_prompt

approval_prompt_test.exe is the app's own window without the rest of the app. Clicks and keys are sent to the window
itself, so the mouse and keyboard are left alone. APPROVAL_PROMPT_BUILD names the build folder.
"""
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread
from time import monotonic, sleep
import unittest

from approvals import APPROVAL_WINDOW, AppApproval, ApprovalRequest

PROJECT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("APPROVAL_PROMPT_BUILD", PROJECT / "build"))
TOOL = BUILD / "tests/Release/approval_prompt_test.exe"
FONTS = PROJECT / "assets/fonts"
user32 = ctypes.WinDLL("user32")
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
user32.FindWindowExW.argtypes = [wintypes.HWND, wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR]
user32.FindWindowExW.restype = wintypes.HWND
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
WM_CLOSE, WM_KEYDOWN, WM_MOUSEMOVE, WM_LBUTTONDOWN, WM_LBUTTONUP = 0x10, 0x100, 0x200, 0x201, 0x202
ESCAPE, ENTER, TAB, END = 0x1B, 0x0D, 0x09, 0x23

LONG = ApprovalRequest("Run it?", title="Run this command?", allow="Run command", facts=[("Folder", "C:\\work")],
                       block=("code", "\n".join(f"echo line {n}" for n in range(40))), caution="It can do anything your Windows account can.")


def draw(folder, request, scale=1, *pose):
    """The picture's size, its two buttons, how far it scrolls, and its pixels."""
    source, picture = folder / "request.json", folder / "picture.bmp"
    source.write_text(json.dumps({"id": "picture", "process": 1, **request.prompt}, ensure_ascii=False), encoding="utf-8")
    result = subprocess.run([TOOL, "picture", source, picture, FONTS, str(scale), *map(str, pose)], capture_output=True, text=True, timeout=30)
    if result.returncode:
        raise AssertionError(result.stdout + result.stderr)
    lines = result.stdout.split("\n")
    data = picture.read_bytes()
    size = int.from_bytes(data[18:22], "little"), int.from_bytes(data[22:26], "little")
    return size, [tuple(map(int, line.split())) for line in lines[:2]], float(lines[2]), data[54:]


class Drawing(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.folder = Path(directory.name)

    def test_long_details_scroll_to_their_end(self):
        size, buttons, scroll, top = draw(self.folder, LONG)
        self.assertEqual((size[0], scroll), (460, 40 * 20 + 24 - 232))
        self.assertNotEqual(top, draw(self.folder, LONG, 1, -1, scroll)[3])
        self.assertLess(buttons[0][2], buttons[1][0])
        self.assertLessEqual(buttons[1][3], size[1])

    def test_it_grows_with_the_screens_scale(self):
        (width, height), *_ = draw(self.folder, LONG)
        for scale in (1.5, 2, 3):
            size = draw(self.folder, LONG, scale)[0]
            self.assertEqual(size[0], round(width * scale))
            self.assertAlmostEqual(size[1], height * scale, delta=2)

    def test_any_text_can_be_shown(self):
        for text in ("", "日本語 العربية 👩‍💻 é", "x" * 20000, "\n" * 300, "\t\u202e"):
            for kind in ("code", "text", "diff"):
                draw(self.folder, ApprovalRequest("?", title="Long title " * 12, allow="Allow", target=("C:\\" + "folder\\" * 40, "a.txt"), block=(kind, text)))
        draw(self.folder, ApprovalRequest("?", title="Use it?", allow="Use tool", block=("values", [("a" * 200, "b" * 5000), ("", "")])))

    def test_what_it_cannot_show_is_refused(self):
        with self.assertRaises(AssertionError):
            draw(self.folder, ApprovalRequest("?", title="Do it?", allow="Allow", block=("picture", "x")))


class Window(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.folder = Path(directory.name)
        self.fallbacks = []
        self.ask = AppApproval(self.folder, lambda *_: self.fallbacks.append(1) or False, lambda: bool(self.window()))
        self.app = subprocess.Popen([TOOL, "watch", self.folder, FONTS], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.addCleanup(self.stop)
        self.assertEqual(self.app.stdout.readline().strip(), "ready")

    def stop(self):
        self.app.kill()
        self.app.wait()
        self.app.stdin.close()
        self.app.stdout.close()

    def window(self):
        """Our own app's window. compAInion may be open too."""
        found, process = None, wintypes.DWORD()
        while found := user32.FindWindowExW(None, found, APPROVAL_WINDOW, None):
            user32.GetWindowThreadProcessId(wintypes.HWND(found), ctypes.byref(process))
            if process.value == self.app.pid and user32.IsWindowVisible(wintypes.HWND(found)):
                return found
        return None

    def until(self, check, seconds=5):
        end = monotonic() + seconds
        while monotonic() < end:
            if value := check():
                return value
            sleep(0.01)
        self.fail("It did not happen in time")

    def start(self, request=LONG, cancelled=lambda: False):
        result = []
        thread = Thread(target=lambda: result.append(self.ask(request, cancelled)), daemon=True)
        thread.start()
        window = self.until(self.window)

        def answer():
            thread.join(8)
            self.assertTrue(result, "No answer")
            return result[0]
        return window, answer

    def click(self, window, button, request=LONG):
        area = wintypes.RECT()
        user32.GetWindowRect(wintypes.HWND(window), ctypes.byref(area))
        size, buttons, *_ = draw(self.folder, request)
        scale = (area.right - area.left) / size[0]
        left, top, right, bottom = buttons[button]
        point = int((top + bottom) / 2 * scale) << 16 | int((left + right) / 2 * scale)
        for message in (WM_MOUSEMOVE, WM_LBUTTONDOWN, WM_LBUTTONUP):
            user32.PostMessageW(window, message, 0, point)

    def key(self, window, *codes):
        for code in codes:
            user32.PostMessageW(window, WM_KEYDOWN, code, 0)

    def test_the_buttons(self):
        for button, allowed in ((1, True), (0, False)):
            window, answer = self.start()
            sleep(0.7)
            self.click(window, button)
            self.assertIs(answer(), allowed)
            self.until(lambda: not self.window())
        self.assertEqual(self.fallbacks, [])

    def test_a_click_right_after_it_opens_does_not_count(self):
        window, answer = self.start()
        self.click(window, 1)
        sleep(0.9)
        self.assertTrue(self.window())
        self.key(window, ESCAPE)
        self.assertIs(answer(), False)

    def test_enter_needs_a_chosen_button(self):
        window, answer = self.start()
        sleep(0.7)
        self.key(window, ENTER, END, ENTER)
        sleep(0.3)
        self.assertTrue(self.window())
        self.key(window, TAB, TAB, TAB, ENTER)  # The details, don't allow, allow.
        self.assertIs(answer(), True)

    def test_closing_it_is_a_no(self):
        window, answer = self.start()
        user32.PostMessageW(window, WM_CLOSE, 0, 0)
        self.assertIs(answer(), False)

    def test_it_does_not_take_the_keyboard(self):
        window, answer = self.start()
        sleep(0.3)
        self.assertNotEqual(user32.GetForegroundWindow(), window)
        user32.PostMessageW(window, WM_CLOSE, 0, 0)
        answer()

    def test_the_phone_closes_it(self):
        stop = Event()

        def cancelled():
            return stop.is_set()
        cancelled.phone_answer = lambda: True
        _window, answer = self.start(cancelled=cancelled)
        sleep(0.4)
        stop.set()
        self.assertIs(answer(), False)  # The bridge returns the phone's own answer.
        self.until(lambda: not self.window(), 3)

    def test_windows_asks_when_the_app_closes(self):
        _window, answer = self.start()
        self.app.kill()
        self.assertIs(answer(), False)
        self.assertEqual(self.fallbacks, [1])

    def test_questions_nobody_waits_for(self):
        script = ("import sys, time; from pathlib import Path; from approvals import AppApproval; "
                  "AppApproval(Path(sys.argv[1]), lambda *_: False, lambda: True)('Do it?', lambda: False)")
        asker = subprocess.Popen([sys.executable, "-c", script, self.folder], cwd=PROJECT / "tools")
        self.until(self.window)
        old = (self.folder / "approval-request.json").read_text(encoding="utf-8")
        asker.kill()
        asker.wait()
        self.until(lambda: not self.window())
        (self.folder / "approval-request.json").write_text(old.replace('"id": "', '"id": "again'), encoding="utf-8")
        sleep(0.6)
        self.assertFalse(self.window())


if __name__ == "__main__":
    unittest.main()
