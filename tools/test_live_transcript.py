from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from threading import Event
from time import monotonic, sleep
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import numpy as np

import live_transcript
from live_transcript import RATE, LiveTranscript, latest_samples, transcript_file
import speech_to_text as stt
import voice_chat


def wait_for(condition, seconds=3):
    deadline = monotonic() + seconds
    while not condition():
        if monotonic() > deadline:
            raise AssertionError("timed out")
        sleep(0.005)


class LiveTranscriptTest(unittest.TestCase):
    def setUp(self):
        self.published = []
        self.enabled = True

    def make(self, decode, load=None):
        live = LiveTranscript(lambda kind, text="": self.published.append((kind, text)), lambda: self.enabled,
                              stt.split_long_audio, load)
        live.decode = decode
        self.addCleanup(live.close)
        return live

    def test_preview_then_final_then_cleared(self):
        live = self.make(lambda audio: "hello there")
        with patch.object(live_transcript, "CLEAR_FINAL_SECONDS", 0.05):
            self.assertTrue(live.due())
            live.offer(np.ones(RATE, dtype=np.float32))
            wait_for(lambda: ("live", "hello there") in self.published)
            live.finish("Hello there.")
            wait_for(lambda: len(self.published) == 4)
        self.assertEqual(self.published, [("clear", ""), ("live", "hello there"), ("final", "Hello there."), ("clear", "")])

    def test_preview_finished_after_release_is_dropped(self):
        started, release = Event(), Event()

        def decode(audio):
            started.set()
            release.wait(3)
            return "stale"

        live = self.make(decode)
        live.offer(np.ones(RATE, dtype=np.float32))
        self.assertTrue(started.wait(3))
        self.assertFalse(live.due())
        live.hold()
        live.finish("Final.")
        release.set()
        wait_for(live.due)
        self.assertNotIn(("live", "stale"), self.published)

    def test_long_recording_decodes_only_its_end_again(self):
        sizes = []

        def decode(audio):
            sizes.append(audio.size)
            return f"part{len(sizes)}"

        live = self.make(decode)
        chunks = [np.ones(RATE, dtype=np.float32) for _ in range(60)]
        live.offer(latest_samples(chunks, 60 * RATE, live.settled))
        wait_for(live.due)
        first = len(sizes)
        self.assertLessEqual(max(sizes), live_transcript.SETTLE_SAMPLES + RATE)
        self.assertGreaterEqual(live.settled, 48 * RATE)
        tail = latest_samples(chunks, 60 * RATE, live.settled)
        self.assertEqual(tail.size, 60 * RATE - live.settled)
        live.offer(tail)
        wait_for(live.due)
        self.assertEqual(len(sizes), first + 1)
        self.assertEqual(self.published[-1][1].split()[:first - 1], [f"part{i}" for i in range(1, first)])

    def test_settling_never_takes_words_off_the_screen(self):
        live = self.make(lambda audio: "word " * (audio.size // RATE))
        for seconds in range(1, 40):
            live.offer(np.ones((seconds * RATE) - live.settled, dtype=np.float32))
            wait_for(lambda: not live._busy)
        lengths = [len(text.split()) for kind, text in self.published if kind == "live"]
        self.assertGreater(live.settled, 0)
        self.assertGreaterEqual(min(b - a for a, b in zip(lengths, lengths[1:])), -1)

    def test_turning_it_off_removes_the_text(self):
        live = self.make(lambda audio: "words")
        live.offer(np.ones(RATE, dtype=np.float32))
        wait_for(lambda: ("live", "words") in self.published)
        self.enabled = False
        wait_for(lambda: not live.due() and self.published[-1] == ("clear", ""))
        live.finish("Not shown.")
        self.assertEqual(self.published[-1], ("clear", ""))

    def test_empty_and_short_audio_keep_the_text(self):
        answers = iter(["words", ""])
        live = self.make(lambda audio: next(answers))
        for _ in range(2):
            wait_for(live.due)
            live.offer(np.ones(RATE, dtype=np.float32), "before")
        wait_for(live.due)
        live.offer(np.ones(RATE // 2, dtype=np.float32))
        self.assertEqual(self.published[1:], [("live", "before words")] * 2)

    def test_failed_preview_stops_quietly(self):
        def load():
            raise RuntimeError("no model")

        live = self.make(None, load)
        with patch.object(live_transcript, "print", create=True):
            live.offer(np.ones(RATE, dtype=np.float32))
            wait_for(lambda: live._failed and not live._busy)
        self.assertFalse(live.due())

    def test_notice_shows_with_preview_off(self):
        live = self.make(lambda audio: "words")
        with patch.object(live_transcript, "CLEAR_FINAL_SECONDS", 0.05):
            live.finish("Older.")
        self.enabled = False
        live._next_check = 0.0
        with patch.object(live_transcript, "CLEAR_FINAL_SECONDS", 0.3):
            live.notice("Microphone unavailable.")
            sleep(0.15)  # The older final text would have been cleared by now.
            self.assertFalse(live.due())
            self.assertEqual(self.published[-1], ("notice", "Microphone unavailable."))
            wait_for(lambda: self.published[-1] == ("clear", ""))

    def test_file(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "live-transcript.txt"
            publish = transcript_file(path)
            publish("live", "caf\u00e9\nau lait")
            header, text = path.read_text(encoding="utf-8").splitlines()
            self.assertEqual((header.split()[1], text), ("live", "caf\u00e9 au lait"))
            publish("clear")
            self.assertNotIn("caf", path.read_text(encoding="utf-8"))
            self.assertEqual(len(list(Path(folder).iterdir())), 1)

    def test_voice_chat_setting_and_separate_recognizer(self):
        with TemporaryDirectory() as folder, patch.object(voice_chat, "VOICE_DIR", Path(folder)):
            for engine, separate in (("parakeet", False), (stt.FLUID_SPEECH_PRO, True)):
                (Path(folder) / "show-transcript.txt").write_text("off\n")
                live = voice_chat.live_transcript(SimpleNamespace(engine=engine), lambda: False)
                self.assertEqual(live.load is not None, separate)
                self.assertFalse(live.due())
                if separate:
                    live.load = lambda: (lambda audio: "loaded early")
                (Path(folder) / "show-transcript.txt").write_text("on\n")
                wait_for(live.due)
                self.assertEqual(live.decode is not None, separate)
                live.close()

    def test_push_to_talk_shows_words_before_release(self):
        pressed, finished = Event(), Event()
        pressed.set()
        transcripts = []

        class FakeInput:
            def __init__(self, *, callback, **settings):
                self.callback = callback

            def __enter__(self):
                for _ in range(8):
                    self.callback(np.ones((RATE // 4, 1), dtype=np.float32), RATE // 4, None,
                                  SimpleNamespace(input_overflow=False))
                return self

            def __exit__(self, *exc_info):
                pass

        def publish(kind, text=""):
            self.published.append((kind, text))
            if kind == "live":
                pressed.clear()

        def on_final(text):
            transcripts.append(text)
            finished.set()

        live = LiveTranscript(publish, lambda: True, stt.split_long_audio)
        sd = SimpleNamespace(InputStream=FakeInput, PortAudioError=OSError)
        deadline = monotonic() + 6
        with (
            patch.dict(sys.modules, {"sounddevice": sd}),
            patch.object(stt, "shared_microphone_settings", return_value=None),
            patch.object(stt, "load_engine", return_value=(lambda samples: "hello",
                                                           SimpleNamespace(create_stream=lambda: None))),
        ):
            stt.listen(SimpleNamespace(engine="test"), on_final=on_final, live=live,
                       input_controls=lambda: (None, False, 1, pressed.is_set(), False),
                       should_stop=lambda: finished.is_set() or monotonic() >= deadline)
        self.assertEqual(transcripts, ["hello"])
        kinds = [kind for kind, _ in self.published]
        self.assertLess(kinds.index("live"), kinds.index("final"))
        self.assertEqual(kinds[-1], "clear")


if __name__ == "__main__":
    unittest.main()
