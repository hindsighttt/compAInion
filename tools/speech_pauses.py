"""Finds pauses in speech while it is being recorded.

Each 20 ms of audio is compared with the background noise, which is followed as it changes. Quiet speech can be
missed, so a pause only decides when to stop recording or where to cut. It never decides what to leave out.
"""

import numpy as np

RATE = 16000
FRAME = RATE // 50
SPEECH_ABOVE_NOISE = 12.0  # Decibels.
SPEECH_MINIMUM = -55.0
# Closer to the noise than speech needs to be, so what lies between the two counts as neither.
QUIET_ABOVE_NOISE = 4.0
QUIET_MAXIMUM = -70.0
NOISE_MINIMUM = -90.0
NOISE_RISE = 0.06  # Decibels a frame. Slow, so a long word is not taken for noise.
# Fewer loud frames than this are a key click or a bump.
SPEECH_FRAMES = 5
RECENT_FRAMES = 10
# Longer than the silence inside a word, such as before a "t".
FINISHED_FRAMES = 8
# A part is long enough to be understood by itself, and ends where a sentence probably does.
PART_FRAMES, PAUSE_FRAMES = 5 * 50, 33
LONG_PART_FRAMES, LONG_PAUSE_FRAMES = 18 * 50, 24


class SpeechPauses:
    def __init__(self):
        self._rest = np.zeros(0, dtype=np.float32)
        self._noise = None
        self._frames = 0
        self._recent = []  # Whether each of the last frames was speech.
        self._quiet = 0  # Frames in a row, up to now.
        self._pause = 0  # Frames in a row that were not speech, up to now.
        self._spoken = 0  # Speech frames in the whole recording.
        self._part_start = 0
        self.spoken_since_cut = 0

    def add(self, audio):
        """Take the next audio. Returns the sample to cut at when a part just ended, otherwise None."""
        audio = np.concatenate([self._rest, audio])
        count = audio.size // FRAME
        self._rest = audio[count * FRAME:]
        frames = audio[:count * FRAME].reshape(-1, FRAME)
        # The variance leaves out a constant offset, which some microphones have.
        levels = 10 * np.log10(np.var(frames, axis=1) + 1e-12)
        cut = None
        for level in levels:
            found = self._add_level(float(level))
            cut = cut if found is None else found
        return cut

    def _add_level(self, level):
        if self._noise is None:
            self._noise = level
        self._noise = max(NOISE_MINIMUM, min(level, self._noise + NOISE_RISE))
        above = level - self._noise
        speech = above >= SPEECH_ABOVE_NOISE and level >= SPEECH_MINIMUM
        quiet = not speech and (above <= QUIET_ABOVE_NOISE or level <= QUIET_MAXIMUM)
        self._frames += 1
        self._recent = [*self._recent, speech][-RECENT_FRAMES:]
        self._quiet = self._quiet + 1 if quiet else 0
        self._pause = 0 if speech else self._pause + 1
        self._spoken += speech
        self.spoken_since_cut += speech
        length = self._frames - self._part_start
        if self.spoken_since_cut < SPEECH_FRAMES or not (
                length >= PART_FRAMES and self._pause >= PAUSE_FRAMES
                or length >= LONG_PART_FRAMES and self._pause >= LONG_PAUSE_FRAMES):
            return None
        self._part_start = self._frames - self._pause // 2  # Both parts keep some of the silence.
        self.spoken_since_cut = 0
        return self._part_start * FRAME

    @property
    def finished(self):
        """The user spoke and has clearly stopped."""
        return self._spoken >= SPEECH_FRAMES and self._quiet >= FINISHED_FRAMES

    @property
    def talking(self):
        return sum(self._recent) >= SPEECH_FRAMES
