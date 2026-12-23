import io
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from threading import Event, Lock, Thread, current_thread
from time import monotonic, sleep
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import numpy as np

import dictation
from dictation import Dictation
from paste_text import Outcome
import speech_to_text as stt
import system_audio
import voice_chat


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

            def start(self):
                events.append("open")
                closed.clear()
                frames = np.ones((stt.RATE // 4, 1), dtype=np.float32)
                self.callback(frames, len(frames), None, SimpleNamespace(input_overflow=False))
                opened.set()

            def stop(self):
                pass

            def close(self):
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


def wait_for(condition, seconds=3):
    deadline = monotonic() + seconds
    while not condition():
        if monotonic() > deadline:
            raise AssertionError("timed out")
        sleep(0.005)


class Room:
    """One voice that every open microphone hears. Its level says who was meant to hear it."""

    def __init__(self):
        self.level = 0.0
        self.streams = []
        self.lock = Lock()
        self.closed = Event()
        self.paused = Event()  # Set while no driver has a block ready.
        self.thread = Thread(target=self._feed, daemon=True)
        self.thread.start()

    def _feed(self):
        while not self.closed.wait(0.005):
            if self.paused.is_set():
                continue
            block = np.full((512, 1), self.level, dtype=np.float32)
            with self.lock:
                for stream in self.streams:
                    stream.callback(block, len(block), None, SimpleNamespace(input_overflow=False))

    def close(self):
        self.closed.set()
        self.thread.join()


class RoomStream:
    def __init__(self, room, *, callback, **settings):
        self.room, self.callback = room, callback

    def start(self):
        with self.room.lock:
            self.room.streams.append(self)

    def stop(self):
        with self.room.lock:
            if self in self.room.streams:
                self.room.streams.remove(self)

    close = stop

    def __enter__(self):
        self.start()
        return self

    def __exit__(self, *exc_info):
        self.stop()


class StreamingRecognizer:
    """Hands-free recognizer whose text names every level it heard; three silent blocks end an utterance."""

    def __init__(self):
        self.gate = Event()
        self.gate.set()
        self.blocked = Event()

    def create_stream(self):
        stream = SimpleNamespace(levels=set(), silent=0, ready=False)

        def accept_waveform(rate, samples):
            level = round(float(samples.max()), 1)
            if level:
                stream.levels.add(level)
            stream.silent = 0 if level else stream.silent + 1
            stream.ready = True

        stream.accept_waveform = accept_waveform
        return stream

    def is_ready(self, stream):
        return stream.ready

    def decode_stream(self, stream):
        if not self.gate.is_set():
            self.blocked.set()
            self.gate.wait(3)
        stream.ready = False

    def get_result(self, stream):
        return " ".join(["heard", *map(str, sorted(stream.levels))]) if stream.levels else ""

    def is_endpoint(self, stream):
        return bool(stream.levels) and stream.silent >= 3

    def reset(self, stream):
        stream.levels.clear()


class Paster:
    def __init__(self):
        self.pasted = []

    def paste(self, text):
        self.pasted.append(text)
        return Outcome.PASTED


class Live:
    """Records which thread did what to the preview."""
    load = decode = None
    settled = 0

    def __init__(self):
        self.calls = []

    def _record(self, name):
        self.calls.append((current_thread().name, name))

    def on(self):
        return True

    def due(self):
        return False

    def offer(self, audio, before=None):
        self._record("offer")

    def show(self, text):
        self._record("show")

    def hold(self):
        self._record("hold")

    def finish(self, text):
        self._record("finish")

    def notice(self, text):
        self._record("notice")

    def clear(self):
        self._record("clear")

    def close(self):
        self._record("close")


class DictationBesideConversationTest(unittest.TestCase):
    def setUp(self):
        folder = self.enterContext(TemporaryDirectory())
        self.folder = Path(folder)
        self.room = Room()
        self.addCleanup(self.room.close)
        self.recognizer = StreamingRecognizer()
        self.paster = Paster()
        self.mode, self.key, self.is_muted, self.system = 0, False, False, False
        self.final, self.statuses, self.hers, self.levels = [], [], [], []
        self.reply = Event()  # Cleared to keep her replying.
        self.reply.set()
        self.stop = Event()
        self.ident = 0
        self.enterContext(patch.object(dictation, "TAIL_SECONDS", 0.02))
        self.enterContext(patch("sys.stderr", new_callable=io.StringIO))
        self.enterContext(patch("sys.stdout", new_callable=io.StringIO))

        def her_stream(**settings):
            self.hers.append(RoomStream(self.room, **settings))
            return self.hers[-1]

        sd = SimpleNamespace(InputStream=her_stream, PortAudioError=OSError)
        self.enterContext(patch.dict(sys.modules, {"sounddevice": sd}))
        self.enterContext(patch.object(stt, "shared_microphone_settings", return_value=None))
        self.enterContext(patch.object(
            stt, "load_engine", return_value=(lambda samples: f"dictated {samples.max():.1f}", self.recognizer)))
        self.dictation = Dictation(self.folder, lambda: None, lambda level: None, self.paster,
                                   lambda device, callback: RoomStream(self.room, callback=callback))

    def listen(self, live=None):
        def on_final(text):
            self.final.append(text)
            self.reply.wait(3)

        thread = Thread(name="listener", daemon=True, target=stt.listen, args=(SimpleNamespace(engine="test", json=False),),
                        kwargs=dict(on_final=on_final, on_status=self.statuses.append, live=live, on_meter=self.levels.append,
                                    input_controls=lambda: (None, self.is_muted, self.mode, self.key, self.system),
                                    should_stop=self.stop.is_set, dictation=self.dictation))

        def finish():
            self.reply.set()
            self.recognizer.gate.set()
            self.stop.set()
            thread.join(3)
            self.assertFalse(thread.is_alive())

        thread.start()
        self.addCleanup(finish)
        wait_for(lambda: self.statuses)

    def her_mic_open(self):
        return any(stream in self.room.streams for stream in self.hers)

    def say(self, level, seconds=0.1):
        self.room.level = level
        sleep(seconds)
        self.room.level = 0.0
        sleep(0.1)

    def command(self, word):
        (self.folder / "dictation.txt").write_text(f"{self.ident} {word}\n", encoding="utf-8")

    def start_dictating(self):
        self.ident += 1
        self.command("recording")
        wait_for(lambda: self.dictation.active)

    def dictate(self):
        self.start_dictating()
        self.finish_dictating()

    def finish_dictating(self):
        self.room.level = 0.5
        sleep(0.15)
        self.room.level = 0.0
        sleep(0.02)
        self.command("stop")
        wait_for(lambda: not self.dictation.active)
        sleep(0.15)

    def test_dictation_records_during_a_reply(self):
        self.listen()
        self.reply.clear()
        self.say(0.2)
        wait_for(lambda: self.final)
        self.dictate()
        wait_for(lambda: self.paster.pasted)
        self.assertEqual(self.paster.pasted, ["dictated 0.5"])
        self.assertFalse(self.reply.is_set())
        self.reply.set()
        self.say(0.3)
        wait_for(lambda: len(self.final) == 2)
        self.assertEqual(self.final, ["heard 0.2", "heard 0.3"])

    def test_dictation_is_not_sent_to_her(self):
        self.listen()
        self.room.level = 0.2  # She is mid-sentence when dictation begins.
        wait_for(lambda: "Transcribing speech" in self.statuses)
        self.dictate()
        wait_for(lambda: self.paster.pasted)
        self.assertEqual(self.final, [])
        self.say(0.3)
        wait_for(lambda: self.final)
        self.assertEqual(self.final, ["heard 0.3"])
        self.assertIn("Microphone muted", self.statuses)

    def test_dictation_during_a_blocked_decode_is_not_sent_to_her(self):
        # The listener cannot poll, so it never sees `active`; only her callback does.
        self.listen()
        self.recognizer.gate.clear()
        self.room.level = 0.2
        self.assertTrue(self.recognizer.blocked.wait(2))
        self.dictate()
        self.assertEqual(self.paster.pasted, [], "both threads used the recognizer at once")
        self.recognizer.gate.set()
        wait_for(lambda: self.paster.pasted)
        sleep(0.1)
        self.say(0.3)
        wait_for(lambda: self.final)
        self.assertEqual(self.final, ["heard 0.3"])

    def test_dictation_works_with_microphone_muted(self):
        self.is_muted = True
        self.listen()
        self.dictate()
        wait_for(lambda: self.paster.pasted)
        self.assertEqual(self.paster.pasted, ["dictated 0.5"])
        self.assertEqual((self.hers, self.final), ([], []))

    def press_and_say(self, level):
        self.key = True
        wait_for(self.her_mic_open)
        self.say(level)

    def release(self):
        self.key = False
        wait_for(lambda: not self.her_mic_open())
        sleep(0.05)

    def test_dictation_drops_her_push_to_talk_recording(self):
        self.mode = 1
        self.listen()
        self.press_and_say(0.2)
        self.dictate()  # Her key, or toggle, stays on throughout.
        self.release()
        self.assertEqual(self.final, [])
        self.press_and_say(0.3)
        self.release()
        wait_for(lambda: self.final)
        self.assertEqual(self.final, ["dictated 0.3"])

    def test_dictation_drops_a_recording_that_interrupted_her_reply(self):
        self.mode = 1
        self.listen()
        self.reply.clear()
        self.press_and_say(0.2)
        self.release()
        wait_for(lambda: self.final)
        self.press_and_say(0.4)
        # The reply's watcher closes her mic before the driver delivers another block.
        self.room.paused.set()
        self.start_dictating()
        wait_for(lambda: not self.her_mic_open())
        self.room.paused.clear()
        self.finish_dictating()
        self.key = False
        self.reply.set()
        sleep(0.1)
        self.assertEqual(self.final, ["dictated 0.2"])
        self.press_and_say(0.3)
        sleep(0.1)  # A recording left marked as released would be sent with the key still down.
        self.assertEqual(self.final, ["dictated 0.2"])
        self.release()
        wait_for(lambda: len(self.final) == 2)
        self.assertEqual(self.final, ["dictated 0.2", "dictated 0.3"])

    def test_listener_leaves_dictations_preview_alone(self):
        live = Live()
        self.listen(live)
        self.assertIsNotNone(live.decode)
        self.room.level = 0.2
        wait_for(lambda: ("listener", "show") in live.calls)
        start = len(live.calls)
        self.dictate()
        wait_for(lambda: self.paster.pasted)
        sleep(0.1)
        listeners = [name for thread, name in live.calls[start:] if thread == "listener"]
        self.assertEqual(listeners, [])
        self.assertIn(("dictation-delivery", "finish"), live.calls)

    def test_computer_audio_is_still_heard_while_dictating(self):
        self.system = True
        with patch.object(system_audio, "SystemAudioStream",
                          lambda **settings: RoomStream(self.room, callback=settings["callback"])):
            self.listen()
            self.start_dictating()
            sleep(0.05)
            self.levels.clear()
            self.say(0.2)
            wait_for(lambda: self.final)
            self.assertEqual(set(self.levels) - {None}, set(), "her meter wrote over dictation's")
            self.command("stop")
            wait_for(lambda: self.paster.pasted)
        self.assertEqual(self.final, ["heard 0.2"])


class PortAudio:
    """Records constructs and closes that ran at the same time; the real library is not thread-safe."""

    def __init__(self, room):
        self.room = room
        self.guard = Lock()
        self.busy = None
        self.overlaps, self.threads = [], set()
        self.hang = None  # A thread name whose next open does not return until `release` is set.
        self.hung, self.release = Event(), Event()

    def call(self, what):
        name = current_thread().name
        with self.guard:
            self.threads.add(name)
            if self.busy:
                self.overlaps.append((self.busy, (name, what)))
            self.busy = (name, what)
        if what == "open" and name == self.hang:
            self.hung.set()
            self.release.wait(10)
        sleep(0.15)  # Longer than the listener takes to notice `active`.
        with self.guard:
            self.busy = None

    def stream(self, **settings):
        self.call("open")
        audio = self

        class Stream(RoomStream):
            def close(self):
                self.stop()
                audio.call("close")

            def __exit__(self, *exc_info):
                self.close()  # As sounddevice does.

        return Stream(self.room, **settings)


class DictationStreamLockTest(unittest.TestCase):
    def setUp(self):
        folder = self.enterContext(TemporaryDirectory())
        self.folder = Path(folder)
        self.room = Room()
        self.addCleanup(self.room.close)
        self.audio = PortAudio(self.room)
        self.stop = Event()
        self.enterContext(patch.object(dictation, "TAIL_SECONDS", 0.02))
        self.errors = self.enterContext(patch("sys.stderr", new_callable=io.StringIO))
        sd = SimpleNamespace(InputStream=self.audio.stream, PortAudioError=ConnectionError)
        self.enterContext(patch.dict(sys.modules, {"sounddevice": sd}))
        for module in (stt, dictation):
            self.enterContext(patch.object(module, "shared_microphone_settings", return_value=None))
        self.enterContext(patch.object(
            stt, "load_engine", return_value=(lambda samples: "words", StreamingRecognizer())))
        self.dictation = Dictation(self.folder, lambda: None, lambda level: None, Paster())

    def listen(self):
        statuses = []
        self.listener = Thread(name="listener", daemon=True, target=stt.listen,
                               args=(SimpleNamespace(engine="test", json=False),),
                               kwargs=dict(on_final=lambda text: None, on_status=statuses.append,
                                           input_controls=lambda: (None, False, 0, False, False),
                                           should_stop=self.stop.is_set, dictation=self.dictation))

        def finish():
            self.audio.release.set()
            self.stop.set()
            self.listener.join(5)
            for thread in self.dictation._threads:
                thread.join(5)

        self.listener.start()
        self.addCleanup(finish)
        wait_for(lambda: statuses)

    def command(self, content):
        (self.folder / "dictation.txt").write_text(content + "\n", encoding="utf-8")

    def test_streams_are_never_opened_or_closed_at_the_same_time(self):
        self.listen()
        for ident in range(1, 4):
            self.command(f"{ident} recording")
            wait_for(lambda: self.dictation.active)
            sleep(0.2)
            self.command(f"{ident} stop")
            wait_for(lambda: not self.dictation.active)
            sleep(0.2)
        self.stop.set()
        self.listener.join(5)
        self.assertEqual(self.audio.overlaps, [])
        self.assertEqual(self.audio.threads, {"listener", "dictation-capture"})

    def test_a_hung_open_does_not_hang_the_conversation_or_its_exit(self):
        self.listen()
        self.audio.hang = "dictation-capture"
        with patch.object(stt, "STREAM_LOCK_SECONDS", 0.2), patch.object(dictation, "CLOSE_SECONDS", 0.5):
            self.command("1 recording")
            self.assertTrue(self.audio.hung.wait(2))
            sleep(0.4)
            started = monotonic()
            self.stop.set()
            self.listener.join(3)
            self.assertFalse(self.listener.is_alive())
            self.assertLess(monotonic() - started, 2)
        self.assertEqual(self.audio.overlaps, [])
        self.assertIn("Could not close the microphone", self.errors.getvalue())


class SplittingDetector:
    """A voice detector that splits the first speech it hears, then keeps the listener busy until `resume`."""

    def __init__(self):
        self.segments, self.split = [], False
        self.busy, self.resume = Event(), Event()

    def accept_waveform(self, samples):
        if samples.max() and not self.split:
            self.split = True
            self.segments.append(np.full(stt.MAX_SPEECH_SECONDS * stt.RATE, samples.max(), dtype=np.float32))

    def empty(self):
        if self.split and not self.segments and not self.busy.is_set():
            self.busy.set()
            self.resume.wait(3)
        return not self.segments

    @property
    def front(self):
        return SimpleNamespace(samples=self.segments[0])

    def pop(self):
        self.segments.pop(0)

    def is_speech_detected(self):
        return False

    def reset(self):
        self.segments.clear()


class DictationSplitSpeechTest(unittest.TestCase):
    def test_held_split_speech_is_not_sent_after_a_dictation(self):
        room = Room()
        self.addCleanup(room.close)
        vad = SplittingDetector()
        final, stop = [], Event()
        fake = SimpleNamespace(active=False, start=lambda decode, live: None, close=lambda: None)
        sherpa = SimpleNamespace(
            VadModelConfig=lambda: SimpleNamespace(silero_vad=SimpleNamespace(window_size=512)),
            VoiceActivityDetector=lambda config, buffer_size_in_seconds: vad)
        sd = SimpleNamespace(InputStream=lambda **settings: RoomStream(room, **settings), PortAudioError=OSError)
        self.enterContext(patch.dict(sys.modules, {"sounddevice": sd, "sherpa_onnx": sherpa}))
        self.enterContext(patch("sys.stderr", new_callable=io.StringIO))
        self.enterContext(patch.object(stt, "shared_microphone_settings", return_value=None))
        self.enterContext(patch.object(stt, "model_file", return_value="vad"))
        self.enterContext(patch.object(stt, "load_engine", return_value=(lambda samples: "half a sentence", None)))
        self.enterContext(patch.object(stt, "CONTINUE_GRACE_SECONDS", 0.05))
        listener = Thread(daemon=True, target=stt.listen, args=(SimpleNamespace(engine="test", models=Path()),),
                          kwargs=dict(on_final=final.append, input_controls=lambda: (None, False, 0, False, False),
                                      should_stop=stop.is_set, dictation=fake))

        def finish():
            vad.resume.set()
            stop.set()
            listener.join(3)

        listener.start()
        self.addCleanup(finish)
        wait_for(lambda: room.streams)
        room.level = 0.2
        self.assertTrue(vad.busy.wait(2))
        fake.active = True  # A whole dictation passes while the listener is busy.
        sleep(0.15)
        fake.active = False
        room.level = 0.0
        vad.resume.set()
        sleep(0.3)
        self.assertEqual(final, [])


class DictationLifetimeTest(unittest.TestCase):
    def run_listen(self, dictation_object, live, should_stop):
        sd = SimpleNamespace(PortAudioError=ConnectionError)
        recognizer = SimpleNamespace(create_stream=lambda: None)
        with (
            patch.dict(sys.modules, {"sounddevice": sd}),
            patch.object(stt, "load_engine", return_value=(lambda samples: "", recognizer)),
        ):
            stt.listen(SimpleNamespace(engine="test"), on_final=lambda text: None, live=live,
                       input_controls=lambda: (None, True, 0, False, False),
                       should_stop=should_stop, dictation=dictation_object)

    def test_dictation_is_closed_before_the_preview_on_every_exit(self):
        for error in (None, RuntimeError, KeyboardInterrupt):
            with self.subTest(error=error):
                order = []
                live = Live()
                live.close = lambda: order.append("live")
                fake = SimpleNamespace(active=False, start=lambda decode, live: order.append("start"),
                                       close=lambda: order.append("dictation"))

                def should_stop():
                    if error:
                        raise error("stop")
                    return True

                if error is RuntimeError:
                    with self.assertRaises(RuntimeError):
                        self.run_listen(fake, live, should_stop)
                else:
                    self.run_listen(fake, live, should_stop)
                self.assertEqual(order, ["start", "dictation", "live"])

    def test_conversation_continues_when_dictation_cannot_start(self):
        polls = []

        def start(decode, live):
            raise RuntimeError("no threads")

        fake = SimpleNamespace(active=True, start=start, close=lambda: None)
        with patch("sys.stderr", new_callable=io.StringIO) as errors:
            self.run_listen(fake, None, lambda: polls.append(1) or len(polls) > 2)
        self.assertEqual(len(polls), 3)
        self.assertIn("Dictation unavailable", errors.getvalue())

    def test_she_waits_and_shows_that_the_user_is_dictating(self):
        made, statuses, handed = [], [], {}

        class Chat:
            stdin = SimpleNamespace(close=lambda: None)

            def __enter__(self):
                return self

            def __exit__(self, *exc_info):
                pass

            def poll(self):
                return None

            def wait(self, timeout):
                return 0

        def make(directory, device, on_meter):
            made.append(SimpleNamespace(active=False, device=device, on_meter=on_meter))
            return made[-1]

        def listen(args, **kwargs):
            handed.update(kwargs)
            report, status = kwargs["on_idle"], kwargs["on_status"]
            self.assertEqual((made[0].device(), made[0].on_meter), (4, meter))
            finished.put({"run_id": "1"})
            made[0].active = True
            self.assertIsNone(report())
            status("Microphone muted")
            made[0].active = False
            status("Microphone muted")
            self.assertEqual(finished.qsize(), 1)  # The report is still waiting for its turn.

        finished = voice_chat.Queue()
        meter = object()
        with (
            patch.object(voice_chat.subprocess, "Popen", return_value=Chat()),
            patch.object(voice_chat, "Dictation", make),
            patch.object(voice_chat, "listen", listen),
            patch.object(voice_chat, "live_transcript", lambda args, cancelled: None),
            patch.object(voice_chat, "set_voice_status", statuses.append),
            patch.object(voice_chat, "read_voice_settings", lambda: voice_chat.VoiceSettings(device=4)),
        ):
            voice_chat.converse(SimpleNamespace(text=None, engine="test"), [], {}, None, finished, {4: "Mic"},
                                meter, None, None, lambda event: None)
        self.assertEqual(statuses, ["Dictating", "Microphone muted"])
        self.assertIs(handed["dictation"], made[0])


if __name__ == "__main__":
    unittest.main()
