"""After a dictation is pasted, watches that one text field for a moment to see which words the user corrects.

Off unless the user turns it on. The text stays in memory. Only a corrected pair of words is written down, and it is
only added to the user's words when they say yes to the question the app shows.
"""

import json
import os
from pathlib import Path
import sys
from threading import Condition, Thread
from time import monotonic, monotonic_ns, sleep, time

from dictation_words import find_corrections, pairs

POLL_SECONDS = 0.25
LANDING_SECONDS = 3.0  # How long the app may take to show the pasted text. Some only start to on the first look.
WATCH_SECONDS = 30.0
SETTLED_SECONDS = 4.0  # Without another change after a correction, the user is done.
TYPING_SECONDS = 1.0  # Within this of the last change, a word may be half typed.
MAX_FIELD = 100_000
TIMES_CORRECTED = 2
REMEMBER_SECONDS = 7 * 24 * 60 * 60
MAX_REMEMBERED = 200
TEXT_PATTERN, VALUE_PATTERN = 10014, 10002


class FocusedField:
    """Reads the text field that has the keyboard, with UI Automation. Used on one thread only."""

    def __init__(self):
        import comtypes
        import comtypes.client

        try:
            comtypes.CoInitializeEx(comtypes.COINIT_MULTITHREADED)
        except OSError:  # This thread already uses COM.
            pass
        comtypes.client.GetModule("UIAutomationCore.dll")
        from comtypes.gen import UIAutomationClient as client

        self.client = client
        self.automation = comtypes.CoCreateInstance(client.CUIAutomation8._reg_clsid_, interface=client.IUIAutomation2,
                                                    clsctx=comtypes.CLSCTX_INPROC_SERVER)
        # An app that hangs must not hold up the next dictation's watch.
        self.automation.ConnectionTimeout = self.automation.TransactionTimeout = 1000

    def read(self):
        """(field, text), or None when nothing readable has the keyboard. Passwords are never read."""
        try:
            element = self.automation.GetFocusedElement()
            if not element or element.CurrentIsPassword:
                return None
            field = tuple(element.GetRuntimeId())
            pattern = element.GetCurrentPattern(TEXT_PATTERN)
            if pattern:
                document = pattern.QueryInterface(self.client.IUIAutomationTextPattern).DocumentRange
                text = document.GetText(MAX_FIELD + 1)
            else:
                pattern = element.GetCurrentPattern(VALUE_PATTERN)
                if not pattern:
                    return None
                text = pattern.QueryInterface(self.client.IUIAutomationValuePattern).CurrentValue
        except (OSError, ValueError, AttributeError):  # comtypes reports a closed window or a timeout as OSError.
            return None
        text = (text or "").replace("\xa0", " ").replace("\r\n", "\n").replace("\r", "\n")
        return (field, text) if len(text) <= MAX_FIELD else None


class CorrectionWatch:
    def __init__(self, directory, open_field=FocusedField):
        self.directory = Path(directory)
        self.open_field = open_field
        self._field = None
        self._changed = Condition()
        self._pasted = None
        self._turn = 0
        self._closed = False
        self._thread = None

    def enabled(self):
        try:
            return (self.directory / "dictation-learning.txt").read_text(encoding="utf-8").strip() == "on"
        except (OSError, ValueError):
            return False

    def watch(self, text):
        """The text was just pasted into the app in front."""
        if not self.enabled():
            return
        with self._changed:
            if self._closed:
                return
            self._pasted = text
            self._turn += 1
            if self._thread is None:
                self._thread = Thread(target=self._work, name="correction-watch", daemon=True)
                self._thread.start()
            self._changed.notify()

    def stop(self):
        """Finish the current watch: another dictation begins."""
        with self._changed:
            self._turn += 1
            self._changed.notify()

    def close(self):
        with self._changed:
            self._closed = True
            self._turn += 1
            self._changed.notify()

    def _work(self):
        while True:
            with self._changed:
                while self._pasted is None and not self._closed:
                    self._changed.wait()
                if self._closed:
                    return
                pasted, turn = self._pasted, self._turn
                self._pasted = None
            try:
                if self._field is None:
                    self._field = self.open_field()
                found = self._follow(pasted, turn)
                if found and not self._closed and self.enabled():
                    self._remember(found)
            except Exception as error:  # The message could quote the text, so only its type is printed.
                print(f"Learning from a correction failed: {type(error).__name__}", file=sys.stderr, flush=True)

    def _wait(self, turn):
        """False once this watch is over because something else began."""
        with self._changed:
            return not self._changed.wait_for(lambda: self._turn != turn, POLL_SECONDS)

    def _follow(self, pasted, turn):
        started = monotonic()
        while True:
            if not self._wait(turn):
                return []
            seen = self._field.read()
            if seen and pasted in seen[1]:
                break
            if monotonic() - started > LANDING_SECONDS:
                return []  # This app's text can't be read, or it changed the text by itself.
        field, whole = seen
        at = whole.rfind(pasted)
        before, after = whole[:at], whole[at + len(pasted):]
        # What the pasted text became, and the last version of it that stayed put for a moment.
        text = settled = pasted
        changed_at = monotonic()
        while self._wait(turn):
            now = monotonic()
            seen = self._field.read()
            if not seen or seen[0] != field:
                break
            whole = seen[1]
            # Sent, cleared, or edited somewhere else.
            if len(whole) < len(before) + len(after) or not (whole.startswith(before) and whole.endswith(after)):
                break
            current = whole[len(before):len(whole) - len(after)]
            if not current.strip():
                break
            if current != text:
                text, changed_at = current, now
            elif now - changed_at >= TYPING_SECONDS:
                settled = text
                if now - changed_at >= SETTLED_SECONDS and find_corrections(pasted, text):
                    break
            if now - started >= WATCH_SECONDS:
                text = settled
                break
        return find_corrections(pasted, text)

    def _remember(self, found):
        """Count the corrections, and ask about the first one made often enough."""
        path = self.directory / "dictation-corrections.json"
        known = pairs(self.directory / "dictation-words.txt")
        declined = pairs(self.directory / "dictation-declined.txt")
        if known is None or declined is None:
            return
        now = time()
        times = {}
        try:
            for heard, correct, when in json.loads(path.read_text(encoding="utf-8")):
                recent = [moment for moment in when if 0 <= now - moment < REMEMBER_SECONDS]
                if recent:
                    times[heard, correct] = recent
        except (OSError, ValueError, TypeError):  # Missing or damaged; start again.
            times = {}
        settled = {heard.casefold() for heard, _ in known}
        ask = None
        for pair in found:
            if pair[0].casefold() in settled or pair in declined:
                times.pop(pair, None)
                continue
            times[pair] = [*times.pop(pair, []), now]
            if ask is None and len(times[pair]) >= TIMES_CORRECTED:
                ask = pair
        if ask:
            del times[ask]  # Unanswered, it is asked again after it was corrected as often again.
        kept = [[*pair, when] for pair, when in times.items()][-MAX_REMEMBERED:]
        self._replace(path, json.dumps(kept, ensure_ascii=False))
        if ask:
            self._replace(self.directory / "dictation-question.txt", f"{monotonic_ns()}\t{ask[0]}\t{ask[1]}\n")

    def _replace(self, path, content):
        staging = path.with_name(f"{path.stem}-{os.getpid()}.tmp")
        staging.write_text(content, encoding="utf-8")
        for attempt in range(10):
            try:
                staging.replace(path)
                return
            except PermissionError:  # The app is reading it.
                if attempt == 9:
                    raise
                sleep(0.005)
