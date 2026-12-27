"""Which service a voice session uses, and what the conversation does when the account's plan has nothing left."""

import ctypes
import json
import os
from pathlib import Path
from queue import Queue
import sys
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

import account
import voice_chat

TOKEN = "cpd_" + "2" * 64


def protect(text):
    blob, out = account.Blob(len(text), ctypes.create_string_buffer(text, len(text))), account.Blob()
    crypt = ctypes.WinDLL("crypt32").CryptProtectData
    assert crypt(ctypes.byref(blob), None, None, None, None, 1, ctypes.byref(out))
    return ctypes.string_at(out.data, out.size)


class ChoiceTest(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        clean = {name: value for name, value in os.environ.items() if name not in account.KEYS}
        patch = mock.patch.dict(os.environ, clean, clear=True)
        patch.start()
        self.addCleanup(patch.stop)

    def save(self, **files):
        for name, text in files.items():
            (self.folder / (name + ".key")).write_text(text, encoding="utf-8")

    def connect(self, token=TOKEN):
        (self.folder / "account.key").write_bytes(protect(token.encode()))

    keys = {"DEEPSEEK_API_KEY": "one", "FISH_API_KEY": "two"}
    through_account = {"WAIFU_ACCOUNT_TOKEN": TOKEN}

    def test_nothing_to_talk_with(self):
        self.save(deepseek="one")
        with self.assertRaisesRegex(RuntimeError, "Add your DeepSeek and Fish Audio keys"):
            account.services(self.folder)

    def test_the_github_version_only_uses_keys(self):
        self.connect()
        self.save(deepseek="one")
        with self.assertRaisesRegex(RuntimeError, "Add your DeepSeek and Fish Audio keys"):
            account.services(self.folder)
        self.save(fish="two\n")
        self.assertEqual(account.services(self.folder), self.keys)

    def test_the_website_version_never_uses_keys(self):
        mark = self.folder / "website-version.txt"
        mark.touch()
        self.save(deepseek="one", fish="two")
        with mock.patch.object(account, "WEBSITE_MARK", mark):
            with self.assertRaisesRegex(RuntimeError, "without your compAInion account"):
                account.services(self.folder)
            self.connect()
            self.assertEqual(account.services(self.folder), self.through_account)
        self.assertEqual(account.services(self.folder), self.keys)  # The version on GitHub, with the same folder.

    def test_a_token_that_cannot_be_read_is_no_token(self):
        for kept in (b"", b"plain text", b"x" * 9000):
            (self.folder / "account.key").write_bytes(kept)
            self.assertEqual(account.account_token(self.folder), "")
        self.connect("cpd_\r\nHost: elsewhere")
        self.assertEqual(account.account_token(self.folder), "")


class LimitTest(unittest.TestCase):
    """One turn of the real conversation, with a stand-in for play_lipsync.mjs."""

    def turn(self, *answers):
        shown, shared = [], []
        script = "import sys\n" + "".join(f"sys.stdin.readline(); print({json.dumps(json.dumps(each))}, flush=True)\n" for each in answers)
        live = SimpleNamespace(reply=shown.append, notice=shown.append)

        def listen(args, on_final, **rest):
            self.results = [on_final("Hello") for _ in answers]

        with TemporaryDirectory() as folder, mock.patch.multiple(
                voice_chat, VOICE_DIR=Path(folder), listen=listen, live_transcript=lambda *_: live, Dictation=mock.Mock(),
                ensure_speech_models=mock.Mock(), print=mock.Mock(), create=True):
            args = SimpleNamespace(text=None, engine="parakeet", gpu=False, models=None)
            voice_chat.converse(args, [sys.executable, "-c", script], {**os.environ}, None, Queue(), {}, None,
                                Path(folder) / "talk.txt", None, shared.append)
        return shown, [(event["type"], event.get("text") or event.get("message")) for event in shared if event["type"] != "user"]

    def test_without_voice_time_she_answers_in_text(self):
        why = "Her voice time is used up until May 3, so she answers in text."
        done = {"done": True, "speechError": why, "unspoken": "It's noon."}
        shown, shared = self.turn(done, done)
        self.assertEqual(shown, [f"It's noon. ({why})", "It's noon."])  # Explained once.
        self.assertEqual(shared, [("notice", why), ("done", None), ("done", None)])
        self.assertEqual(self.results, [True, True])

    def test_a_used_up_plan_is_said_on_screen(self):
        shown, shared = self.turn({"error": "You've used everything", "problem": "usage_used_up"})
        self.assertEqual((shown, shared), (["You've used everything"], [("error", "You've used everything")]))

    def test_other_errors_stay_as_they_were(self):
        shown, shared = self.turn({"error": "DeepSeek HTTP 500"})
        self.assertEqual((shown, shared), ([], [("error", "DeepSeek HTTP 500")]))


if __name__ == "__main__":
    unittest.main()
