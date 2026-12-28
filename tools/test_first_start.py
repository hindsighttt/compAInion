import contextlib
import ctypes
import io
import json
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory
from threading import Event
import unittest
from unittest.mock import patch

import first_start
import voice_chat


class FirstStart(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.voice = Path(directory.name) / "voice"

    def memory(self):
        return json.loads((self.voice / "memory.json").read_text(encoding="utf-8"))

    def said(self, commands, fetch=None):
        """What the helper answers to these commands, as lists of fields."""
        out, helper = io.StringIO(), first_start.Helper(self.voice, self.voice / "models")
        with patch("sys.stdin", io.StringIO(commands)), contextlib.redirect_stdout(out), \
                patch.object(first_start, "ensure_speech_models", fetch):
            helper.read_commands()
            for _ in range(200):
                if not helper.fetching.is_set():
                    break
                Event().wait(0.01)
        return [line.split("\t") for line in out.getvalue().splitlines()]

    def test_remembers_a_name_and_keeps_the_rest(self):
        self.voice.mkdir()
        (self.voice / "memory.json").write_text('{"notes": ["likes tea"]}', encoding="utf-8")
        self.said("name   Zoë  Q \n")
        self.assertEqual(self.memory(), {"notes": ["likes tea"], "preferredName": "Zoë Q"})
        self.said("name \n")
        self.assertEqual(self.memory(), {"notes": ["likes tea"]})

    def test_leaves_out_names_that_could_be_markup(self):
        for name in ("<b>Sam", "{Sam}", "Sam`", "Sa\u202em"):
            self.assertEqual(first_start.plain_name(name), "")
        self.assertEqual(len(first_start.plain_name("a" * 90)), 40)

    def test_download_reports_progress_and_the_end(self):
        def fetch(models, progress, cancelled):
            for message in ("Downloading speech model 50%", "Unpacking speech model"):
                progress(message)

        # Closing the pipe stops a download, so this one is looked at while it is open.
        self.assertEqual(self.said("download\n", fetch), [["download", "0.4900"], ["download", "0.9900"], ["download", "1"]])

    def test_says_when_the_microphone_is_blocked(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), patch.object(first_start, "microphone_blocked", return_value=True):
            first_start.Helper(self.voice, self.voice).blocked()
        self.assertEqual(out.getvalue(), "blocked\tprivacy\n")

    @unittest.skipUnless(sys.platform == "win32", "Windows only")
    def test_tells_a_blocked_library_from_a_missing_one(self):
        reason = ctypes.FormatError(4551).strip()
        for error in (ImportError(f"DLL load failed while importing _sherpa_onnx: {reason}"), OSError(22, "x", "a.dll", 4551),
                      OSError("cannot load library 'libportaudio64bit.dll': error 0x11c7")):
            self.assertTrue(first_start.blocked_by_windows(error), error)
        for error in (ImportError("No module named 'sherpa_onnx'"), OSError("cannot load library 'a.dll': error 0x7e"),
                      ImportError("DLL load failed while importing _sherpa_onnx: " + ctypes.FormatError(126).strip())):
            self.assertFalse(first_start.blocked_by_windows(error), error)


class StarterPrompts(unittest.TestCase):
    def test_every_section_play_lipsync_needs_is_there(self):
        tools = Path(first_start.__file__).parent
        script = (tools / "play_lipsync.mjs").read_text(encoding="utf-8")
        sections = {line.strip()[1:-1] for line in (tools / "default-operating-prompt.txt").read_text(encoding="utf-8").splitlines()
                    if line.startswith("[") and line.strip().endswith("]") and line.count("[") == 1}
        used = set(re.findall(r'operatingSection\(\w+, "([^"]+)"', script))
        self.assertTrue(used)
        self.assertEqual(used - sections, set())
        self.assertTrue((tools / "default-personality.txt").read_text(encoding="utf-8").strip())
        self.assertTrue(voice_chat.SYSTEM_PROMPT.is_file())


if __name__ == "__main__":
    unittest.main()
