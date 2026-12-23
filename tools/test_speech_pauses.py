import unittest

import numpy as np

from speech_pauses import FRAME, RATE, SpeechPauses


def tone(seconds, loudness=0.1):
    """With a short gap twice a second, as between syllables."""
    time = np.arange(round(seconds * RATE))
    return loudness * np.sin(time * 0.3) * (time % (RATE // 2) < RATE * 0.45)


class SpeechPausesTest(unittest.TestCase):
    def setUp(self):
        self.pauses = SpeechPauses()
        self.random = np.random.default_rng(0)
        self.cuts = []

    def hear(self, *sounds, noise=0.001, offset=0.0, block=512):
        audio = np.concatenate(sounds)
        audio = (audio + self.random.normal(0, noise, audio.size) + offset).astype(np.float32)
        for start in range(0, audio.size, block):
            cut = self.pauses.add(audio[start:start + block])
            if cut is not None:
                self.cuts.append(cut)

    def test_finished_needs_speech_and_then_silence(self):
        self.hear(tone(1, 0))
        self.assertFalse(self.pauses.finished)
        self.hear(tone(1))
        self.assertFalse(self.pauses.finished)
        self.assertTrue(self.pauses.talking)
        self.hear(tone(0.1, 0))  # As long as the silence before a "t".
        self.assertFalse(self.pauses.finished)
        self.hear(tone(0.2, 0))
        self.assertTrue(self.pauses.finished)
        self.assertFalse(self.pauses.talking)

    def test_a_key_click_is_not_talking(self):
        self.hear(tone(0.5, 0), tone(0.06), tone(0.02, 0))
        self.assertFalse(self.pauses.talking)

    def test_a_constant_offset_is_not_sound(self):
        self.hear(tone(0.5, 0), tone(1), tone(0.3, 0), offset=0.2)
        self.assertTrue(self.pauses.finished)

    def test_speaking_from_the_first_moment(self):
        self.hear(tone(0.5), tone(0.05, 0), tone(0.5))
        self.assertTrue(self.pauses.talking)
        self.assertFalse(self.pauses.finished)

    def test_short_recordings_and_short_pauses_are_not_cut(self):
        self.hear(tone(3), tone(1.5, 0), tone(3), tone(0.4, 0), tone(3))
        self.assertEqual(self.cuts, [])

    def test_cuts_inside_the_pause(self):
        self.hear(tone(0.2, 0), tone(6), tone(1, 0), tone(6), tone(1, 0))
        self.assertEqual(len(self.cuts), 2)
        for cut, start in zip(self.cuts, (6.2, 13.2)):
            self.assertGreater(cut, (start + 0.2) * RATE)
            self.assertLess(cut, (start + 0.8) * RATE)
            self.assertEqual(cut % FRAME, 0)

    def test_a_long_part_is_cut_at_a_shorter_pause(self):
        self.hear(tone(0.2, 0), tone(10), tone(0.55, 0), tone(9), tone(0.55, 0))
        self.assertEqual(len(self.cuts), 1)
        self.assertGreater(self.cuts[0], 19 * RATE)

    def test_silence_is_never_cut(self):
        self.hear(tone(0.2, 0), tone(6), tone(60, 0))
        self.assertEqual(len(self.cuts), 1)
        self.assertEqual(self.pauses.spoken_since_cut, 0)

    def test_block_size_does_not_matter(self):
        sounds = tone(0.2, 0), tone(6), tone(1, 0), tone(2)
        self.hear(*sounds, noise=0, block=100)
        self.pauses, first = SpeechPauses(), self.cuts
        self.cuts = []
        self.hear(*sounds, noise=0, block=10 ** 6)
        self.assertEqual(first, self.cuts)


if __name__ == "__main__":
    unittest.main()
