"""Checks automatic updates from the first question to the installer's start. Nothing here reaches GitHub.

    python tools/run_tests.py updates

updates_test.exe is the app's updater with a server on this computer in GitHub's place, and also stands in for the
installer and for a voice session. The app itself runs from a made-up installed copy with a home of its own.
UPDATES_BUILD names the build folder.
"""
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import threading
import time
import unittest

WINDOWS = sys.platform == "win32"
if WINDOWS:
    import winreg

from test_services import protect

BUILD = Path(os.environ.get("UPDATES_BUILD", Path(__file__).resolve().parents[1] / "build"))
TOOL = BUILD / f"tests/Release/updates_test{'.exe' if WINDOWS else ''}"
APP = BUILD / f"Release/compAInion{'.exe' if WINDOWS else ''}"
DAY = 24 * 60 * 60
INSTALLER = os.urandom(6 << 20)
PAGE = "/hindsighttt/compAInion/releases/download/v0.10.0/compAInion-Setup-0.10.0.exe"


def sha256(data):
    return hashlib.sha256(data).hexdigest()


class GitHub:
    """Answers like GitHub does, or as wrongly as a test asks for."""

    def __init__(self):
        self.asked = []  # (path, Range header)
        self.repository = "compAInion"
        self.agents = set()
        self.status = 200
        self.version, self.data, self.digest = "0.10.0", INSTALLER, sha256(INSTALLER)
        self.redirect = "https://objects.githubusercontent.com/file?signature=a%2Fb"
        self.ranges, self.cut, self.slow = True, None, 0
        self.before_cut = lambda: None
        github = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_GET(self):
                github.answer(self)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.daemon_threads = True
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def answer(self, request):
        self.asked.append((request.path, request.headers.get("Range")))
        self.agents.add(request.headers.get("User-Agent"))
        if request.path == f"/repos/hindsighttt/{self.repository}/releases/latest":
            name = f"compAInion-Setup-{self.version}.exe"
            body = json.dumps({"tag_name": f"v{self.version}", "draft": False, "prerelease": False, "assets": [{
                "name": name, "size": len(self.data), "digest": f"sha256:{self.digest}",
                "browser_download_url": f"https://github.com/hindsighttt/{self.repository}/releases/download/v{self.version}/{name}"}]}).encode()
            request.send_response(self.status)
            request.send_header("Content-Length", str(len(body)))
            request.end_headers()
            request.wfile.write(body)
        elif request.path.startswith("/hindsighttt/"):
            request.send_response(302)
            request.send_header("Location", self.redirect)
            request.send_header("Content-Length", "0")
            request.end_headers()
        else:
            self.send_file(request)

    def send_file(self, request):
        asked = request.headers.get("Range")
        start = int(asked[len("bytes="):-1]) if asked and self.ranges else 0
        body = self.data[start:]
        request.send_response(206 if start else 200)
        if start:
            request.send_header("Content-Range", f"bytes {start}-{len(self.data) - 1}/{len(self.data)}")
        request.send_header("Content-Length", str(len(body)))
        request.end_headers()
        if self.cut is not None:
            body = body[:self.cut]
        try:
            for at in range(0, len(body), 1 << 17):
                request.wfile.write(body[at:at + (1 << 17)])
                time.sleep(self.slow)
            if self.cut is not None:
                self.before_cut()
        except OSError:
            pass  # Nobody is listening any more.
        request.close_connection = True

    @property
    def questions(self):
        return sum(path.startswith("/repos/") for path, _ in self.asked)

    @property
    def downloads(self):
        return [span for path, span in self.asked if path.startswith("/file")]


class Base(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(directory.cleanup)
        self.home = Path(directory.name) / "home"
        self.updates = self.home / "updates"
        self.updates.mkdir(parents=True)
        self.project = Path(directory.name) / "My Apps" / "comp AI nion"
        (self.project / "runtime/python").mkdir(parents=True)
        shutil.copy(TOOL, self.project / "runtime/python/python.exe")
        (self.project / "Uninstall.exe").touch()

    def state(self):
        return dict(line.split(" ", 1) for line in (self.updates / "state.cfg").read_text().splitlines())

    def remember(self, **values):
        (self.updates / "state.cfg").write_text("".join(f"{name} {value}\n" for name, value in values.items()))

    def put_installer(self, version="0.10.0", data=INSTALLER, **more):
        (self.updates / f"compAInion-Setup-{version}.exe").write_bytes(data)
        now = int(time.time())
        self.remember(**{"checked": now, "asked": now, "version": version, "size": len(data), "sha256": sha256(data), **more})

    def files(self):
        return sorted(path.name for path in self.updates.iterdir())


class Updater(Base):
    def setUp(self):
        super().setUp()
        self.github = GitHub()
        self.addCleanup(self.github.server.server_close)
        self.addCleanup(self.github.server.shutdown)

    def command(self, *steps, version="0.9.2"):
        return [str(part) for part in (TOOL, "run", self.home, self.project, version, *steps)]

    def environment(self):
        return {**os.environ, "UPDATE_TEST_PORT": str(self.github.server.server_port)}

    def run_updater(self, *steps, version="0.9.2"):
        result = subprocess.run(self.command(*steps, version=version), env=self.environment(), capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout)
        return result.stdout.splitlines()

    def test_finds_and_downloads_by_itself(self):
        said = self.run_updater("open", "for:ready 0.10.0")
        self.assertEqual(said[-1], "ready 0.10.0")
        self.assertEqual(self.files(), ["compAInion-Setup-0.10.0.exe", "state.cfg"])
        self.assertEqual((self.updates / "compAInion-Setup-0.10.0.exe").read_bytes(), INSTALLER)
        self.assertEqual(self.github.agents, {"compAInion"})
        self.assertIn((PAGE, None), self.github.asked)

    def test_the_website_version_only_updates_from_its_own_releases(self):
        (self.project / "website-version.txt").touch()
        self.github.repository = "compAInion-releases"
        self.assertEqual(self.run_updater("open", "for:ready 0.10.0")[-1], "ready 0.10.0")
        self.assertIn((PAGE.replace("compAInion/", "compAInion-releases/", 1), None), self.github.asked)
        self.assertFalse([path for path, _ in self.github.asked if "/compAInion/" in path])

    def test_waits_before_it_connects(self):
        self.assertEqual(self.run_updater("open-later", "wait:400"), ["unknown"])
        self.assertEqual(self.github.asked, [])

    def test_up_to_date(self):
        self.assertEqual(self.run_updater("open", "for:latest", version="0.10.0")[-1], "latest")
        self.assertEqual((self.github.questions, self.github.downloads), (1, []))

    def test_asks_once_a_day(self):
        now = int(time.time())
        self.remember(checked=now - DAY + 600, asked=now - DAY + 600)
        self.assertEqual(self.run_updater("open", "wait:400")[-1], "latest")
        self.assertEqual(self.github.asked, [])
        self.remember(checked=now - DAY - 5, asked=now - DAY - 5)
        self.run_updater("open", "for:ready 0.10.0")
        self.run_updater("open", "wait:400")
        self.assertEqual(self.github.questions, 1)

    def test_a_clock_that_was_put_back_does_not_stop_it(self):
        self.remember(checked=1, asked=int(time.time()) + 400 * DAY)
        self.run_updater("open", "for:ready 0.10.0")

    def test_a_refusal_counts_for_the_day(self):
        self.github.status = 403
        self.assertEqual(self.run_updater("open", "for:failed")[-1], "failed")
        self.run_updater("open", "wait:400")
        self.assertEqual(self.github.questions, 1)

    def test_check_now_asks_again(self):
        self.remember(checked=int(time.time()), asked=int(time.time()))
        self.run_updater("open", "for:latest", "check", "for:ready 0.10.0")
        self.assertEqual(self.github.questions, 1)

    def test_switched_off(self):
        (self.home / "options.cfg").write_text("backdrop 1\nupdates 0\n")
        self.assertEqual(self.run_updater("open", "wait:400"), ["unknown"])
        self.assertEqual(self.github.asked, [])
        self.run_updater("open", "check", "for:available 0.10.0", "wait:300")
        self.assertEqual((self.github.questions, self.github.downloads), (1, []))
        self.run_updater("open", "wait:400", "download", "for:ready 0.10.0")
        self.assertEqual(self.github.questions, 1)

    def test_switching_off_stops_a_download_and_on_continues_it(self):
        self.github.slow = 0.03
        said = self.run_updater("open", "for:downloading 0.10.0", "wait:300", "switch-off", "for:available 0.10.0", "wait:200", "switch-on", "for:ready 0.10.0")
        self.assertEqual(said[-1], "ready 0.10.0")
        self.assertEqual(len(self.github.downloads), 2)
        self.assertRegex(self.github.downloads[1], r"bytes=\d{5,}-")

    def test_never_in_a_source_folder(self):
        (self.project / "Uninstall.exe").unlink()
        self.assertEqual(self.run_updater("open", "check", "wait:300"), ["source"])
        self.assertEqual(self.github.asked, [])

    def test_continues_a_download_that_was_cut_off(self):
        self.github.cut = 2 << 20
        part = self.updates / "compAInion-Setup-0.10.0.exe.part"

        def arrived():
            until = time.monotonic() + 10
            while time.monotonic() < until and not (part.exists() and part.stat().st_size >= self.github.cut):
                time.sleep(0.01)

        if sys.platform == "darwin":  # macOS throws away what it hasn't handed over yet when a connection breaks, which can be all of it.
            self.github.before_cut = arrived
        self.assertEqual(self.run_updater("open", "for:failed 0.10.0")[-1], "failed 0.10.0")
        kept = part.stat().st_size
        self.assertEqual(kept, 2 << 20)
        self.github.cut = None
        self.run_updater("open", "for:ready 0.10.0")
        self.assertEqual(self.github.downloads, [None, f"bytes={kept}-"])
        self.assertEqual(self.github.questions, 1)
        self.assertEqual((self.updates / "compAInion-Setup-0.10.0.exe").read_bytes(), INSTALLER)

    def test_starts_over_when_the_server_cannot_continue(self):
        self.github.ranges = False
        self.put_installer()
        (self.updates / "compAInion-Setup-0.10.0.exe").rename(self.updates / "compAInion-Setup-0.10.0.exe.part")
        (self.updates / "compAInion-Setup-0.10.0.exe.part").write_bytes(b"x" * 3000000)
        self.run_updater("open", "for:ready 0.10.0")
        self.assertEqual((self.updates / "compAInion-Setup-0.10.0.exe").read_bytes(), INSTALLER)

    def test_a_wrong_file_is_never_kept(self):
        self.github.digest = sha256(b"something else")
        self.assertEqual(self.run_updater("open", "for:failed 0.10.0", "wait:300")[-1], "failed 0.10.0")
        self.assertEqual(self.files(), ["state.cfg"])
        self.run_updater("open", "wait:300")  # And not downloaded over and over.
        self.assertEqual(len(self.github.downloads), 1)

    def test_a_damaged_beginning_is_noticed(self):
        self.put_installer()
        (self.updates / "compAInion-Setup-0.10.0.exe").unlink()
        (self.updates / "compAInion-Setup-0.10.0.exe.part").write_bytes(b"x" * 1000)
        self.assertEqual(self.run_updater("open", "for:failed 0.10.0")[-1], "failed 0.10.0")
        self.assertEqual(self.files(), ["state.cfg"])

    def test_redirects_stay_on_https(self):
        for address in ("http://objects.githubusercontent.com/file", "ftp://example.com/file", "/file", "file:///C:/Windows/notepad.exe", ""):
            self.github.redirect = address
            self.remember(checked=0)
            self.assertEqual(self.run_updater("open", "for:failed 0.10.0")[-1], "failed 0.10.0", address)
        self.assertEqual(self.github.downloads, [])

    def test_endless_redirects_end(self):
        self.github.redirect = f"https://github.com{PAGE}"
        self.run_updater("open", "for:failed 0.10.0")
        self.assertLess(len(self.github.asked), 10)

    def test_no_server(self):
        self.github.server.shutdown()
        self.github.server.server_close()
        self.assertEqual(self.run_updater("open", "for:failed")[-1], "failed")
        self.assertEqual(self.state()["asked"], "0")  # Being offline doesn't use up the day.

    def test_a_ready_one_survives_a_failed_check(self):
        self.put_installer(asked=0)
        self.github.status = 500
        self.assertEqual(self.run_updater("open", "wait:500")[-1], "ready 0.10.0")
        self.assertEqual(self.github.questions, 1)

    def test_a_newer_one_takes_its_place(self):
        self.put_installer(asked=0)
        self.github.version = "0.11.0"
        self.run_updater("open", "for:ready 0.11.0")
        self.assertEqual(self.files(), ["compAInion-Setup-0.11.0.exe", "state.cfg"])

    def test_a_version_that_was_taken_back_is_removed(self):
        self.put_installer(asked=0)
        self.github.version = "0.9.2"
        self.run_updater("open", "for:latest")
        self.assertEqual(self.files(), ["state.cfg"])

    def test_the_same_version_with_other_contents_starts_over(self):
        self.put_installer(data=b"x" * (6 << 20), asked=0)
        self.run_updater("open", "for:checking 0.10.0", "for:ready 0.10.0")
        self.assertEqual((self.updates / "compAInion-Setup-0.10.0.exe").read_bytes(), INSTALLER)

    def test_cleans_up(self):
        self.put_installer()
        old = time.time() - 30 * DAY
        for name in ("compAInion-Setup-0.9.1.exe", "compAInion-Setup-0.9.2.exe", "compAInion-Setup-0.9.9.exe.part", "restart-1"):
            (self.updates / name).touch()
        os.utime(self.updates / "restart-1", (old, old))
        (self.updates / "something else.txt").touch()
        self.run_updater("open", "for:ready 0.10.0")
        self.assertEqual(self.files(), ["compAInion-Setup-0.10.0.exe", "something else.txt", "state.cfg"])
        self.run_updater("open", "for:latest", version="0.10.0")  # It was installed.
        self.assertEqual(self.files(), ["something else.txt", "state.cfg"])

    def test_an_abandoned_part_is_removed(self):
        (self.home / "options.cfg").write_text("updates 0\n")
        self.put_installer()
        part = self.updates / "compAInion-Setup-0.10.0.exe.part"
        (self.updates / "compAInion-Setup-0.10.0.exe").rename(part)
        self.run_updater("open", "for:available 0.10.0")
        self.assertTrue(part.exists())
        os.utime(part, (time.time() - 30 * DAY,) * 2)
        self.run_updater("open", "for:available 0.10.0")
        self.assertFalse(part.exists())

    def test_only_one_process_downloads(self):
        self.github.slow = 0.02
        both = [subprocess.Popen(self.command("open", "for:ready 0.10.0"), env=self.environment(), stdout=subprocess.PIPE, text=True) for _ in range(2)]
        said = [process.communicate(timeout=60)[0].splitlines()[-1] for process in both]
        self.assertEqual(said, ["ready 0.10.0"] * 2)
        self.assertEqual((self.github.questions, len(self.github.downloads)), (1, 1))

    def test_stopping_does_not_wait_for_the_network(self):
        self.github.slow = 3
        said = self.run_updater("open", "for:downloading 0.10.0", "wait:200", "stop")
        self.assertLess(int(said[-1].split()[2]), 1000)

    def test_restart_checks_the_file_again(self):
        self.put_installer()
        self.assertEqual(self.run_updater("open", "for:ready 0.10.0", "restart")[-1], "restart yes")
        (self.updates / "compAInion-Setup-0.10.0.exe").write_bytes(b"x" * len(INSTALLER))
        self.assertIn("restart no", self.run_updater("open", "for:ready 0.10.0", "restart"))

    def test_says_when_the_last_try_did_not_work(self):
        self.put_installer(tried="0.10.0")
        self.assertEqual(self.run_updater("open", "for:ready 0.10.0 tried")[-1], "ready 0.10.0 tried")

    @unittest.skipUnless(WINDOWS, "a Mac never starts an installer")
    def test_says_when_windows_blocked_the_installer(self):
        self.put_installer()
        block = self.updates / "windows-blocks-it"
        block.touch()
        start = [TOOL, "start", *self.command()[2:]]
        self.assertEqual(subprocess.run(start, env=self.environment(), capture_output=True, text=True, timeout=60).stdout.strip(), "opens")
        self.assertEqual(self.run_updater("open", "for:ready 0.10.0 tried blocked")[-1], "ready 0.10.0 tried blocked")
        block.unlink()  # A later failure of another kind isn't called blocked.
        state = self.updates / "state.cfg"
        state.write_text("".join(line for line in state.read_text().splitlines(True) if not line.startswith("blocked")))
        self.assertEqual(self.run_updater("open", "for:ready 0.10.0 tried")[-1], "ready 0.10.0 tried")

    def test_rules(self):
        result = subprocess.run([TOOL, "rules", self.updates], capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout)


def startup_entry():
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\Run") as key:
            return winreg.QueryValueEx(key, "compAInion")
    except OSError:
        return None


@unittest.skipUnless(WINDOWS, "a Mac never starts an installer")
class App(Base):
    """compAInion.exe itself. Its session is a stand-in, so it opens no window and changes nothing in Windows."""

    def setUp(self):
        super().setUp()
        self.entry = startup_entry()
        self.updates = self.home / "WaifuAI/updates"
        self.updates.mkdir(parents=True)
        release = self.project / "build/Release"
        release.mkdir(parents=True)
        self.app = release / "compAInion.exe"
        shutil.copy(APP, self.app)
        (self.project / "tools").mkdir()
        (self.project / "tools/voice_chat.py").touch()
        (self.home / "WaifuAI/first-start.cfg").write_text('done "1"\n')
        self.installer = TOOL.read_bytes().ljust(6 << 20, b"\0")  # Runs, and is as large as a real one could be.
        self.put_installer("99.0.0", self.installer)

    def tearDown(self):
        self.assertEqual(startup_entry(), self.entry)

    def environment(self):
        return {**os.environ, "LOCALAPPDATA": str(self.home), "WAIFU_CHARACTER_DIRECTORY": str(self.home / "characters"),
                "DEEPSEEK_API_KEY": "x", "FISH_API_KEY": "x"}

    def start(self, *arguments):
        subprocess.run([self.app, *arguments], env=self.environment(), timeout=30, check=True)
        time.sleep(0.5)  # The installer isn't waited for.
        return self.installs(), self.sessions()

    def installs(self):
        file = self.updates / "compAInion-Setup-99.0.0.started.txt"
        return file.read_text(encoding="utf-8").splitlines() if file.exists() else []

    def sessions(self):
        file = self.project / "runtime/python/python.started.txt"
        return file.read_text(encoding="utf-8").splitlines() if file.exists() else []

    def expected(self, startup=False):
        return f'"{self.updates / "compAInion-Setup-99.0.0.exe"}" --update --folder "{self.project}"' + " --startup" * startup

    def test_installs_before_anything_opens_and_only_once(self):
        self.assertEqual(self.start(), ([self.expected()], []))
        self.assertEqual(self.state()["tried"], "99.0.0")
        installs, sessions = self.start()  # Still the old version: it didn't work, so she opens.
        self.assertEqual((len(installs), len(sessions)), (1, 1))

    def test_passes_startup_on(self):
        self.assertEqual(self.start("--startup"), ([self.expected(startup=True)], []))

    def test_opens_her_when_there_is_nothing_to_install(self):
        for spoil in (lambda: (self.home / "WaifuAI/studio-options.cfg").write_text("backdrop 0\nupdates 0\n"),
                      lambda: (self.updates / "compAInion-Setup-99.0.0.exe").write_bytes(b"x" * len(self.installer)),
                      lambda: (self.updates / "compAInion-Setup-99.0.0.exe").unlink(missing_ok=True),
                      lambda: (self.project / "Uninstall.exe").unlink()):
            spoil()
            before = len(self.sessions())
            installs, sessions = self.start()
            self.assertEqual((installs, len(sessions)), ([], before + 1))
            if (self.project / "Uninstall.exe").exists():
                (self.home / "WaifuAI/studio-options.cfg").unlink(missing_ok=True)

    def test_the_website_version_leaves_an_installer_with_own_keys_alone(self):
        (self.project / "website-version.txt").touch()
        voice = self.project / "build/voice-chat"
        voice.mkdir(parents=True)
        (voice / "account.key").write_bytes(protect(b"cpd_" + b"2" * 64))  # Without it, it would ask to sign in.
        installs, sessions = self.start()
        self.assertEqual((installs, len(sessions)), ([], 1))
        self.updates = self.home / "WaifuAI/updates-website"
        self.updates.mkdir()
        self.put_installer("99.0.0", self.installer)
        self.assertEqual(self.start()[0], [self.expected()])

    def test_not_while_another_one_is_open(self):
        hold = self.project / "runtime/python/hold"
        hold.touch()
        (self.updates / "compAInion-Setup-99.0.0.exe").rename(self.home / "later.exe")
        first = subprocess.Popen([self.app], env=self.environment())
        for _ in range(100):
            if self.sessions():
                break
            time.sleep(0.05)
        (self.home / "later.exe").rename(self.updates / "compAInion-Setup-99.0.0.exe")
        second = subprocess.Popen([self.app], env=self.environment())
        time.sleep(1)
        self.assertEqual((self.installs(), len(self.sessions())), ([], 2))
        hold.unlink()
        self.assertEqual((first.wait(30), second.wait(30)), (0, 0))

    def test_installs_after_the_session_when_asked(self):
        self.put_installer("99.0.0", self.installer, tried="99.0.0")
        (self.project / "runtime/python/press-restart").touch()
        installs, sessions = self.start()
        self.assertEqual((installs, len(sessions)), ([self.expected()], 1))
        self.assertEqual([name for name in self.files() if name.startswith("restart-")], [])

    def test_opens_her_again_when_the_installer_cannot_start(self):
        self.put_installer("99.0.0", self.installer, tried="99.0.0")
        (self.updates / "compAInion-Setup-99.0.0.exe").write_bytes(b"x" * len(self.installer))
        (self.project / "runtime/python/press-restart").touch()
        installs, sessions = self.start()
        self.assertEqual((installs, len(sessions)), ([], 2))

    def test_the_app_has_no_other_server(self):
        for name in ("UPDATE_TEST_PORT", "127.0.0.1:"):
            self.assertNotIn(name.encode("utf-16-le"), APP.read_bytes())


@unittest.skipIf(os.environ.get("WAIFU_NO_GRAPHICS"), "this computer has no OpenGL 3.3")
class Interface(Base):
    """The real interface, drawn by a script in a hidden window."""

    def play(self, script, **environment):
        pictures = self.home / "pictures"
        (self.home / "script.txt").write_text(script)
        result = subprocess.run([APP, "--viewer-only", "--voice-controls", self.home / "voice", "--capture", self.home / "script.txt", pictures],
                                env={**os.environ, "LOCALAPPDATA": str(self.home), "WAIFU_CHARACTER_DIRECTORY": str(self.home / "characters"),
                                     **environment}, capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("Not found", result.stdout)
        return pictures

    def controls(self, file):
        found = {}
        for label, *box in (line.split("\t") for line in file.read_text(encoding="utf-8").splitlines()):
            found.setdefault(label, tuple(map(float, box)))  # The top bar comes first. The microphone is called Talk too.
        return found

    def test_the_button_fits_and_restarts(self):
        (self.home / "voice").mkdir()
        restart = self.home / "restart"
        folder = self.play("still on\nsize 1440 900\nwait 200\ncontrols none\nupdate ready 0.10.0\nwait 200\ncontrols wide\n"
                           "size 820 520\nwait 200\ncontrols small\nclick Restart to update\nwait 5000\ncontrols late\n",
                           WAIFU_UPDATE_RESTART_FILE=str(restart))
        self.assertNotIn("Restart to update", self.controls(folder / "none.txt"))
        for name in ("wide", "small"):
            boxes = self.controls(folder / f"{name}.txt")
            x, y, w, h = boxes["Restart to update"]
            self.assertGreaterEqual(x, sum(boxes["Characters"][::2]))
            self.assertLessEqual(x + w, boxes["Talk"][0] - 24)
            self.assertEqual((y, h), (12, 36))
        self.assertTrue(restart.exists())  # What tells the process that started her session.
        self.assertFalse((folder / "late.txt").exists())  # It quit instead of playing on.

    def test_settings_show_every_state(self):
        (self.home / "voice").mkdir()
        states = {"unknown": "unknown", "available": "available 0.10.0", "downloading": "downloading 0.10.0 42", "ready": "ready 0.10.0"}
        folder = self.play("still on\nwait 100\nclick Settings\nwait 100\nupdate source\nwait 100\ncontrols general-source\nupdate unknown\nwait 100\n"
                           "controls general\nclick About\nwait 100\n" + "".join(f"update {what}\nwait 100\ncontrols {name}\n" for name, what in states.items()))
        self.assertNotIn("Update automatically", self.controls(folder / "general-source.txt"))
        self.assertIn("Update automatically", self.controls(folder / "general.txt"))
        for name, wanted in {"unknown": "Check now", "available": "Update", "ready": "Restart to update"}.items():
            self.assertIn(wanted, self.controls(folder / f"{name}.txt"))
        self.assertNotIn("Open release page", self.controls(folder / "unknown.txt"))
        self.assertIn("Open release page", self.controls(folder / "downloading.txt"))


if __name__ == "__main__":
    unittest.main()
