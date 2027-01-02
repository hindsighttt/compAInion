"""Manual check of background input against a throwaway window. Run with the project venv:

    build\\stt-venv\\Scripts\\python.exe tools\\test_background_input.py
    build/stt-venv/bin/python tools/test_background_input.py    (macOS, needs the Accessibility permission)

Opens its own small window (never one of the user's apps), lets Cissia type into it and click its
button via UI Automation or Accessibility, then confirms the real cursor and foreground window never changed during the
actions, and that an app that is not on the allowlist is refused.
"""

from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).parent))
from background_input import BackgroundInput, user32
from screen_tools import cursor_position, window_text, window_class, process_name

TITLE = "WaifuAI background test"
MARKER = "hello from the background"
FORM = f"""
Add-Type -AssemblyName System.Windows.Forms
$f = New-Object Windows.Forms.Form; $f.Text = '{TITLE}'; $f.Width = 420; $f.Height = 160
$t = New-Object Windows.Forms.TextBox; $t.Left = 10; $t.Top = 10; $t.Width = 360
$b = New-Object Windows.Forms.Button; $b.Text = 'Go'; $b.Left = 10; $b.Top = 50
$b.Add_Click({{ $t.Text = $t.Text + ' [clicked]' }})
$f.Controls.AddRange(@($t, $b)); [void]$f.ShowDialog()
"""
# The same window on macOS.
MAC_FORM = f"""
import AppKit, objc
from Foundation import NSObject
from PyObjCTools import AppHelper
app = AppKit.NSApplication.sharedApplication()
app.setActivationPolicy_(AppKit.NSApplicationActivationPolicyRegular)
window = AppKit.NSWindow.alloc().initWithContentRect_styleMask_backing_defer_(
    AppKit.NSMakeRect(200, 200, 420, 160), 15, AppKit.NSBackingStoreBuffered, False)
window.setTitle_('{TITLE}')
text = AppKit.NSTextField.alloc().initWithFrame_(AppKit.NSMakeRect(10, 100, 360, 24))
class Target(NSObject):
    def go_(self, _sender):
        text.setStringValue_(text.stringValue() + ' [clicked]')
target = Target.alloc().init()
button = AppKit.NSButton.buttonWithTitle_target_action_('Go', target, 'go:')
button.setFrame_(AppKit.NSMakeRect(10, 50, 80, 30))
window.contentView().addSubview_(text); window.contentView().addSubview_(button)
window.makeKeyAndOrderFront_(None)
app.activateIgnoringOtherApps_(True)
AppHelper.runEventLoop()
"""
MAC = sys.platform == "darwin"


def wait_for_window(background, query, seconds=20):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        try:
            return background.find_window(query)
        except ValueError:
            time.sleep(0.3)
    raise SystemExit(f"FAIL: {query} window never appeared")


def control(background, kind):
    return next(c for c in background.list_controls(TITLE)["controls"] if c["type"] == kind)


def main():
    if MAC:
        from mac_screen import accessibility
        if not accessibility():
            raise SystemExit("SETUP: allow the app this runs in under System Settings, Privacy & Security, Accessibility")
    with tempfile.TemporaryDirectory() as folder:
        apps = Path(folder) / "background-apps.txt"
        background = BackgroundInput(apps)

        apps.write_text("calc.exe\n", encoding="utf-8")
        try:
            background.find_window(TITLE)
        except ValueError as error:
            print("ok   non-allowlisted app refused:", str(error)[:70])
        else:
            raise SystemExit("FAIL: window was reachable while its app was not on the allowlist")

        apps.write_text("# test\npython\n" if MAC else "# test\npowershell.exe\n", encoding="utf-8")
        original = user32.GetForegroundWindow()
        process = subprocess.Popen([sys.executable, "-c", MAC_FORM] if MAC
                                   else ["powershell.exe", "-NoProfile", "-Command", FORM])
        try:
            wait_for_window(background, TITLE)
            time.sleep(1.5)  # let the window finish drawing and settle focus
            # The new window opened in front. Put the user's window back so the target is really in the
            # background; without this the test would pass trivially because nothing could change.
            for _ in range(10):
                user32.SetForegroundWindow(original)
                time.sleep(0.2)
                if user32.GetForegroundWindow() == original:
                    break
            if user32.GetForegroundWindow() != original or user32.GetForegroundWindow() == wait_for_window(background, TITLE):
                raise SystemExit("SETUP: could not return focus to the original window; test is not meaningful")
            print("ok   read controls:", [(c["id"], c["type"], c["name"]) for c in
                                         background.list_controls(TITLE)["controls"]])
            edit, button = control(background, "edit")["id"], control(background, "button")["id"]
            background.list_controls(TITLE)
            # Compare only across the two actions themselves, so a user moving their own mouse in the
            # seconds of setup around them cannot cause a false failure.
            before = (cursor_position(), user32.GetForegroundWindow())
            away, stop = [], threading.Event()

            def watch():   # how long was focus somewhere else while she acted?
                left = None
                while not stop.is_set():
                    elsewhere = user32.GetForegroundWindow() != before[1]
                    now = time.perf_counter()
                    if elsewhere and left is None:
                        left = now
                    elif not elsewhere and left is not None:
                        away.append(now - left)
                        left = None
                    time.sleep(0.001)
            watcher = threading.Thread(target=watch)
            watcher.start()
            typed = background.type_text(edit, MARKER)["method"]
            clicked = background.click(button)["method"]
            after = (cursor_position(), user32.GetForegroundWindow())
            stop.set()
            watcher.join()
            print(f"info focus left the user's window {len(away)} time(s), longest {max(away, default=0) * 1000:.0f} ms")
            print("ok   typed via", typed, "and clicked via", clicked)
            time.sleep(0.3)
            value = control(background, "edit").get("value", "")
            if value != MARKER + " [clicked]":
                raise SystemExit(f"FAIL: expected typed text plus click result, saw {value!r}")
            print("ok   typing and click both took effect:", value)

            if before != after:
                def name(hwnd):
                    return f"{process_name(hwnd)} {window_class(hwnd)!r} {window_text(hwnd)[:30]!r}"
                raise SystemExit(f"FAIL: real cursor or foreground window changed: {before[0]} -> {after[0]}; "
                                 f"foreground {name(before[1])} -> {name(after[1])}")
            print("ok   real cursor and foreground window unchanged")
        finally:
            process.kill()


if __name__ == "__main__":
    main()
