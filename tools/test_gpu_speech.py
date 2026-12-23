"""The graphics card recognizer, without a graphics card or models."""

import argparse
import io
from contextlib import redirect_stderr
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import numpy as np

import gpu_speech
import speech_to_text as stt
import voice_chat

BLANK = 3


def scores(token, step):
    values = np.zeros(BLANK + 1 + gpu_speech.DURATIONS)
    values[token] = values[BLANK + 1 + step] = 1
    return values


def search(frames, choose):
    predicted = []

    def predict(token, state):
        predicted.append(token)
        return len(predicted), None

    visited = []

    def join(t, output):
        visited.append(t)
        return scores(*choose(t, output))

    return gpu_speech.greedy_search(frames, BLANK, predict, join), visited, predicted


class Search(unittest.TestCase):
    def test_steps_over_frames_by_the_predicted_duration(self):
        tokens, visited, predicted = search(6, lambda t, output: {0: (1, 2), 2: (BLANK, 3), 5: (2, 1)}[t])
        self.assertEqual((tokens, visited, predicted), ([1, 2], [0, 2, 5], [BLANK, 1, 2]))

    def test_a_blank_with_no_duration_still_moves_on(self):
        self.assertEqual(search(3, lambda t, output: (BLANK, 0))[:2], ([], [0, 1, 2]))

    def test_never_stays_on_one_frame_forever(self):
        tokens, visited, _ = search(2, lambda t, output: (1, 0))
        self.assertEqual(len(tokens), 2 * gpu_speech.MAX_TOKENS_PER_FRAME)

    def test_several_tokens_on_one_frame(self):
        tokens, _, _ = search(1, lambda t, output: (1, 0) if output == 1 else (2, 1))
        self.assertEqual(tokens, [1, 2])


class Features(unittest.TestCase):
    def test_every_band_is_normalized(self):
        audio = np.random.default_rng(1).normal(size=gpu_speech.RATE).astype(np.float32)
        features = gpu_speech.mel_features(audio, gpu_speech.mel_filters())
        self.assertEqual(features.shape, (gpu_speech.MELS, 101))
        np.testing.assert_allclose(features.mean(axis=1), 0, atol=1e-4)
        np.testing.assert_allclose(features.std(axis=1, ddof=1), 1, atol=1e-2)

    def test_the_longest_piece_fits(self):
        longest = np.zeros(gpu_speech.MAX_SAMPLES, dtype=np.float32)
        self.assertLessEqual(gpu_speech.mel_features(longest, gpu_speech.mel_filters()).shape[1], gpu_speech.FRAMES)
        self.assertLessEqual(stt.DECODE_PIECE + stt.RATE // 4, gpu_speech.MAX_SAMPLES)


class SelfCheck(unittest.TestCase):
    def check(self, error, frames=26):
        engine = gpu_speech.GpuFluidSpeech.__new__(gpu_speech.GpuFluidSpeech)
        encoded = np.zeros((1, 1024, 40), dtype=np.float32)
        encoded[0, :len(gpu_speech.CHECK_VALUES), gpu_speech.CHECK_FRAME] = gpu_speech.CHECK_VALUES
        engine._encode = lambda samples: (encoded + error, frames)
        engine.check()

    def test_accepts_the_right_result_only(self):
        self.check(0.0001)
        for wrong in (0.01, float("nan")):
            with self.assertRaisesRegex(RuntimeError, "wrong results"):
                self.check(wrong)
        with self.assertRaisesRegex(RuntimeError, "wrong results"):
            self.check(0, frames=0)


class Fallback(unittest.TestCase):
    def setUp(self):
        self.notified = []
        self.args = argparse.Namespace(models=Path("models"), threads=1, gpu=True,
                                       on_gpu_failed=lambda: self.notified.append(True))
        self.cpu_loads = 0
        real = stt.load_engine

        def load_engine(name, args):
            if args.gpu:
                return real(name, args)
            self.cpu_loads += 1
            return (lambda samples: "processor"), None

        self.enterContext(patch.object(stt, "load_engine", load_engine))
        self.enterContext(redirect_stderr(io.StringIO()))

    def engine(self, **load):
        with patch.object(gpu_speech, "load", **load):
            return stt.load_engine(stt.FLUID_SPEECH_PRO, self.args)[0]

    def test_uses_the_card(self):
        self.assertEqual(self.engine(return_value=lambda samples: "card")(np.zeros(10)), "card")
        self.assertEqual((self.cpu_loads, self.notified), (0, []))

    def test_processor_when_the_card_cannot_load(self):
        self.assertEqual(self.engine(side_effect=RuntimeError("no card"))(np.zeros(10)), "processor")
        self.assertEqual((self.cpu_loads, self.notified), (1, [True]))

    def test_words_survive_a_card_that_stops_working(self):
        calls = []

        def recognize(samples):
            calls.append(samples)
            raise RuntimeError("device removed")

        decode = self.engine(return_value=recognize)
        self.assertEqual([decode(np.zeros(10)), decode(np.zeros(10))], ["processor"] * 2)
        self.assertEqual((len(calls), self.cpu_loads, self.notified), (1, 1, [True]))

    def test_missing_models_are_reported_not_hidden(self):
        with self.assertRaises(FileNotFoundError):
            self.engine(side_effect=FileNotFoundError("Missing vocab.txt."))

    def test_long_audio_is_cut(self):
        sizes = []
        decode = self.engine(return_value=lambda samples: sizes.append(samples.size) or "words")
        self.assertEqual(decode(np.zeros(stt.RATE * 40, dtype=np.float32)), "words words")
        self.assertLessEqual(max(sizes), gpu_speech.MAX_SAMPLES)

    def test_a_failed_card_is_not_tried_again(self):
        with TemporaryDirectory() as folder, patch.dict(gpu_speech._loaded, clear=True), \
                patch.object(gpu_speech, "FLUID_SPEECH_PRO_FILES", ()), \
                patch.object(gpu_speech, "GpuFluidSpeech", side_effect=OSError("no card")) as made:
            for _ in range(2):
                with self.assertRaisesRegex(RuntimeError, "no card"):
                    gpu_speech.load(Path(folder))
            self.assertEqual(made.call_count, 1)

    def test_preview_shares_the_card_and_otherwise_uses_parakeet(self):
        with TemporaryDirectory() as folder, patch.object(voice_chat, "VOICE_DIR", Path(folder)), \
                patch.object(voice_chat, "ensure_speech_models"), \
                patch.object(voice_chat, "load_engine", return_value=("parakeet", None)):
            args = SimpleNamespace(engine=stt.FLUID_SPEECH_PRO, gpu=True, models=Path())
            live = voice_chat.live_transcript(args, lambda: False)
            self.addCleanup(live.close)
            with patch.object(gpu_speech, "load", return_value="card"):
                self.assertEqual(live.load(), "card")
            with patch.object(gpu_speech, "load", side_effect=RuntimeError):
                self.assertEqual(live.load(), "parakeet")
            args.gpu = False
            self.assertEqual(live.load(), "parakeet")


if __name__ == "__main__":
    unittest.main()
