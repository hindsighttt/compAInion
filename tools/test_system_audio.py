import unittest

import numpy as np

from system_audio import LinearResampler, decode_pcm


class SystemAudioTest(unittest.TestCase):
    def test_decode_stereo_float32(self):
        left = np.array([0.5, -0.5, 1.0, 0.0], dtype="<f4")
        right = np.array([0.5, 0.5, 0.0, -1.0], dtype="<f4")
        interleaved = np.column_stack((left, right)).astype("<f4").tobytes()
        mono = decode_pcm(interleaved, 4, 2, 32, True)
        np.testing.assert_allclose(mono, [0.5, 0.0, 0.5, -0.5], atol=1e-6)

    def test_decode_stereo_int16(self):
        stereo = np.array([[16384, 16384], [-16384, 16384]], dtype="<i2").tobytes()
        mono = decode_pcm(stereo, 2, 2, 16, False)
        np.testing.assert_allclose(mono, [0.5, 0.0], atol=1e-4)

    def test_decode_mono_int24(self):
        # +0.5 in 24-bit signed little-endian = 0x400000 -> bytes [0x00, 0x00, 0x40]
        raw = bytes([0x00, 0x00, 0x40, 0x00, 0x00, 0xC0])
        mono = decode_pcm(raw, 2, 1, 24, False)
        np.testing.assert_allclose(mono, [0.5, -0.5], atol=1e-4)

    def test_resampler_48k_to_16k_streaming(self):
        resampler = LinearResampler(48000, 16000)
        t = np.arange(4800, dtype=np.float32) / 48000.0
        wave = np.sin(2.0 * np.pi * 440.0 * t).astype(np.float32)
        # Feed in irregular chunks (not multiples of 3) to verify carry-over.
        chunks = [wave[:100], wave[100:1007], wave[1007:2500], wave[2500:]]
        out = np.concatenate([resampler.process(c) for c in chunks])
        self.assertEqual(out.size, 1600)
        expected = wave.reshape(-1, 3).mean(axis=1)
        np.testing.assert_allclose(out, expected, atol=1e-6)

    def test_resampler_44100_to_16k_streaming(self):
        resampler = LinearResampler(44100, 16000)
        t = np.arange(44100, dtype=np.float32) / 44100.0
        wave = np.sin(2.0 * np.pi * 440.0 * t).astype(np.float32)
        out = np.concatenate([resampler.process(wave[i:i + 441]) for i in range(0, wave.size, 441)])
        # One second of 44.1 kHz should produce ~16000 samples.
        self.assertAlmostEqual(out.size, 16000, delta=2)
        # Verify the 440 Hz tone peak is preserved.
        spectrum = np.abs(np.fft.rfft(out))
        freqs = np.fft.rfftfreq(out.size, 1.0 / 16000.0)
        peak_freq = freqs[int(np.argmax(spectrum))]
        self.assertAlmostEqual(peak_freq, 440.0, delta=2.0)

    def capture_on_macos(self, permissions, blocks=3):
        """Runs the macOS capture with a made-up tap. Returns what arrived and how many taps were opened."""
        from threading import Event
        from types import SimpleNamespace
        from unittest.mock import patch
        import system_audio

        taps, heard, enough = [], [], Event()
        left = iter(permissions)
        last = permissions[-1]

        class FakeTap:
            format = SimpleNamespace(mSampleRate=48000.0, mChannelsPerFrame=2, mBytesPerFrame=8, mBitsPerChannel=32)

            def __init__(self, receive):
                self.receive, self.closed = receive, False
                taps.append(self)

            def start(self):
                if len(taps) == len(set(permissions)):  # Sound only comes once it is allowed.
                    for _ in range(blocks):
                        self.receive(np.full(512 * 3 * 2, 0.25, dtype="<f4").tobytes())

            def close(self):
                self.closed = True

        def callback(block, frames, _time, _status):
            heard.append((block.copy(), frames))
            if len(heard) == blocks:
                enough.set()

        with patch.object(system_audio, "_Tap", FakeTap), patch.object(system_audio.sys, "platform", "darwin"), \
             patch.object(system_audio, "_audio_capture_permission", lambda: next(left, last)):
            with system_audio.SystemAudioStream(callback=callback):
                self.assertTrue(enough.wait(5))
        self.assertTrue(all(tap.closed for tap in taps))
        return heard, len(taps)

    def test_macos_delivers_blocks(self):
        heard, taps = self.capture_on_macos([0])
        self.assertEqual(taps, 1)
        for block, frames in heard:
            self.assertEqual((block.shape, frames), ((512, 1), 512))
            np.testing.assert_allclose(block, 0.25)

    def test_macos_opens_the_tap_again_once_allowed(self):
        self.assertEqual(self.capture_on_macos([2, 0])[1], 2)

    def test_macos_refused(self):
        from unittest.mock import patch
        import system_audio

        with patch.object(system_audio.sys, "platform", "darwin"), \
             patch.object(system_audio, "_audio_capture_permission", lambda: 1), \
             self.assertRaisesRegex(RuntimeError, "System Settings"):
            system_audio.SystemAudioStream().__enter__()

    def test_listen_switches_to_system_audio_and_transcribes(self):
        from types import SimpleNamespace
        from unittest.mock import patch
        import speech_to_text

        controls_seq = [
            # Start muted on mic, then activate system audio, then release back to muted mic.
            (None, True, 0, False, False),
            (None, False, speech_to_text.SYSTEM_AUDIO_TALK_MODE, True, True),
            (None, False, speech_to_text.SYSTEM_AUDIO_TALK_MODE, True, True),
            (None, True, 0, False, False),
        ]
        call_index = 0
        stop_flag = False
        statuses = []
        finals = []
        opened = []

        def fake_controls():
            nonlocal call_index, stop_flag
            value = controls_seq[min(call_index, len(controls_seq) - 1)]
            call_index += 1
            if call_index > len(controls_seq):
                stop_flag = True
            return value

        class FakeSystemAudioStream:
            def __init__(self, samplerate=16000, blocksize=512, callback=None):
                self.callback = callback

            def __enter__(self):
                opened.append("system")
                # Emit 0.25s of non-silent audio (above RMS 0.001 and >= RATE // 8 samples).
                chunk = np.full((4000, 1), 0.1, dtype=np.float32)
                self.callback(chunk, 4000, None, SimpleNamespace(input_overflow=False))
                return self

            def __exit__(self, *exc):
                return False

        class FakeVad:
            def is_speech_detected(self):
                return False
            def reset(self):
                pass
            def empty(self):
                return True

        fake_args = SimpleNamespace(engine="parakeet", models=speech_to_text.MODEL_DIR, device=None, system_audio=False)
        fake_sherpa = SimpleNamespace(
            VadModelConfig=lambda: SimpleNamespace(
                sample_rate=0,
                silero_vad=SimpleNamespace(model="", min_silence_duration=0.0, max_speech_duration=0, window_size=512),
            ),
            VoiceActivityDetector=lambda cfg, buffer_size_in_seconds=20: FakeVad(),
        )

        with patch.object(speech_to_text, "load_engine", return_value=(lambda samples: "hello from discord", None)), \
             patch.object(speech_to_text, "model_file", return_value="silero_vad.onnx"), \
             patch.dict("sys.modules", {"sherpa_onnx": fake_sherpa}), \
             patch("system_audio.SystemAudioStream", FakeSystemAudioStream):
            speech_to_text.listen(
                fake_args,
                on_final=finals.append,
                should_stop=lambda: stop_flag,
                input_controls=fake_controls,
                on_status=statuses.append,
            )

        self.assertEqual(opened, ["system"])
        self.assertEqual(finals, ["hello from discord"])
        self.assertIn("Listening to computer", statuses)
        self.assertIn("Transcribing speech", statuses)


if __name__ == "__main__":
    unittest.main()
