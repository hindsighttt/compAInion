"""Runs Fluid Speech Pro on the graphics card with DirectML, on any vendor's card.

sherpa-onnx, which runs it on the processor, has no DirectML build for Python. This does the same steps: audio to
mel features, the encoder, then a greedy search that adds one token at a time.
"""

from pathlib import Path
import sys
from threading import Lock

import numpy as np

from model_setup import FLUID_SPEECH_PRO, FLUID_SPEECH_PRO_FILES

RATE = 16000
MELS = 128
FFT = 512
WINDOW = 400
HOP = 160
# The encoder is prepared for this one length: DirectML is several times slower when the length may vary.
FRAMES = 2850
MAX_SAMPLES = (FRAMES - 1) * HOP
DURATIONS = 5  # How many frames to step after a token: 0 to 4, from the outputs after the blank.
MAX_TOKENS_PER_FRAME = 10

# What the processor makes of check_sound(): the first values of one encoded frame.
CHECK_FRAME = 12
CHECK_VALUES = (0.0265, -0.0039, -0.0173, 0.0024, -0.0081, 0.0025, 0.0215, 0.0188,
                -0.0326, 0.0186, 0.0018, 0.0326, -0.0091, 0.0212, 0.0285, -0.0233)
CHECK_TOLERANCE = 0.002

_lock = Lock()
_loaded = {}


def check_sound():
    """Two seconds of a buzzing tone that rises and pulses, roughly like a voice."""
    t = np.arange(2 * RATE) / RATE
    phase = 2 * np.pi * (120 * t + 40 * t * t)
    tone = sum(np.sin(phase * n) / n for n in range(1, 20))
    return (0.1 * tone * (0.6 + 0.4 * np.sin(2 * np.pi * 3 * t))).astype(np.float32)


def mel_filters():
    """Triangular filters on the Slaney mel scale, as NeMo trains with."""
    def to_mel(hz):
        return np.where(hz < 1000, hz * 3 / 200, 15 + np.log(np.maximum(hz, 1) / 1000) * 27 / np.log(6.4))

    def to_hz(mel):
        return np.where(mel < 15, mel * 200 / 3, 1000 * np.exp((mel - 15) * np.log(6.4) / 27))

    bins = np.linspace(0, RATE / 2, FFT // 2 + 1)
    edges = to_hz(np.linspace(0, to_mel(np.float64(RATE / 2)), MELS + 2))
    rising = (bins - edges[:-2, None]) / np.diff(edges)[:-1, None]
    falling = (edges[2:, None] - bins) / np.diff(edges)[1:, None]
    return np.maximum(0, np.minimum(rising, falling)) * (2 / (edges[2:] - edges[:-2]))[:, None]


def mel_features(audio, filters):
    """Log-mel features of shape (MELS, frames), each band scaled to mean 0 and deviation 1."""
    audio = np.concatenate([audio[:1], audio[1:] - 0.97 * audio[:-1]])
    frames = np.lib.stride_tricks.sliding_window_view(np.pad(audio, FFT // 2), FFT)[::HOP]
    window = np.pad(np.hanning(WINDOW), (FFT - WINDOW) // 2)
    power = np.abs(np.fft.rfft(frames * window, axis=1)) ** 2
    mel = np.log(power @ filters.T + 2 ** -24).T
    mel -= mel.mean(axis=1, keepdims=True)
    return (mel / (mel.std(axis=1, ddof=1, keepdims=True) + 1e-5)).astype(np.float32)


def greedy_search(frames, blank, predict, join):
    """The token ids for `frames` encoded frames. join(t, output) scores every token, then every duration."""
    tokens = []
    output, state = predict(blank, None)
    t = emitted = 0
    while t < frames:
        scores = join(t, output)
        token = int(scores[:blank + 1].argmax())
        step = int(scores[blank + 1:blank + 1 + DURATIONS].argmax())
        if token != blank:
            tokens.append(token)
            output, state = predict(token, state)
            emitted += 1
        if step == 0 and (token == blank or emitted >= MAX_TOKENS_PER_FRAME):
            step = 1  # Never stay on a frame forever.
        if step:
            t += step
            emitted = 0
    return tokens


def open_session(path, graphics, dimensions=None):
    if graphics and sys.platform == "darwin":
        # DirectML belongs to Windows, and this model hasn't been prepared for Core ML. The processor does it instead.
        raise RuntimeError("the graphics option is only for Windows")
    import onnxruntime as ort

    options = ort.SessionOptions()
    options.log_severity_level = 3
    providers = ["CPUExecutionProvider"]
    if graphics:
        if "DmlExecutionProvider" not in ort.get_available_providers():
            raise RuntimeError("onnxruntime-directml is not installed")
        options.enable_mem_pattern = False  # DirectML does not support it.
        providers.insert(0, ("DmlExecutionProvider", {"performance_preference": "high_performance"}))
    else:
        options.intra_op_num_threads = 1
    for name, size in (dimensions or {}).items():
        options.add_free_dimension_override_by_name(name, size)
    session = ort.InferenceSession(str(path), options, providers=providers)
    # Without a usable card ONNX Runtime quietly carries on with the processor.
    if graphics and session.get_providers()[0] != "DmlExecutionProvider":
        raise RuntimeError("no graphics card with DirectX 12 was found")
    return session


class GpuFluidSpeech:
    def __init__(self, folder):
        folder = Path(folder)
        lines = (folder / "vocab.txt").read_text(encoding="utf-8").splitlines()
        self.vocabulary = [line.rsplit(" ", 1)[0] for line in lines]
        self.blank = len(self.vocabulary) - 1
        self.filters = mel_filters()
        # Only the length: with the batch size fixed as well, DirectML gives wrong results without an error.
        self.encoder = open_session(folder / "encoder-model.int8.onnx", True, {"audio_signal_dynamic_axes_2": FRAMES})
        # One word piece at a time is slow for the processor here too, but not the small predictor.
        self.joiner = open_session(folder / "joiner.int8.onnx", True)
        self.predictor = open_session(folder / "decoder.int8.onnx", False)
        self.states = [entry.name for entry in self.predictor.get_inputs()[2:]]
        self._running = Lock()  # A DirectML session must not run on two threads at once.
        self.check()

    def check(self):
        """Compare a made-up sound with the processor's result. A card or driver can be wrong without an error."""
        encoded, frames = self._encode(check_sound())
        found = encoded[0, :len(CHECK_VALUES), CHECK_FRAME]
        if frames <= CHECK_FRAME or not np.allclose(found, CHECK_VALUES, atol=CHECK_TOLERANCE):
            raise RuntimeError("the graphics card gave wrong results")

    def _encode(self, samples):
        features = mel_features(samples, self.filters)
        length = features.shape[1]
        if length > FRAMES:
            raise ValueError("The audio is too long for one pass.")
        encoded, lengths = self.encoder.run(None, {
            "audio_signal": np.pad(features, ((0, 0), (0, FRAMES - length)))[None],
            "length": np.array([length], dtype=np.int64)})
        return encoded, int(lengths[0])

    def _predict(self, token, state):
        state = state or [np.zeros((2, 1, 640), dtype=np.float32)] * 2
        output, _, *state = self.predictor.run(None, {
            "targets": np.array([[token]], dtype=np.int32), "target_length": np.array([1], dtype=np.int32),
            **dict(zip(self.states, state))})
        return output, state

    def __call__(self, samples):
        """Transcribe up to MAX_SAMPLES of 16 kHz audio."""
        if samples.size < RATE // 10:
            return ""
        with self._running:
            encoded, frames = self._encode(samples)

            def join(t, output):
                return self.joiner.run(None, {"encoder_outputs": encoded[:, :, t:t + 1],
                                              "decoder_outputs": output})[0].reshape(-1)

            tokens = greedy_search(frames, self.blank, self._predict, join)
        return "".join(self.vocabulary[token] for token in tokens).replace("▁", " ").strip()


def load(models):
    """The recognizer, loaded once: the preview, dictation and the phone all share its graphics memory.
    Raises when the card can't be used, and again on every later call without another try."""
    folder = Path(models) / FLUID_SPEECH_PRO
    with _lock:
        if folder not in _loaded:
            for name in FLUID_SPEECH_PRO_FILES:
                if not (folder / name).is_file():
                    raise FileNotFoundError(f"Missing {name}.")
            try:
                _loaded[folder] = GpuFluidSpeech(folder)
            except Exception as error:  # ONNX Runtime raises its own types.
                _loaded[folder] = RuntimeError(f"{type(error).__name__}: {str(error).splitlines()[0][:200]}"
                                               if str(error) else type(error).__name__)
        found = _loaded[folder]
    if isinstance(found, Exception):
        raise found
    return found
