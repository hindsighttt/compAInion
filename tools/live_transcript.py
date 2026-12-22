"""Shows what the user is saying while they are still talking.

The recognizers decode a whole recording at once, so a worker thread decodes what was said so far again and
again and publishes the text. It is only a preview: the reply uses the normal transcription at the end.
"""

import os
from pathlib import Path
import sys
from threading import Condition, Thread
from time import monotonic_ns, perf_counter, sleep

import numpy as np

RATE = 16000
INTERVAL = 0.6
# Less audio than this gives wrong guesses rather than words.
MINIMUM_SAMPLES = RATE
# Past this much undecided audio, the older part is decoded once more, kept, and not decoded again.
SETTLE_SAMPLES = 12 * RATE
SETTLE_PIECE = 8 * RATE
SETTLED_TEXTS = 40
# The desktop overlay fades the final text out by itself. The file is emptied soon after it was read.
CLEAR_FINAL_SECONDS = 2.0


def latest_samples(chunks, total, start):
    """The samples from index `start` on, without joining the chunks before it."""
    needed = total - start
    if needed <= 0:
        return np.zeros(0, dtype=np.float32)
    selected = []
    for chunk in reversed(chunks):
        selected.append(chunk)
        needed -= chunk.size
        if needed <= 0:
            break
    return np.concatenate(selected[::-1])[max(0, -needed):]


def transcript_file(path):
    """Returns publish(kind, text), which replaces the file the overlay reads. Kinds: live, final, notice, clear."""
    path = Path(path)
    staging = path.with_name(f"{path.stem}-{os.getpid()}.tmp")

    def publish(kind, text=""):
        try:
            staging.write_text(f"{monotonic_ns()} {kind}\n{' '.join(text.split())}\n", encoding="utf-8")
            for attempt in range(10):
                try:
                    staging.replace(path)
                    return
                except PermissionError:  # The overlay is reading it.
                    if attempt == 9:
                        raise
                    sleep(0.005)
        except OSError as error:
            print(f"Could not publish the live transcript: {error}", file=sys.stderr)

    return publish


class LiveTranscript:
    def __init__(self, publish, enabled, split, load=None):
        """`split` cuts long audio at quiet moments. `load` returns a separate decoder for the preview; it runs on
        the worker the first time it is needed. Without it, listen() shares its own decoder through `decode`."""
        self.publish = publish
        self.enabled = enabled
        self.split = split
        self.load = load
        self.decode = None
        self.settled = 0  # Samples of the current push-to-talk recording that will not be decoded again.
        self._texts = []
        self._changed = Condition()
        self._turn = 0
        self._job = None
        self._busy = False
        self._failed = False
        self._closed = False
        self._shown = ""
        self._clear_at = None
        self._next = 0.0
        self._is_enabled = False
        self._next_check = 0.0
        self.publish("clear")
        self._thread = Thread(target=self._work, name="live-transcript", daemon=True)
        self._thread.start()

    def on(self):
        now = perf_counter()
        if now >= self._next_check:
            self._next_check = now + 0.25
            self._is_enabled = bool(self.enabled())
            if not self._is_enabled:
                self.clear()
            elif self.decode is None and self.load:
                self._start_loading()
        return self._is_enabled

    def _start_loading(self):
        """Load the preview's own recognizer before the user talks, so the first words are not late."""
        with self._changed:
            if not self._busy and not self._failed and not self._closed:
                self._busy = True
                self._job = (self._turn, None, None)
                self._changed.notify()

    def due(self):
        """Whether to call offer() now. Checked first because collecting the audio costs time."""
        return self.on() and not self._busy and not self._failed and perf_counter() >= self._next

    def offer(self, audio, before=None):
        """Decode everything said so far. `before` is text already transcribed ahead of this audio. When it is None,
        `audio` starts at sample `settled` of a recording that may be any length."""
        with self._changed:
            if self._busy or self._closed or audio.size < MINIMUM_SAMPLES:
                return
            self._busy = True
            self._job = (self._turn, audio, before)
            self._changed.notify()

    def show(self, text):
        """Publish text from a recognizer that streams by itself."""
        if self.on():
            with self._changed:
                self._show(text)

    def hold(self):
        """The user finished talking: keep the text on screen, but drop previews that are still being decoded."""
        with self._changed:
            self._reset()

    def finish(self, text):
        if not self.on():
            return
        with self._changed:
            self._reset()
            self._shown = ""
            self._clear_at = perf_counter() + CLEAR_FINAL_SECONDS
            self.publish("final", text)
            self._changed.notify()

    def notice(self, text):
        """Show a message from the app. It appears even with the preview turned off."""
        with self._changed:
            self._reset()
            self._shown = ""  # So clear() leaves it on screen.
            self._clear_at = perf_counter() + CLEAR_FINAL_SECONDS
            self.publish("notice", text)
            self._changed.notify()

    def clear(self):
        """Drop the current preview. A final text that is still fading out is left alone."""
        with self._changed:
            self._reset()
            if self._shown:
                self._shown = ""
                self.publish("clear")

    def close(self):
        with self._changed:
            self._closed = True
            self._reset()
            self._shown = ""
            self._clear_at = None
            self.publish("clear")
            self._changed.notify()

    def _reset(self):
        self._turn += 1
        self.settled = 0
        self._texts = []
        self._next = 0.0

    def _show(self, text):
        # Published even when unchanged: the overlay hides a preview that stops being refreshed.
        self._shown = text or self._shown
        if self._shown:
            self._clear_at = None
            self.publish("live", self._shown)

    def _work(self):
        while True:
            with self._changed:
                while self._job is None and not self._closed:
                    wait = None
                    if self._clear_at is not None:
                        wait = self._clear_at - perf_counter()
                        if wait <= 0:
                            self._clear_at = None
                            self.publish("clear")
                            continue
                    self._changed.wait(wait)
                if self._closed:
                    return
                turn, audio, before = self._job
                self._job = None
            started = perf_counter()
            try:
                if self.decode is None:
                    self.decode = self.load()
                    started = perf_counter()
                if audio is not None:
                    self._preview(turn, audio, before)
            except Exception as error:  # A failed preview must never stop her from hearing the user.
                self._failed = True
                print(f"The live transcript stopped: {error}", file=sys.stderr, flush=True)
                self.clear()
            took = perf_counter() - started
            with self._changed:
                # Leave the processor idle for part of the time, also when it is slow.
                self._next = started + max(INTERVAL, took * 1.5) if turn == self._turn else 0.0
                self._busy = False

    def _preview(self, turn, audio, before):
        if before is None:
            while audio.size > SETTLE_SAMPLES:
                piece = self.split(audio, SETTLE_PIECE)[0]
                text = self._decode(piece)
                with self._changed:
                    if turn != self._turn:
                        return
                    if text:
                        self._texts = [*self._texts, text][-SETTLED_TEXTS:]
                    self.settled += piece.size
                    before = " ".join(self._texts)
                    # Shows progress when catching up, without dropping newer words that are already on screen.
                    if len(before) > len(self._shown):
                        self._show(before)
                audio = audio[piece.size:]
            before = " ".join(self._texts)
        with self._changed:
            if turn != self._turn:
                return
        text = self._decode(audio)
        with self._changed:
            # An empty result is a hiccup of a half-heard word; keep what is on screen.
            if turn == self._turn:
                self._show(f"{before} {text}".strip() if text else "")

    def _decode(self, audio):
        return self.decode(np.pad(audio, (0, RATE // 4)))
