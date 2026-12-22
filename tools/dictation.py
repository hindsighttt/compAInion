"""Record while the dictation shortcut is down and type the words into the app in front.

The app writes the control files; only flags go back. The dictated text stays in this process and is never logged.
"""

import os
from pathlib import Path
from queue import Queue
import sys
from threading import Event, Lock, Thread
from time import monotonic, sleep

import numpy as np

from live_transcript import latest_samples
from paste_text import Outcome, Paster
from speech_to_text import RATE, close_stream, decode_long, shared_microphone_settings, stream_lock

POLL_SECONDS = 0.02
TAIL_SECONDS = 0.2  # The last word is often still being said when the key comes up.
# close() waits this long for a paste in progress, which may itself be waiting 2 s for modifier keys.
CLOSE_SECONDS = 2.2
COPIED = "Nothing to paste into. Your words are copied, press Ctrl+V."
BLOCKED = "Couldn't paste here. Your words are copied, press Ctrl+V."
MICROPHONE = "Microphone unavailable."
PASTE_FAILED = "Couldn't paste. Right-click the tray icon to copy your words."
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
        self.stop_at = None

    def callback(self, audio, frames, timing, status):
        self.chunks.append(audio[:, 0].copy())


class Dictation:
    def __init__(self, directory: Path, device, on_meter, paster=None, open_stream=None):
        """`device()` returns the microphone index, or None for the default one."""
        self.directory = Path(directory)
        self.device = device
        self.on_meter = on_meter
        self.paster = paster or Paster()
        self.open_stream = open_stream or open_microphone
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
        self._set_available(False)
        # Whatever the files already say was meant for an earlier session.
        self._seen = self._command()[0]
        self._seen_copy = self._copy_request()
        self._threads = [Thread(target=self._capture, name="dictation-capture", daemon=True),
                         Thread(target=self._deliver, name="dictation-delivery", daemon=True)]
        for thread in self._threads:
            thread.start()

    @property
    def active(self) -> bool:
        return self._active

    def close(self) -> None:
        self._closed.set()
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

    def _command(self):
        fields = self._read("dictation.txt")
        if len(fields) == 2 and fields[0].isdecimal():
            return int(fields[0]), fields[1]
        return None, None

    def _copy_request(self):
        fields = self._read("dictation-copy.txt")
        return int(fields[0]) if len(fields) == 1 and fields[0].isdecimal() else None

    def _set_available(self, available):
        path = self.directory / "dictation-available.txt"
        staging = path.with_name(f"{path.stem}-{os.getpid()}.tmp")
        try:
            staging.write_text(f"{int(available)}\n", encoding="ascii")
            for attempt in range(10):
                try:
                    staging.replace(path)
                    return
                except PermissionError:  # The app is reading it.
                    if attempt == 9:
                        raise
                    sleep(0.005)
        except OSError as error:
            print(f"Could not update the dictation menu: {error}", file=sys.stderr, flush=True)

    def _capture(self):
        while not self._closed.wait(POLL_SECONDS):
            try:
                self._poll()
            except Exception as error:
                print(f"Dictation recording failed: {type(error).__name__}: {error}", file=sys.stderr, flush=True)
                self._discard()
        self._discard()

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
            elif recording.stop_at is None:
                recording.stop_at = monotonic() + TAIL_SECONDS
                if self._live:
                    self._live.hold()
        if self._recording:
            self._feed(self._recording)

    def _begin(self, ident):
        recording = Recording(ident)
        self._active = True  # Before the microphone opens, so the listener lets go of it.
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
        """Meter and preview what has arrived, and close the microphone once the tail has passed."""
        new = recording.chunks[recording.counted:]
        if new:
            recording.counted += len(new)
            recording.samples += sum(chunk.size for chunk in new)
            audio = np.concatenate(new)
            self.on_meter(float(np.sqrt(np.mean(audio * audio))))
        if recording.stop_at is not None:
            if monotonic() >= recording.stop_at:
                self._finish()
        elif self._live and self._live.due():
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
        if self._release() and self._live:
            self._live.clear()

    def _finish(self, replaced=False):
        recording = self._release(replaced)
        audio = np.concatenate(recording.chunks) if recording.chunks else np.zeros(0, dtype=np.float32)
        silent = audio.size < RATE // 8 or float(np.sqrt(np.mean(audio * audio))) < 0.001
        if self._live:
            self._live.clear() if silent else self._live.hold()
        if not silent:
            self._jobs.put(audio)

    def _deliver(self):
        while True:
            job = self._jobs.get()
            if self._closed.is_set():
                return
            try:
                if job is COPY_LAST:
                    self._copy_last()
                else:
                    self._type(job)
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

    def _type(self, audio):
        text = decode_long(self._decode, audio)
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
            if not self._live:
                return
            if outcome is Outcome.PASTED:
                self._live.finish(text)
            else:
                self._live.notice(COPIED if outcome is Outcome.COPIED else BLOCKED)
