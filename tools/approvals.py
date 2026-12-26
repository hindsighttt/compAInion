"""Asks the user before she does something: in compAInion's own prompt, or in Windows' message box without it.

The app shows approval-request.json from the voice folder and answers in approval-answer.txt with the request's id:
"shown" once it is on screen, then "yes" or "no" (src/approval_prompt.cpp). If no app takes the question, or its
window goes away without an answer, Windows' own message box asks instead. Nothing but a clear yes allows anything.
"""

import ctypes
import json
import os
from threading import Event, Thread
from time import monotonic, sleep
import unicodedata
from uuid import uuid4

from common import APPROVAL_TITLE, replace_file

APPROVAL_WINDOW = "compAInionApproval"
TAKE_SECONDS = 3.0  # How long the app has to show the question.
LOST_SECONDS = 1.0  # How long its window may be missing.


def visible(text):
    """Spell out characters that can't be seen or that reorder the text around them, so nothing looks like something else."""
    text = str(text).replace("\r\n", "\n")
    return "".join(
        f"[U+{ord(ch):04X}]" if unicodedata.category(ch) in ("Cc", "Cf", "Zl", "Zp", "Co", "Cs", "Cn") and ch not in "\n\t\u200c\u200d" else ch
        for ch in text)


def duration(seconds):
    if seconds % 60:
        return f"{seconds} second{'' if seconds == 1 else 's'}"
    return f"{seconds // 60} minute{'' if seconds == 60 else 's'}"


class ApprovalRequest(str):
    """The question in plain words, for the phone and Windows' message box, with the parts the app's prompt lays out."""

    def __new__(cls, summary, *, title, allow, target=None, facts=(), block=None, caution=""):
        self = super().__new__(cls, summary)
        self.prompt = {
            "title": visible(title), "allow": visible(allow), "caution": visible(caution),
            "facts": [[visible(name), visible(value)] for name, value in facts],
        }
        if target:
            self.prompt["target"] = [visible(part) for part in target]
        if block:
            kind, content = block
            self.prompt["block"] = ({"type": kind, "values": [[visible(name), visible(value)] for name, value in content]}
                                    if kind == "values" else {"type": kind, "text": visible(content)})
        return self

    @classmethod
    def of(cls, summary):
        """Any other question: its first line is the title."""
        if isinstance(summary, cls):
            return summary
        title, _, details = summary.strip().partition("\n")
        if len(title) > 120:
            title, details = "Allow this?", summary.strip()
        return cls(summary, title=title, allow="Allow", block=("text", details.strip()) if details.strip() else None)


def file_target(path):
    """A path for the prompt: the folder, then the name that matters."""
    folder = str(path.parent)
    return (folder if folder.endswith(os.sep) else folder + os.sep, path.name) if path.name else ("", str(path))


def windows_approval(summary, cancelled):
    ready = Event()
    accepted = False

    def ask():
        nonlocal accepted
        # Yes/No, default No, foreground, topmost so it also works in Live mode.
        try:
            accepted = ctypes.windll.user32.MessageBoxW(
                None, str(summary), APPROVAL_TITLE, 0x00040000 | 0x00010000 | 0x00000100 | 0x00000024
            ) == 6
        finally:
            ready.set()

    Thread(target=ask, daemon=True).start()
    while not ready.wait(0.1):
        if cancelled():
            return False
    return accepted and not cancelled()


def prompt_open():
    user32 = ctypes.windll.user32
    window = user32.FindWindowW(APPROVAL_WINDOW, None)
    return bool(window and user32.IsWindowVisible(window))


class AppApproval:
    """Asks in the app's prompt. Called with the question and a function that says when to stop asking.

    That function may have phone_answer, another one that gives the phone's yes or no once there is one."""

    def __init__(self, directory, fallback=windows_approval, is_open=prompt_open):
        self.request_file = directory / "approval-request.json"
        self.answer_file = directory / "approval-answer.txt"
        self.fallback = fallback
        self.is_open = is_open

    def __call__(self, summary, cancelled):
        request = ApprovalRequest.of(summary)
        identifier = uuid4().hex
        outcome = "cancelled"
        try:
            self.write({"id": identifier, "process": os.getpid(), **request.prompt})
            answer = self.wait(identifier, cancelled)
            if cancelled():
                phone = getattr(cancelled, "phone_answer", lambda: None)()
                outcome = "cancelled" if phone is None else "yes" if phone else "no"
                return False
            if answer is not None:
                return answer
        except OSError:
            pass  # The files can't be used. The message box needs none.
        finally:
            try:
                self.write({"id": identifier, "closed": outcome})
            except OSError:
                pass  # The app closes the question when this process ends.
        return self.fallback(summary, cancelled)

    def write(self, message):
        replace_file(self.request_file, json.dumps(message, ensure_ascii=False), attempts=40, delay=0.01)

    def wait(self, identifier, cancelled):
        """True or False once it is answered, or None when the app can't ask."""
        started = monotonic()
        seen = None  # When its window was last on screen.
        while not cancelled():
            try:
                answered, _, word = self.answer_file.read_text(encoding="ascii").strip().partition(" ")
            except (OSError, UnicodeDecodeError):
                answered = word = ""  # Not there yet, or being replaced.
            now = monotonic()
            if answered == identifier:
                if word in ("yes", "no"):
                    return word == "yes"
                if seen is None and word == "shown":
                    seen = now
            if seen is None:
                if now - started > TAKE_SECONDS:
                    return None
            elif self.is_open():
                seen = now
            elif now - seen > LOST_SECONDS:
                return None
            sleep(0.05)
        return None
