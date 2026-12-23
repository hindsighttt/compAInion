import io
from pathlib import Path
from tempfile import TemporaryDirectory
from time import monotonic, sleep, time
import json
import unittest
from unittest.mock import patch

import correction_watch
from correction_watch import CorrectionWatch

PASTED = "We deploy on Versal today."


def wait_for(condition, seconds=3):
    deadline = monotonic() + seconds
    while not condition():
        if monotonic() > deadline:
            raise AssertionError("timed out")
        sleep(0.002)


class FakeField:
    def __init__(self):
        self.now, self.reads = ("box", ""), 0

    def read(self):
        self.reads += 1
        return self.now


class CorrectionWatchTest(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        for name, value in dict(POLL_SECONDS=0.005, LANDING_SECONDS=0.1, WATCH_SECONDS=0.5, SETTLED_SECONDS=0.06,
                                TYPING_SECONDS=0.03).items():
            change = patch.object(correction_watch, name, value)
            change.start()
            self.addCleanup(change.stop)
        errors = patch("sys.stderr", new_callable=io.StringIO)
        self.errors = errors.start()
        self.addCleanup(errors.stop)
        self.field = FakeField()
        self.watch = CorrectionWatch(self.folder, lambda: self.field)
        self.addCleanup(self.watch.close)
        self.write("dictation-learning.txt", "on")
        self.found = []
        remember = self.watch._remember
        self.watch._remember = lambda found: (remember(found), self.found.append(found))

    def write(self, name, text):
        (self.folder / name).write_text(text + "\n", encoding="utf-8")

    def see(self, text, field="box"):
        self.field.now = (field, text) if text is not None else None
        reads = self.field.reads
        wait_for(lambda: self.field.reads > reads + 1 or not self.watching())

    def watching(self):
        reads = self.field.reads
        sleep(0.03)
        return self.field.reads > reads

    def paste(self, before="", after="", text=PASTED):
        self.field.now = ("box", before + text + after)
        reads = self.field.reads
        self.watch.watch(text)
        wait_for(lambda: self.field.reads > reads + 1)

    def question(self):
        path = self.folder / "dictation-question.txt"
        return path.read_text(encoding="utf-8").strip().split("\t")[1:] if path.exists() else None

    def correct(self):
        count = len(self.found)
        self.paste("Hi. ", " Bye.")
        self.see("Hi. We deploy on Vercel today. Bye.")
        wait_for(lambda: len(self.found) > count)

    def test_asks_after_the_second_time(self):
        self.correct()
        self.assertIsNone(self.question())
        self.correct()
        self.assertEqual(self.question(), ["Versal", "Vercel"])
        self.assertEqual(self.found, [[("Versal", "Vercel")]] * 2)

    def test_only_the_pair_is_written(self):
        self.correct()
        for path in self.folder.iterdir():
            self.assertNotIn("deploy", path.read_text(encoding="utf-8"), path.name)
        self.assertEqual(self.errors.getvalue(), "")

    def test_reads_nothing_while_turned_off(self):
        self.write("dictation-learning.txt", "off")
        self.watch.watch(PASTED)
        sleep(0.05)
        self.assertEqual(self.field.reads, 0)

    def test_turning_it_off_forgets_the_current_text(self):
        self.paste()
        self.write("dictation-learning.txt", "off")
        self.see(PASTED.replace("Versal", "Vercel"))
        wait_for(lambda: not self.watching())
        self.assertFalse((self.folder / "dictation-corrections.json").exists())

    def test_sending_the_message_counts(self):
        with patch.object(correction_watch, "SETTLED_SECONDS", 9):
            self.paste()
            self.see(PASTED.replace("Versal", "Vercel"))
            self.see("")
            wait_for(lambda: self.found)

    def test_leaving_the_field_counts(self):
        with patch.object(correction_watch, "SETTLED_SECONDS", 9):
            self.paste()
            self.see(PASTED.replace("Versal", "Vercel"))
            self.see("another field", "other")
            wait_for(lambda: self.found)
            self.assertFalse(self.watching())

    def test_a_new_dictation_ends_the_watch(self):
        with patch.object(correction_watch, "SETTLED_SECONDS", 9):
            self.paste()
            self.see(PASTED.replace("Versal", "Vercel"))
            self.watch.stop()
            wait_for(lambda: self.found)

    def test_half_typed_words_are_not_taken_when_time_runs_out(self):
        with patch.object(correction_watch, "TYPING_SECONDS", 9):
            self.paste()
            self.see(PASTED.replace("Versal", "Verc"))
            wait_for(lambda: not self.watching())
        self.assertEqual(self.found, [])

    def test_edits_elsewhere_teach_nothing(self):
        self.paste("Dear Jon, ")
        self.see("Dear John, " + PASTED)
        wait_for(lambda: not self.watching())
        self.assertEqual(self.found, [])

    def test_unreadable_apps_are_left_alone(self):
        self.field.now = None
        self.watch.watch(PASTED)
        wait_for(lambda: self.field.reads > 2)
        wait_for(lambda: not self.watching())
        self.correct()  # The next one works.

    def test_known_and_declined_words_are_not_asked(self):
        for name in ("dictation-words.txt", "dictation-declined.txt"):
            self.write(name, "Versal\tVercel")
            self.correct()
            self.correct()
            self.assertIsNone(self.question())
            (self.folder / name).unlink()

    def test_old_and_damaged_counts(self):
        path = self.folder / "dictation-corrections.json"
        path.write_text(json.dumps([["Versal", "Vercel", [time() - 8 * 24 * 60 * 60]]]), encoding="utf-8")
        self.correct()
        self.assertIsNone(self.question())
        path.write_text("{broken", encoding="utf-8")
        self.correct()
        self.assertIsNone(self.question())

    def test_a_failure_does_not_stop_later_watches(self):
        with patch.object(self.field, "read", side_effect=RuntimeError("secret words")):
            self.watch.watch(PASTED)
            wait_for(lambda: self.errors.getvalue())
        self.assertNotIn("secret", self.errors.getvalue())
        self.correct()


if __name__ == "__main__":
    unittest.main()
