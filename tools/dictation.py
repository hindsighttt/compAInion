"""Record while the dictation shortcut is down and type the words into the app in front.

The app writes the control files; only flags go back, and words the user corrected (correction_watch.py).
The dictated text stays in this process and is never logged.
"""

from pathlib import Path
from queue import Queue
import sys
from threading import Event, Lock, Thread
from time import monotonic

import numpy as np

from common import replace_file
from correction_watch import CorrectionWatch
from dictation_words import DictationWords
from live_transcript import latest_samples
from paste_text import Outcome, Paster
from speech_pauses import SpeechPauses
from speech_to_text import RATE, close_stream, decode_long, shared_microphone_settings, stream_lock

if sys.platform == "win32":
    import msvcrt
else:
    import fcntl

POLL_SECONDS = 0.02
# The last word is often still being said when the key comes up, so recording goes on for this long: shorter when
# the user had already stopped talking, longer while they still are.
MIN_TAIL_SECONDS = 0.04
TAIL_SECONDS = 0.2
MAX_TAIL_SECONDS = 0.6
# close() waits this long for a paste in progress, which may itself be waiting 2 s for modifier keys.
CLOSE_SECONDS = 2.2
PASTE_KEYS = "Cmd+V" if sys.platform == "darwin" else "Ctrl+V"
COPIED = f"Nothing to paste into. Your words are copied, press {PASTE_KEYS}."
BLOCKED = f"Couldn't paste here. Your words are copied, press {PASTE_KEYS}."
NOT_ALLOWED = (f"Your words are copied, press {PASTE_KEYS}. To have them typed, allow compAInion under System Settings, "
               "Privacy & Security, Accessibility.")
MICROPHONE = "Microphone unavailable."
PASTE_FAILED = ("Couldn't paste. Click the menu bar icon to copy your words." if sys.platform == "darwin"
                else "Couldn't paste. Right-click the tray icon to copy your words.")
FAILED = "Dictation failed."
COPY_FAILED = "Couldn't copy your words. Try again."
COPY_LAST = object()  # A job for the delivery thread, which alone touches the clipboard.


def open_microphone(device, callback):
    """A shared stream that is not started yet, so it does not take the microphone from anyone."""
    import sounddevice as sd

    with stream_lock():
        return sd.InputStream(device=device, samplerate=RATE, channels=1, dtype="float32", latency="low",
                              blocksize=512, callback=callback, extra_settings=shared_microphone_settings(sd, device))


class Recording:
    def __init__(self, ident):
        self.ident = ident
        self.stream = None
        self.chunks = []
        self.counted = 0  # Chunks already measured and included in `samples`.
        self.samples = 0
        self.pauses = SpeechPauses()
        self.queued = 0  # Samples handed over in parts while the user is still talking.
        self.released_at = None
        self.released_samples = 0
        self.cancelled = False
        self.texts = []  # Of the parts. Owned by the delivery thread, like `failed`.
        self.failed = False

    def callback(self, audio, frames, timing, status):
        self.chunks.append(audio[:, 0].copy())

    def release(self):
        """The shortcut came up."""
        self.released_at = monotonic()
        self.released_samples = self.samples + sum(chunk.size for chunk in self.chunks[self.counted:])

    def complete(self):
        if self.released_at is None:
            return False
        waited = monotonic() - self.released_at
        if waited >= TAIL_SECONDS:
            return waited >= MAX_TAIL_SECONDS or not self.pauses.talking
        return self.pauses.finished and self.samples - self.released_samples >= MIN_TAIL_SECONDS * RATE


def silent(audio):
    return audio.size < RATE // 8 or float(np.sqrt(np.mean(audio * audio))) < 0.001


def join_parts(texts):
    joined = ""
    for text in filter(None, texts):
        # The recognizer ends every part like a sentence, also when the user only stopped to think.
        if text[0].islower() and joined.endswith(".") and not joined.endswith(".."):
            joined = joined[:-1]
        joined = f"{joined} {text}".strip()
    return joined


class SessionLock:
    """Held by the one voice session that dictates. All of them read the same files, so each would paste the words.

    The system lets go of it when the process ends, however it ends."""

    def __init__(self, path):
        self.path = path
        self.file = None
        self.held = False

    def acquire(self):
        if not self.held:
            try:
                self.file = self.file or open(self.path, "ab")
                if sys.platform == "win32":
                    self.file.seek(1 << 30)  # A locked byte can't be read, so not one a program reading the file would reach.
                    msvcrt.locking(self.file.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    fcntl.flock(self.file, fcntl.LOCK_EX | fcntl.LOCK_NB)  # Programs started from here don't get the file.
                self.held = True
            except OSError:  # Another session has it.
                pass
        return self.held

    def release(self):
        if self.file:
            self.file.close()
        self.file, self.held = None, False


class Dictation:
    def __init__(self, directory: Path, device, on_meter, paster=None, open_stream=None, corrections=None):
        """`device()` returns the microphone index, or None for the default one."""
        self.directory = Path(directory)
        self.device = device
        self.on_meter = on_meter
        self.paster = paster or Paster()
        self.open_stream = open_stream or open_microphone
        self.words = DictationWords(self.directory / "dictation-words.txt")
        self.corrections = corrections or CorrectionWatch(self.directory)
        self._session = SessionLock(self.directory / "dictation.lock")
        self._active = False
        self._closed = Event()
        self._pasting = Lock()
        self._jobs = Queue()
        self._threads = []
        self._recording = None  # Owned by the capture thread.
        self._last = ""  # Owned by the delivery thread.

    def start(self, decode, live) -> None:
        """`decode` must be safe to call from several threads. `live` may be None."""
        self._decode, self._live = decode, live
        if self._session.acquire():
            self._set_available(False)
        self._skip_requests()
        self._threads = [Thread(target=self._capture, name="dictation-capture", daemon=True),
                         Thread(target=self._deliver, name="dictation-delivery", daemon=True)]
        for thread in self._threads:
            thread.start()

    @property
    def active(self) -> bool:
        return self._active

    def close(self) -> None:
        self._closed.set()
        self.corrections.close()
        if not self._threads:
            return
        capture, delivery = self._threads
        self._jobs.put(None)
        capture.join(CLOSE_SECONDS)
        # Let a paste that already started finish. No other can start once `_closed` is set.
        if self._pasting.acquire(timeout=CLOSE_SECONDS):
            self._pasting.release()
        delivery.join(0.1)  # A decode in progress is left behind; its text is dropped.

    def _read(self, name):
        try:
            return (self.directory / name).read_text(encoding="utf-8").split()
        except (OSError, ValueError):  # Missing, being replaced, or half a character.
            return []

    def _skip_requests(self):
        """Whatever the files already say was meant for another session."""
        self._seen = self._command()[0]
        self._seen_copy = self._copy_request()

    def _command(self):
        fields = self._read("dictation.txt")
        if len(fields) == 2 and fields[0].isdecimal():
            return int(fields[0]), fields[1]
        return None, None

    def _copy_request(self):
        fields = self._read("dictation-copy.txt")
        return int(fields[0]) if len(fields) == 1 and fields[0].isdecimal() else None

    def _set_available(self, available):
        try:
            # The app may be reading it.
            replace_file(self.directory / "dictation-available.txt", f"{int(available)}\n", attempts=10)
        except OSError as error:
            print(f"Could not update the dictation menu: {error}", file=sys.stderr, flush=True)

    def _capture(self):
        while not self._closed.wait(POLL_SECONDS):
            if not self._session.held:
                if not self._session.acquire():
                    continue
                self._skip_requests()  # The session that had it has ended, and did these.
                self._set_available(False)
            try:
                self._poll()
            except Exception as error:
                print(f"Dictation recording failed: {type(error).__name__}: {error}", file=sys.stderr, flush=True)
                self._discard()
        self._discard()
        self._session.release()

    def _poll(self):
        copy = self._copy_request()
        if copy is not None and copy != self._seen_copy:
            self._seen_copy = copy
            self._jobs.put(COPY_LAST)
        ident, command = self._command()
        recording = self._recording
        if command == "recording" and ident != self._seen:
            self._seen = ident
            if recording:
                self._finish(replaced=True)
            self._begin(ident)
        elif recording and command in ("stop", "cancel"):
            # Another id means this recording's own stop was overwritten before it was read, so it is over.
            if command == "cancel" and ident == recording.ident:
                self._discard()
            elif recording.released_at is None:
                recording.release()
                if self._live:
                    self._live.hold()
        if self._recording:
            self._feed(self._recording)

    def _begin(self, ident):
        recording = Recording(ident)
        self._active = True  # Before the microphone opens, so the listener lets go of it.
        self.corrections.stop()
        if self._live:
            self._live.clear()
        try:
            stream = self.open_stream(self.device(), recording.callback)
            try:
                stream.start()
            except BaseException:
                close_stream(stream)
                raise
        except Exception as error:  # PortAudio raises its own exception type.
            self._active = False
            print(f"{MICROPHONE} {error}", file=sys.stderr, flush=True)
            if self._live:
                self._live.notice(MICROPHONE)
            return
        recording.stream = stream
        self._recording = recording

    def _feed(self, recording):
        """Meter, preview and start transcribing what has arrived, and close the microphone once it is complete."""
        new = recording.chunks[recording.counted:]
        if new:
            recording.counted += len(new)
            recording.samples += sum(chunk.size for chunk in new)
            audio = np.concatenate(new)
            self.on_meter(float(np.sqrt(np.mean(audio * audio))))
            cut = recording.pauses.add(audio)
            if cut is not None:
                # Transcribed during the pause, so only the rest is left to do when the shortcut comes up.
                part = latest_samples(recording.chunks[:recording.counted], recording.samples, recording.queued)
                part = part[:cut - recording.queued]
                recording.queued = cut
                self._jobs.put((recording, part, None))
        if recording.complete():
            self._finish()
        elif recording.released_at is None and self._live and self._live.due():
            chunks = recording.chunks[:recording.counted]
            self._live.offer(latest_samples(chunks, recording.samples, self._live.settled))

    def _release(self, replaced=False):
        """Close the microphone and return the recording. `active` stays set when another one follows at once."""
        recording, self._recording = self._recording, None
        if recording:
            try:
                close_stream(recording.stream)  # Stopping delivers the blocks still on their way.
            except Exception as error:
                print(f"Could not close the microphone: {error}", file=sys.stderr, flush=True)
        self._active = replaced  # Before the meter, so a failure there cannot leave it set.
        if recording:
            self.on_meter(None)
        return recording

    def _discard(self):
        recording = self._release()
        if recording:
            recording.cancelled = True
            if self._live:
                self._live.clear()

    def _finish(self, replaced=False):
        recording = self._release(replaced)
        audio = np.concatenate(recording.chunks) if recording.chunks else np.zeros(0, dtype=np.float32)
        nothing = not recording.queued and silent(audio)
        if self._live:
            self._live.clear() if nothing else self._live.hold()
        if not nothing:
            part = audio[recording.queued:]
            if recording.queued and not recording.pauses.spoken_since_cut and silent(part):
                part = None  # A recognizer can hear words in silence.
            self._jobs.put((recording, part, audio))

    def _deliver(self):
        while True:
            job = self._jobs.get()
            if self._closed.is_set():
                return
            try:
                if job is COPY_LAST:
                    self._copy_last()
                else:
                    self._transcribe(*job)
            except Exception as error:  # The message could quote the words, so only its type is printed.
                print(f"Dictation failed: {type(error).__name__}", file=sys.stderr, flush=True)
                self._notice(COPY_FAILED if job is COPY_LAST else FAILED)

    def _notice(self, text):
        if self._live:
            self._live.notice(text)

    def _copy_last(self):
        with self._pasting:
            if self._last and not self._closed.is_set():
                try:
                    self.paster.copy(self._last)
                except (OSError, ValueError) as error:
                    print(f"Could not copy the last dictation: {error}", file=sys.stderr, flush=True)
                    self._notice(COPY_FAILED)

    def _transcribe(self, recording, part, whole):
        """`whole` is None until the last part, which is then typed together with the ones before it."""
        if recording.cancelled:
            return
        if not recording.failed:
            try:
                if part is not None:
                    recording.texts.append(decode_long(self._decode, part))
            except Exception as error:
                if not recording.queued:
                    raise
                recording.failed = True  # The whole recording is transcribed at the end instead.
                print(f"Part of a dictation failed: {type(error).__name__}", file=sys.stderr, flush=True)
        if whole is not None:
            self._type(decode_long(self._decode, whole) if recording.failed
                       else join_parts(recording.texts))

    def _type(self, text):
        text = self.words.apply(text)
        with self._pasting:
            if self._closed.is_set():
                return
            if not text:
                if self._live:
                    self._live.clear()
                return
            self._last = text  # Kept before pasting, so a failed paste can still be copied.
            self._set_available(True)
            try:
                outcome = self.paster.paste(text)
            except (OSError, ValueError) as error:  # The words are not on the clipboard, only kept here.
                print(f"Could not paste the dictation: {error}", file=sys.stderr, flush=True)
                self._notice(PASTE_FAILED)
                return
            if outcome is Outcome.PASTED:
                self.corrections.watch(text)
            if not self._live:
                return
            if outcome is Outcome.PASTED:
                self._live.finish(text)
            else:
                self._live.notice({Outcome.COPIED: COPIED, Outcome.NOT_ALLOWED: NOT_ALLOWED}.get(outcome, BLOCKED))
