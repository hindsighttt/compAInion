import io
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Event
from time import monotonic, sleep
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import numpy as np

import dictation
from dictation import BLOCKED, COPIED, COPY_FAILED, FAILED, MICROPHONE, PASTE_FAILED, Dictation
from live_transcript import RATE, LiveTranscript, transcript_file
from paste_text import Outcome
from speech_to_text import split_long_audio


def wait_for(condition, seconds=3):
    deadline = monotonic() + seconds
    while not condition():
        if monotonic() > deadline:
            raise AssertionError("timed out")
        sleep(0.005)


def settle():
    """Long enough for several polls of the control files."""
    sleep(0.1)


def sound(seconds, loudness):
    """A tone, since a constant level counts as silence."""
    return (loudness * np.sin(np.arange(round(seconds * RATE)) * 0.3)).astype(np.float32)


class FakeStream:
    def __init__(self, callback, level):
        self.callback, self.level = callback, level
        self.closed = False

    def feed(self, level=None, samples=RATE // 2):
        level = self.level if level is None else level
        self.callback(np.full((samples, 1), level, dtype=np.float32), samples, None, SimpleNamespace())

    def start(self):
        self.feed()

    def stop(self):
        pass

    def close(self):
        self.closed = True


class FakePaster:
    def __init__(self):
        self.pasted, self.copied = [], []
        self.outcome = Outcome.PASTED
        self.error = self.copy_error = None

    def paste(self, text):
        if self.error:
            raise self.error
        self.pasted.append(text)
        return self.outcome

    def copy(self, text):
        if self.copy_error:
            raise self.copy_error
        self.copied.append(text)


class FakeLive:
    settled = 0

    def __init__(self):
        self.calls, self.offered = [], []

    def due(self):
        return not self.offered

    def offer(self, audio):
        self.offered.append(audio.size)

    def hold(self):
        self.calls.append(("hold",))

    def finish(self, text):
        self.calls.append(("finish", text))

    def clear(self):
        self.calls.append(("clear",))

    def notice(self, text):
        self.calls.append(("notice", text))


class DictationTest(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.streams, self.levels, self.heard = [], [], []
        self.level = 0.1
        self.microphone_error = None
        self.paster, self.live = FakePaster(), FakeLive()
        self.text = "hello"
        tail = patch.object(dictation, "TAIL_SECONDS", 0.02)
        tail.start()
        self.addCleanup(tail.stop)
        errors = patch("sys.stderr", new_callable=io.StringIO)
        self.errors = errors.start()
        self.addCleanup(errors.stop)

    def open_stream(self, device, callback):
        if self.microphone_error:
            raise self.microphone_error
        self.streams.append(FakeStream(callback, self.level))
        return self.streams[-1]

    def decode(self, samples):
        self.heard.append(samples)
        return self.text

    def start(self, decode=None, live=None):
        self.dictation = Dictation(self.folder, lambda: None, self.levels.append, self.paster, self.open_stream)
        self.dictation.start(decode or self.decode, live or self.live)
        self.addCleanup(self.dictation.close)

    def write(self, name, content):
        (self.folder / name).write_text(content + "\n", encoding="utf-8")

    def command(self, content):
        self.write("dictation.txt", content)

    def available(self):
        try:
            return (self.folder / "dictation-available.txt").read_text(encoding="utf-8").strip()
        except PermissionError:  # It is being replaced.
            return None

    def begin(self, ident):
        count = len(self.streams)
        self.command(f"{ident} recording")
        wait_for(lambda: len(self.streams) > count and self.levels and self.levels[-1] is not None)

    def end(self, ident, how="stop"):
        self.command(f"{ident} {how}")
        wait_for(lambda: self.streams[-1].closed and not self.dictation.active)

    def dictate(self, ident):
        self.begin(ident)
        self.end(ident)

    def test_records_until_stop_and_pastes(self):
        self.start()
        self.assertFalse(self.dictation.active)
        self.begin(1)
        self.assertTrue(self.dictation.active)
        wait_for(lambda: self.live.offered)
        self.end(1)
        wait_for(lambda: ("finish", "hello") in self.live.calls)
        settle()
        self.assertEqual(self.paster.pasted, ["hello"])
        self.assertEqual(len(self.streams), 1)
        self.assertAlmostEqual(self.levels[0], 0.1, places=5)
        self.assertIsNone(self.levels[-1])

    def test_two_sessions_paste_once(self):
        self.start()
        first, other = self.dictation, FakePaster()
        second = Dictation(self.folder, lambda: None, lambda level: None, other, self.open_stream)
        second.start(self.decode, None)
        self.addCleanup(second.close)
        self.dictate(1)
        wait_for(lambda: self.paster.pasted)
        settle()
        self.assertEqual((self.paster.pasted, other.pasted), (["hello"], []))
        self.assertEqual(len(self.streams), 1)
        # The one left takes over, without repeating what the first already did.
        first.close()
        settle()
        self.assertEqual(other.pasted, [])
        self.command("2 recording")
        wait_for(lambda: len(self.streams) == 2)
        self.command("2 stop")
        wait_for(lambda: other.pasted)
        self.assertEqual((self.paster.pasted, other.pasted), (["hello"], ["hello"]))

    def test_keeps_tail_after_stop(self):
        self.start()
        with patch.object(dictation, "TAIL_SECONDS", 0.2):
            self.begin(1)
            self.command("1 stop")
            sleep(0.06)
            self.assertTrue(self.dictation.active)
            self.streams[0].feed(0.5)
            wait_for(lambda: self.paster.pasted)
        self.assertEqual(np.count_nonzero(self.heard[0] == 0.5), RATE // 2)

    def say(self, *sounds):
        """Feed (seconds, loudness) pairs in the blocks a microphone delivers."""
        audio = np.concatenate([sound(*pair) for pair in sounds])
        for start in range(0, audio.size, 512):
            block = audio[start:start + 512]
            self.streams[-1].callback(block[:, None], block.size, None, SimpleNamespace())

    def begin_quietly(self, ident):
        self.level = 0.0
        self.begin(ident)

    def test_stops_early_when_the_user_had_finished(self):
        self.start()
        with patch.object(dictation, "TAIL_SECONDS", 5):
            self.begin_quietly(1)
            self.say((1, 0.1), (0.3, 0.0))
            settle()
            self.command("1 stop")
            settle()
            self.assertTrue(self.dictation.active)  # Nothing recorded after the release has arrived yet.
            self.say((0.1, 0.0))
            wait_for(lambda: self.paster.pasted)

    def test_waits_for_the_user_to_finish_the_word(self):
        self.start()
        with patch.object(dictation, "MAX_TAIL_SECONDS", 5):
            self.begin_quietly(1)
            self.say((1, 0.1))
            self.command("1 stop")
            for _ in range(5):
                settle()
                self.say((0.1, 0.1))
            self.assertTrue(self.dictation.active)
            self.say((0.3, 0.0))
            wait_for(lambda: self.paster.pasted)

    def test_never_waits_longer_than_the_maximum(self):
        self.start()
        with patch.object(dictation, "MAX_TAIL_SECONDS", 0.3):
            self.begin_quietly(1)
            self.say((1, 0.1))
            began = monotonic()
            self.end(1)
        self.assertGreater(monotonic() - began, 0.28)

    def test_parts_are_decoded_while_the_user_talks(self):
        answers = iter(["First part.", "Second part.", "The end."])
        self.start(lambda samples: self.heard.append(samples) or next(answers))
        self.begin_quietly(1)
        self.say((5, 0.1), (0.8, 0.0))
        wait_for(lambda: len(self.heard) == 1)
        self.say((6, 0.1), (0.8, 0.0))
        wait_for(lambda: len(self.heard) == 2)
        self.assertEqual(self.paster.pasted, [])
        self.say((1, 0.1))
        self.end(1)
        wait_for(lambda: self.paster.pasted == ["First part. Second part. The end."])
        padding = 3 * RATE // 4
        self.assertEqual(sum(samples.size for samples in self.heard) - padding,
                         round(14.1 * RATE))  # Everything recorded, exactly once.

    def test_a_pause_inside_a_sentence_does_not_end_it(self):
        for parts, joined in (((["We went."], "We went."), (["We went.", "", "and left."], "We went and left."),
                               (["We went.", "They left."], "We went. They left."),
                               (["Well...", "and so"], "Well... and so"), (["Why?", "and how?"], "Why? and how?"),
                               (["", ""], ""))):
            self.assertEqual(dictation.join_parts(parts), joined)

    def test_silence_after_the_last_part_is_not_decoded(self):
        self.start()
        self.begin_quietly(1)
        self.say((6, 0.1), (3, 0.0))
        wait_for(lambda: len(self.heard) == 1)
        self.end(1)
        wait_for(lambda: self.paster.pasted == ["hello"])
        self.assertEqual(len(self.heard), 1)

    def test_a_word_after_a_long_silence_is_kept(self):
        self.start()
        self.begin_quietly(1)
        self.say((6, 0.1), (20, 0.0), (0.2, 0.004), (0.3, 0.0))
        wait_for(lambda: len(self.heard) == 1)
        self.end(1)
        wait_for(lambda: self.paster.pasted == ["hello hello"])

    def test_cancel_drops_the_parts(self):
        self.start()
        self.begin_quietly(1)
        self.say((6, 0.1), (0.8, 0.0))
        wait_for(lambda: len(self.heard) == 1)
        self.end(1, "cancel")
        self.level = 0.1
        self.text = "next"
        self.dictate(2)
        wait_for(lambda: self.paster.pasted)
        self.assertEqual(self.paster.pasted, ["next"])

    def test_a_failed_part_decodes_the_whole_recording(self):
        answers = iter([RuntimeError("secret words"), "everything"])

        def decode(samples):
            self.heard.append(samples)
            answer = next(answers)
            if isinstance(answer, Exception):
                raise answer
            return answer

        self.start(decode)
        self.begin_quietly(1)
        self.say((6, 0.1), (0.8, 0.0))
        wait_for(lambda: len(self.heard) == 1)
        self.say((1, 0.1))
        self.end(1)
        wait_for(lambda: self.paster.pasted == ["everything"])
        self.assertGreater(self.heard[1].size, 7.8 * RATE)
        self.assertEqual(self.notices(), [])
        self.assertNotIn("secret words", self.errors.getvalue())

    def test_the_users_words_are_used_and_watched(self):
        self.write("dictation-words.txt", "hello\tHallo")
        self.start()
        with patch.object(self.dictation.corrections, "watch") as watch:
            self.dictate(1)
            wait_for(lambda: watch.called)
            self.assertEqual(self.paster.pasted, ["Hallo"])
            watch.assert_called_once_with("Hallo")
            self.paster.outcome = Outcome.COPIED
            self.dictate(2)
            wait_for(lambda: len(self.paster.pasted) == 2)
            settle()
            watch.assert_called_once()

    def test_cancel_discards(self):
        self.start()
        self.begin(1)
        self.end(1, "cancel")
        settle()
        self.assertEqual((self.heard, self.paster.pasted), ([], []))
        self.assertEqual(self.live.calls[-1], ("clear",))

    def test_state_left_from_last_session_is_ignored(self):
        self.command("7 recording")
        self.write("dictation-copy.txt", "3")
        self.start()
        settle()
        self.command("8 stop")  # Its recording was never seen.
        settle()
        self.command("half")
        settle()
        self.assertEqual(self.streams, [])
        self.dictate(9)
        wait_for(lambda: self.paster.pasted)
        settle()
        self.assertEqual(self.paster.copied, [])

    def test_new_recording_finishes_the_current_one(self):
        self.start()
        self.begin(1)
        self.begin(2)
        self.assertTrue(self.streams[0].closed)
        self.assertTrue(self.dictation.active)
        self.end(2)
        wait_for(lambda: len(self.paster.pasted) == 2)

    def test_another_id_ends_the_recording(self):
        """The file only holds the latest line, so this recording's own stop can be missed."""
        self.start()
        for ident, command in ((1, "cancel"), (3, "stop")):
            self.begin(ident)
            for unreadable in ("", "half", f"{ident + 1} canc"):
                self.command(unreadable)
                settle()
                self.assertTrue(self.dictation.active)
            self.command(f"{ident + 1} {command}")
            wait_for(lambda: self.streams[-1].closed and not self.dictation.active)
        wait_for(lambda: len(self.paster.pasted) == 2)
        settle()
        self.assertEqual((len(self.streams), len(self.heard)), (2, 2))

    def test_silence_is_not_decoded(self):
        self.level = 0.0005
        self.start()
        self.dictate(1)
        settle()
        self.assertEqual((self.heard, self.paster.pasted), ([], []))
        self.assertEqual(self.live.calls[-1], ("clear",))

    def test_empty_text_is_not_pasted(self):
        self.start()
        self.dictate(1)
        wait_for(lambda: self.paster.pasted)
        self.text = ""
        self.dictate(2)
        wait_for(lambda: len(self.heard) == 2)
        self.write("dictation-copy.txt", "1")
        wait_for(lambda: self.paster.copied)
        self.assertEqual((self.paster.pasted, self.paster.copied), (["hello"], ["hello"]))

    def test_second_recording_while_first_decodes(self):
        release = Event()
        answers = iter(["first", "second"])

        def decode(samples):
            release.wait(3)
            return next(answers)

        self.start(decode)
        self.dictate(1)
        self.dictate(2)
        self.assertEqual(self.paster.pasted, [])
        release.set()
        wait_for(lambda: len(self.paster.pasted) == 2)
        self.assertEqual(self.paster.pasted, ["first", "second"])

    def test_copy_last(self):
        self.start()
        self.dictate(1)
        wait_for(lambda: self.paster.pasted)
        self.write("dictation-copy.txt", "4")
        wait_for(lambda: self.paster.copied)
        settle()
        self.assertEqual(self.paster.copied, ["hello"])

    def test_available_flag(self):
        self.write("dictation-available.txt", "1")
        self.start()
        self.assertEqual(self.available(), "0")
        self.dictate(1)
        wait_for(lambda: self.available() == "1")

    def test_failed_paste_shows_notice_and_keeps_last(self):
        self.paster.outcome = Outcome.BLOCKED
        self.start()
        self.dictate(1)
        wait_for(lambda: ("notice", BLOCKED) in self.live.calls)
        self.paster.outcome = Outcome.COPIED
        self.dictate(2)
        wait_for(lambda: ("notice", COPIED) in self.live.calls)
        self.write("dictation-copy.txt", "1")
        wait_for(lambda: self.paster.copied == ["hello"])

    def notices(self):
        return [call[1] for call in self.live.calls if call[0] == "notice"]

    def test_failed_clipboard_says_where_the_words_are(self):
        self.start()
        for ident, error in enumerate((ValueError("The clipboard is busy."), OSError("Could not write")), 1):
            with self.subTest(error=type(error).__name__):
                self.paster.error = error
                self.dictate(ident)
                wait_for(lambda: self.notices() == [PASTE_FAILED] * ident)
        self.assertEqual(self.available(), "1")
        self.write("dictation-copy.txt", "1")
        wait_for(lambda: self.paster.copied == ["hello"])
        self.assertNotIn("hello", self.errors.getvalue())

    def test_failed_copy_shows_notice(self):
        self.start()
        self.dictate(1)
        wait_for(lambda: self.paster.pasted)
        errors = (ValueError("The clipboard is busy."), OSError("Could not write"), RuntimeError("secret words"))
        for ident, error in enumerate(errors, 1):
            with self.subTest(error=type(error).__name__):
                self.paster.copy_error = error
                self.write("dictation-copy.txt", str(ident))
                wait_for(lambda: self.notices() == [COPY_FAILED] * ident)
        self.assertNotIn("hello", self.errors.getvalue())
        self.assertNotIn("secret words", self.errors.getvalue())

    def test_failed_decode_keeps_working(self):
        answers = iter([RuntimeError("secret words"), "hello"])

        def decode(samples):
            answer = next(answers)
            if isinstance(answer, Exception):
                raise answer
            return answer

        self.start(decode)
        self.dictate(1)
        self.dictate(2)
        wait_for(lambda: self.paster.pasted == ["hello"])
        self.assertEqual(self.notices(), [FAILED])
        self.assertNotIn("secret words", self.errors.getvalue())

    def test_microphone_error_shows_notice(self):
        self.microphone_error = OSError("no microphone")
        self.start()
        self.command("1 recording")
        wait_for(lambda: ("notice", MICROPHONE) in self.live.calls)
        wait_for(lambda: not self.dictation.active)
        self.microphone_error = None
        self.dictate(2)
        wait_for(lambda: self.paster.pasted == ["hello"])
        self.assertEqual(self.live.calls.count(("notice", MICROPHONE)), 1)

    def test_text_never_reaches_disk(self):
        live = LiveTranscript(transcript_file(self.folder / "live-transcript.txt"), lambda: False, split_long_audio)
        self.addCleanup(live.close)
        self.start(live=live)
        self.dictate(1)
        wait_for(lambda: self.paster.pasted)
        settle()
        for path in self.folder.iterdir():
            self.assertNotIn(b"hello", path.read_bytes(), path.name)
        self.assertNotIn("hello", self.errors.getvalue())

    def test_works_without_a_preview(self):
        self.dictation = Dictation(self.folder, lambda: None, self.levels.append, self.paster, self.open_stream)
        self.paster.outcome = Outcome.COPIED
        self.dictation.start(self.decode, None)
        self.addCleanup(self.dictation.close)
        self.dictate(1)
        wait_for(lambda: self.paster.pasted == ["hello"])

    def test_close_discards_the_recording(self):
        self.start()
        self.begin(1)
        self.dictation.close()
        self.assertTrue(self.streams[0].closed)
        self.assertFalse(self.dictation.active)
        self.assertEqual((self.heard, self.paster.pasted), ([], []))

    def test_close_does_not_wait_for_a_decode_or_paste_after_it(self):
        started, release, done = Event(), Event(), Event()

        def decode(samples):
            started.set()
            release.wait(3)
            done.set()
            return "hello"

        self.start(decode)
        self.dictate(1)
        self.assertTrue(started.wait(3))
        began = monotonic()
        self.dictation.close()
        self.assertLess(monotonic() - began, 1)
        release.set()
        self.assertTrue(done.wait(3))
        settle()
        self.assertEqual(self.paster.pasted, [])


if __name__ == "__main__":
    unittest.main()
