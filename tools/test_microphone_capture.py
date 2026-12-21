import sys
from threading import Event
from time import monotonic
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import numpy as np

import speech_to_text as stt


class MicrophoneCaptureTest(unittest.TestCase):
    def test_windows_backend_selection(self):
        names = ["MME", "Windows DirectSound", "Windows WASAPI", "Windows WDM-KS", "ASIO"]
        sd = SimpleNamespace(
            query_devices=lambda device, kind: {"name": "Mic", "hostapi": device},
            query_hostapis=lambda index: {"name": names[index]},
            WasapiSettings=lambda **settings: settings,
        )
        with patch.object(stt.sys, "platform", "win32"):
            self.assertIsNone(stt.shared_microphone_settings(sd, 0))
            self.assertIsNone(stt.shared_microphone_settings(sd, 1))
            self.assertEqual(stt.shared_microphone_settings(sd, 2), {"exclusive": False, "auto_convert": True})
            for device in (3, 4):
                with self.subTest(backend=names[device]), self.assertRaisesRegex(ValueError, "shared microphone"):
                    stt.shared_microphone_settings(sd, device)

    def test_push_to_talk_releases_input_even_when_interrupting_a_reply(self):
        pressed = Event()
        opened = Event()
        closed = Event()
        finished = Event()
        transcripts = []
        events = []

        class FakeInput:
            def __init__(self, *, callback, **settings):
                self.callback = callback

            def __enter__(self):
                events.append("open")
                closed.clear()
                frames = np.ones((stt.RATE // 4, 1), dtype=np.float32)
                self.callback(frames, len(frames), None, SimpleNamespace(input_overflow=False))
                opened.set()
                return self

            def __exit__(self, *exc_info):
                events.append("close")
                opened.clear()
                closed.set()

        def on_status(status):
            if status == "Waiting for talk key" and not events:
                pressed.set()
            elif status == "Recording" and not transcripts:
                pressed.clear()

        def on_final(text):
            self.assertTrue(closed.is_set())
            transcripts.append(text)
            if len(transcripts) == 1:
                pressed.set()
                self.assertTrue(opened.wait(2), "mic did not open during the reply")
                pressed.clear()
                self.assertTrue(closed.wait(2), "mic stayed open during the reply after release")
            else:
                finished.set()

        sd = SimpleNamespace(InputStream=FakeInput, PortAudioError=OSError)
        recognizer = SimpleNamespace(create_stream=lambda: None)
        deadline = monotonic() + 6
        with (
            patch.dict(sys.modules, {"sounddevice": sd}),
            patch.object(stt, "shared_microphone_settings", return_value=None),
            patch.object(stt, "load_engine", return_value=(lambda samples: "hello", recognizer)),
        ):
            stt.listen(
                SimpleNamespace(engine="test"), on_final=on_final, on_status=on_status,
                input_controls=lambda: (None, False, 1, pressed.is_set(), False),
                should_stop=lambda: finished.is_set() or monotonic() >= deadline,
            )
        self.assertEqual(events, ["open", "close", "open", "close"])
        self.assertEqual(transcripts, ["hello", "hello"])
