"""How she asks for approval: the files shared with the app, and what happens when the app or the phone answers, or nobody."""
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread
from time import monotonic, sleep
import unittest
from unittest import mock

import approvals
from approvals import AppApproval, ApprovalRequest, duration, file_target, visible
from coding_delegates import CodingDelegates
from desktop_agent import DesktopTools


class Files(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.folder = Path(directory.name)
        self.fallbacks = []
        self.window = True
        self.ask = AppApproval(self.folder, lambda summary, _cancelled: self.fallbacks.append(str(summary)) or "fallback", lambda: self.window)
        for name in ("TAKE_SECONDS", "LOST_SECONDS"):
            self.enterContext(mock.patch.object(approvals, name, 0.3))

    def request(self):
        return json.loads(self.ask.request_file.read_text(encoding="utf-8"))

    def app(self, *words, wrong=False):
        """Plays the app: takes the question, then says each word."""
        def play():
            end = monotonic() + 3
            while monotonic() < end:
                try:
                    message = self.request()
                    break
                except (OSError, ValueError):
                    sleep(0.01)
            for word in words:
                self.ask.answer_file.write_text(f"{'other' if wrong else message['id']} {word}\n", encoding="ascii")
                sleep(0.12)
        thread = Thread(target=play)
        thread.start()
        self.addCleanup(thread.join)

    def test_the_app_answers(self):
        for word, expected in (("yes", True), ("no", False)):
            self.ask.request_file.unlink(missing_ok=True)
            self.app("shown", word)
            self.assertIs(self.ask("Do it?", lambda: False), expected)
        self.assertEqual(self.fallbacks, [])
        self.assertEqual(self.request()["closed"], "cancelled")  # The question is over.

    def test_without_the_app_windows_asks(self):
        self.assertEqual(self.ask("Do it?", lambda: False), "fallback")
        self.assertEqual(self.fallbacks, ["Do it?"])
        self.assertIn("closed", self.request())

    def test_an_answer_to_another_question_does_not_count(self):
        self.app("yes", wrong=True)
        self.assertEqual(self.ask("Do it?", lambda: False), "fallback")

    def test_an_unclear_answer_is_not_a_yes(self):
        self.app("yes please", "YES", "")
        self.assertEqual(self.ask("Do it?", lambda: False), "fallback")

    def test_windows_asks_when_the_window_is_lost(self):
        self.window = False
        self.app("shown")
        self.assertEqual(self.ask("Do it?", lambda: False), "fallback")

    def test_it_waits_as_long_as_the_window_is_open(self):
        self.app("shown", "shown", "shown", "shown", "shown", "shown", "yes")
        self.assertIs(self.ask("Do it?", lambda: False), True)
        self.assertEqual(self.fallbacks, [])

    def test_unusable_files_leave_it_to_windows(self):
        ask = AppApproval(self.folder / "missing", self.ask.fallback, lambda: True)
        self.assertEqual(ask("Do it?", lambda: False), "fallback")

    def test_the_phone_answers_first(self):
        for phone, closed in ((True, "yes"), (False, "no"), (None, "cancelled")):
            stop = Event()
            def cancelled():
                return stop.is_set()
            cancelled.phone_answer = lambda: phone
            self.app("shown")
            Thread(target=lambda: (sleep(0.2), stop.set())).start()
            self.assertIs(self.ask("Do it?", cancelled), False)
            self.assertEqual(self.request()["closed"], closed)
        self.assertEqual(self.fallbacks, [])


class Wording(unittest.TestCase):
    def test_hidden_characters_are_spelled_out(self):
        self.assertEqual(visible("report\u202efdp.exe"), "report[U+202E]fdp.exe")
        self.assertEqual(visible("a\x00b\r\nc\u200bd\re"), "a[U+0000]b\nc[U+200B]d[U+000D]e")
        self.assertEqual(visible("naïve 日本語 👩\u200d💻\tx"), "naïve 日本語 👩\u200d💻\tx")

    def test_plain_questions_still_work(self):
        request = ApprovalRequest.of("Do it?\n\nWith this")
        self.assertEqual((request.prompt["title"], request.prompt["block"]), ("Do it?", {"type": "text", "text": "With this"}))
        self.assertEqual(ApprovalRequest.of("x" * 200).prompt["title"], "Allow this?")
        self.assertEqual(ApprovalRequest.of("x" * 200).prompt["block"]["text"], "x" * 200)

    def test_small_helpers(self):
        self.assertEqual([duration(n) for n in (1, 45, 60, 90, 300)], ["1 second", "45 seconds", "1 minute", "90 seconds", "5 minutes"])
        if sys.platform == "win32":
            self.assertEqual(file_target(Path(r"C:\work\a.py")), ("C:\\work\\", "a.py"))
            self.assertEqual(file_target(Path(r"C:\a.py")), ("C:\\", "a.py"))
            self.assertEqual(file_target(Path("C:\\")), ("", "C:\\"))
        else:
            self.assertEqual(file_target(Path("/work/a.py")), ("/work/", "a.py"))
            self.assertEqual(file_target(Path("/a.py")), ("/", "a.py"))
            self.assertEqual(file_target(Path("/")), ("", "/"))


@unittest.skipUnless(sys.platform == "darwin", "macOS only")
class MacDialog(unittest.TestCase):
    """macOS' own dialog, with programs standing in for it, so nothing is shown."""

    def answer(self, *command, cancelled=lambda: False):
        start = subprocess.Popen
        self.command = None

        def stand_in(arguments, **options):
            self.command = arguments
            return start(command, **options)
        with mock.patch.object(approvals.subprocess, "Popen", stand_in):
            return approvals.mac_approval('Do it?" & (do shell script "x")', cancelled)

    def test_only_yes_is_a_yes(self):
        self.assertIs(self.answer("/bin/echo", "Yes"), True)
        for command in (("/bin/echo", "No"), ("/bin/echo", ""), ("/bin/echo", "Yes please"), ("/usr/bin/false",), ("/nowhere",),
                        ("/bin/sh", "-c", "echo Yes; exit 1")):
            self.assertIs(self.answer(*command), False, command)

    def test_the_question_is_never_part_of_the_script(self):
        self.answer("/bin/echo", "No")
        self.assertEqual(self.command[2], approvals.MAC_DIALOG)
        self.assertEqual(self.command[3], 'Do it?" & (do shell script "x")')

    def test_it_closes_when_nobody_waits_any_more(self):
        began = monotonic()
        self.assertIs(self.answer("/bin/sleep", "20", cancelled=lambda: monotonic() - began > 0.3), False)
        self.assertLess(monotonic() - began, 5)
        self.assertFalse(approvals.mac_dialogs)

    def test_the_phone_closes_it(self):
        def close():
            end = monotonic() + 3
            while not approvals.mac_dialogs and monotonic() < end:
                sleep(0.01)
            approvals.close_mac_dialogs()
        Thread(target=close).start()
        began = monotonic()
        self.assertIs(self.answer("/bin/sleep", "20"), False)
        self.assertLess(monotonic() - began, 5)

    def test_the_script_is_valid(self):
        with TemporaryDirectory() as folder:
            result = subprocess.run(["/usr/bin/osacompile", "-o", f"{folder}/a.scpt", "-e", approvals.MAC_DIALOG], capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_the_app_says_when_its_prompt_is_open(self):
        with TemporaryDirectory() as folder:
            file = Path(folder) / "approval-visible.txt"
            self.assertFalse(approvals.prompt_visible(folder))
            ended = subprocess.Popen(["/usr/bin/true"])
            ended.wait()
            for text, open_ in ((f"{os.getpid()}\n", True), (f"{ended.pid}\n", False), ("", False), ("-1", False), ("x", False)):
                file.write_text(text, encoding="ascii")
                self.assertIs(approvals.prompt_visible(folder), open_, text)


class Questions(unittest.TestCase):
    """What each tool asks. Everything is declined, so nothing happens."""
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.folder = Path(directory.name).resolve()
        self.tools = DesktopTools(self.folder, self.folder / "actions.jsonl", approval=self.approve, credentials=["hunter2-secret"])

    def approve(self, summary, _cancelled):
        self.asked = summary
        return False

    def prompt(self, tool, /, **args):
        self.asked = None
        result = self.tools.execute(tool, args, lambda _status: None, lambda: False)
        self.assertIsInstance(self.asked, ApprovalRequest, result)
        self.assertFalse(result.get("approved"))
        return self.asked.prompt

    def test_file_changes(self):
        (self.folder / "a.py").write_bytes(b"one\ntwo")
        prompt = self.prompt("edit_file", path="a.py", old_text="two", new_text="three")
        self.assertEqual(prompt["title"], "Change this file?")
        self.assertEqual(prompt["target"], [f"{self.folder}{os.sep}", "a.py"])
        self.assertEqual(prompt["block"]["text"].split("\n"), ["@@ -1,2 +1,2 @@", " one", "-two", "+three"])
        (self.folder / "windows.py").write_bytes(b"one\r\ntwo\r\n")
        prompt = self.prompt("edit_file", path="windows.py", old_text="two", new_text="three")
        self.assertEqual(prompt["block"]["text"].split("\n"), ["@@ -1,2 +1,2 @@", " one", "-two", "+three"])
        prompt = self.prompt("create_file", path="b.py", content="hello\n")
        self.assertEqual((prompt["title"], prompt["allow"]), ("Create this file?", "Create file"))
        self.assertTrue(prompt["block"]["text"].endswith("\n+hello"))
        self.assertNotIn("block", self.prompt("create_file", path="empty.txt", content=""))

    def test_commands_show_everything(self):
        command = "echo " + "x" * 2900 + "; Remove-Item important"
        prompt = self.prompt("run_command", command=command, timeout_seconds=120)
        self.assertEqual(prompt["block"], {"type": "code", "text": command})
        self.assertIn(["Stops after", "2 minutes"], prompt["facts"])
        self.assertTrue(prompt["caution"])

    def test_opening(self):
        files = "File Explorer" if sys.platform == "win32" else "Finder"
        self.assertEqual(self.prompt("open_app", app="file explorer")["title"], f"Open {files}?")
        self.assertEqual(self.prompt("open_path", path=".")["title"], "Open this folder?")

    def test_scheduled_tasks(self):
        prompt = self.prompt("schedule_task", name="Rain", prompt="Check the weather. " * 60, daily_at="16:00", actions=True)
        self.assertEqual(prompt["title"], "Do this every day at 16:00?")
        self.assertEqual(prompt["block"]["text"], ("Check the weather. " * 60).strip())  # All of it.
        self.assertEqual(len(prompt["facts"]), 2)

    def test_background_apps(self):
        with mock.patch.object(self.tools, "background_input"), mock.patch.object(self.tools, "control_name", return_value="Send"):
            self.assertEqual(self.prompt("background_click", control="c", reason="To send it")["facts"], [["Button", "Send"], ["Why", "To send it"]])
            prompt = self.prompt("background_type", control="c", text="y" * 900, submit=True)
            self.assertEqual((prompt["facts"][1], prompt["block"]["text"]), (["Then", "Presses Enter"], "y" * 900))
            self.assertIn(["Key", "Enter"], self.prompt("background_key", window="Notes", key="Enter")["facts"])
            self.assertIn(["By", "-3"], self.prompt("background_scroll", control="c", amount=-3)["facts"])

    def test_mcp_details_are_checked_for_keys(self):
        prompt = self.prompt("mcp_approval", summary="Use it with hunter2-secret",
                             prompt={"title": "Use it?", "allow": "Use tool", "block": ["values", [["key", "hunter2-secret"]]]})
        self.assertNotIn("hunter2", self.asked + json.dumps(prompt))
        self.assertEqual(prompt["block"]["values"][0][0], "key")
        self.tools.execute("mcp_approval", {"summary": "Older question?"}, lambda _status: None, lambda: False)
        self.assertEqual(self.asked, "Older question?")

    def test_coding_agents(self):
        with mock.patch("coding_delegates.command_prefix", return_value=["claude"]):
            prompt = self.prompt("delegate_coding_task", agent="claude", task="Build it", access="work")
        self.assertEqual(prompt["title"], "Send this task to Claude Code?")
        self.assertIn(["Stops after", "8 minutes"], prompt["facts"])


if __name__ == "__main__":
    unittest.main()
