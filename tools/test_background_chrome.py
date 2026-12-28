"""Manual check of background input against Chrome. Run with the project venv:

    build\\stt-venv\\Scripts\\python.exe tools\\test_background_chrome.py [--accessibility]
    build/stt-venv/bin/python tools/test_background_chrome.py [--accessibility]    (macOS, needs that permission)

Launches its own Chrome with a temporary profile and a local test page (never the user's tabs), then reports
what works: reading page controls, typing into a page field, clicking a page button, setting the address bar
and pressing Enter. --accessibility starts Chrome with --force-renderer-accessibility.
"""

from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).parent))
from background_input import BackgroundInput, user32
from screen_tools import cursor_position

MAC = sys.platform == "darwin"
CHROME = ("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" if MAC
          else r"C:\Program Files\Google\Chrome\Application\chrome.exe")
TITLE = "WaifuAI chrome test"
PAGE = f"""<!doctype html><title>{TITLE}</title>
<h1>Background test page</h1>
<input id="box" aria-label="Test field" placeholder="type here">
<button onclick="document.getElementById('out').textContent='clicked ' + document.getElementById('box').value">Press me</button>
<p id="out">not clicked</p>
<a href="#two">A link</a>
"""


def find(background, query, seconds=25):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        try:
            return background.find_window(query)
        except ValueError:
            time.sleep(0.4)
    raise SystemExit(f"FAIL: no window matching {query!r}")


def controls(background, query):
    return background.list_controls(query)["controls"]


def pick(items, kind, name_part=""):
    return next((c for c in items if c["type"] == kind and name_part.lower() in c["name"].lower()), None)


def report(label, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + label + (f"  [{detail}]" if detail else ""))


def main():
    if MAC:
        from mac_screen import accessibility
        if not accessibility():
            raise SystemExit("SETUP: allow the app this runs in under System Settings, Privacy & Security, Accessibility")
    flags = ["--force-renderer-accessibility"] if "--accessibility" in sys.argv else []
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        folder = Path(folder)
        page = folder / "page.html"
        page.write_text(PAGE, encoding="utf-8")
        second = folder / "page2.html"
        second.write_text("<!doctype html><title>WaifuAI chrome page two</title><p>second</p>", encoding="utf-8")
        third = folder / "page3.html"
        third.write_text("<!doctype html><title>WaifuAI chrome page three</title><p>third</p>", encoding="utf-8")
        apps = folder / "background-apps.txt"
        apps.write_text("google chrome\n" if MAC else "chrome.exe\n", encoding="utf-8")
        background = BackgroundInput(apps)
        original = user32.GetForegroundWindow()
        process = subprocess.Popen([CHROME, f"--user-data-dir={folder / 'profile'}", "--no-first-run",
                                    "--no-default-browser-check", "--new-window", *flags, page.as_uri()])
        try:
            find(background, TITLE)
            time.sleep(3)  # let the page and its accessibility tree load
            for attempt in range(1):   # list_controls now retries once itself
                items = controls(background, TITLE)
                if pick(items, "edit", "Test field"):
                    break
                time.sleep(1.5)
            print(f"page tree appeared after {attempt + 1} read(s)" if pick(items, "edit", "Test field")
                  else "page tree never appeared in 6 reads")
            kinds = {}
            for c in items:
                kinds[c["type"]] = kinds.get(c["type"], 0) + 1
            print("controls found:", len(items), kinds)
            field = pick(items, "edit", "Test field")
            button = pick(items, "button", "Press me")
            report("page field visible", field is not None)
            report("page button visible", button is not None)
            report("page text visible", any("not clicked" in c["name"] for c in items))
            address = pick(items, "edit", "Address")
            report("address bar visible", address is not None)
            if not (field and button):
                print("first 25 controls:", [(c["id"], c["type"], c["name"][:25]) for c in items[:25]])
                return

            # Chrome opened in front: put the user's window back so Chrome is really in the background.
            for _ in range(10):
                user32.SetForegroundWindow(original)
                time.sleep(0.2)
                if user32.GetForegroundWindow() == original:
                    break
            if user32.GetForegroundWindow() != original:
                raise SystemExit("SETUP: could not return focus to the original window; test is not meaningful")
            before = (cursor_position(), user32.GetForegroundWindow())
            typed = background.type_text(field["id"], "hi there")
            clicked = background.click(button["id"])
            after = (cursor_position(), user32.GetForegroundWindow())
            time.sleep(0.5)
            items = controls(background, TITLE)
            result = " ".join(c["name"] for c in items if c["type"] == "text")
            report("typed into page field", "clicked hi there" in result, f"{typed['method']}/{clicked['method']}: {result[-60:]}")
            report("real cursor and foreground unchanged", before == after)

            if address:
                def navigate(label, title, run):
                    address_id = pick(controls(background, TITLE if label == "submit" else "WaifuAI chrome page two"),
                                      "edit", "Address")["id"]
                    run(address_id)
                    time.sleep(2)
                    try:
                        background.find_window(title)
                        report(label, True)
                    except ValueError:
                        report(label, False, "title never changed")
                    report("  focus back on the user's window", user32.GetForegroundWindow() == original)

                navigate("submit", "WaifuAI chrome page two",
                         lambda a: background.type_text(a, second.as_uri(), submit=True))
                navigate("press_key", "WaifuAI chrome page three", lambda a: (
                    background.type_text(a, third.as_uri()),
                    background.press_key("WaifuAI chrome page two", "enter")))
        finally:
            if MAC:
                process.terminate()  # Its helpers end with it.
                process.wait(10)
            else:
                subprocess.run(["taskkill", "/T", "/F", "/PID", str(process.pid)], capture_output=True)
            time.sleep(2)


if __name__ == "__main__":
    main()
