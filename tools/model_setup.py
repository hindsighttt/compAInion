"""Download Parakeet, Fluid Speech Pro, and the voice detector when needed."""

from pathlib import Path
import tarfile
from time import monotonic
import urllib.request

RELEASES = "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models"
PARAKEET = "sherpa-onnx-nemo-parakeet-tdt-0.6b-v3-int8"
PARAKEET_FILES = ("tokens.txt", "encoder.int8.onnx", "decoder.int8.onnx", "joiner.int8.onnx")
FLUID_SPEECH_PRO = "fluid-speech-pro"
FLUID_SPEECH_PRO_URL = (
    "https://huggingface.co/FluidVoice-Labs/fluid-speech-pro-onnx/resolve/fa588e9f87f1b9ad0ca2e2d8f7eaf84dc3803581"
)
FLUID_SPEECH_PRO_FILES = {
    "vocab.txt": 93939,
    "encoder-model.int8.onnx": 955592,
    "encoder-model.int8.onnx.data": 745971712,
    "decoder.int8.onnx": 4797,
    "decoder.int8.onnx.data": 47251456,
    "joiner.int8.onnx": 2754,
    "joiner.int8.onnx.data": 6564352,
}
VAD = "silero_vad.onnx"


def missing_models(models, engine="parakeet", *, include_vad=True):
    models = Path(models)
    missing = []
    if engine == FLUID_SPEECH_PRO:
        for file, size in FLUID_SPEECH_PRO_FILES.items():
            path = models / FLUID_SPEECH_PRO / file
            if not path.is_file() or path.stat().st_size != size:
                missing.append(f"{FLUID_SPEECH_PRO}/{file}")
    elif not all((models / PARAKEET / file).is_file() for file in PARAKEET_FILES):
        missing.append(PARAKEET)
    if include_vad and not (models / VAD).is_file():
        missing.append(VAD)
    return missing


def download(url, destination, label, progress, cancelled, attempts=3, *, expected_size=None):
    """Stream url into destination (via a .part file), reporting progress("label 42%") about twice a second.

    What has arrived stays in the .part file when it is cut off, and the next try or start carries on from there."""
    destination = Path(destination)
    partial = destination.with_name(destination.name + ".part")
    for attempt in range(attempts):
        if cancelled():
            raise RuntimeError("Cancelled")
        try:
            done = partial.stat().st_size if partial.is_file() else 0
            headers = {"User-Agent": "compAInion-setup"}
            if done:
                headers["Range"] = f"bytes={done}-"
            with urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=30) as response:
                if response.status != 206:
                    done = 0
                length = int(response.headers.get("Content-Length") or 0)
                total = expected_size or (done + length if length else 0)
                shown = 0.0
                with partial.open("ab" if done else "wb") as out:
                    while chunk := response.read(1 << 20):
                        if cancelled():
                            raise RuntimeError("Cancelled")
                        out.write(chunk)
                        done += len(chunk)
                        if monotonic() - shown > 0.5:
                            shown = monotonic()
                            progress(f"{label} {done * 100 // total}%" if total else f"{label} {done >> 20} MB")
            if total and done != total:
                if done > total:
                    partial.unlink()
                raise OSError(f"Received {done} bytes, expected {total}")
            partial.replace(destination)
            return
        except (OSError, ValueError) as error:
            if getattr(error, "code", None) == 416:  # Nothing is left to ask for, so it isn't the same file any more.
                partial.unlink(missing_ok=True)
            if attempt == attempts - 1:
                raise RuntimeError(f"Could not download {label.lower()}: {error}. Check your internet connection "
                                   "and start compAInion again.") from error
        finally:
            if partial.is_file() and not partial.stat().st_size:
                partial.unlink()


def ensure_speech_models(models, progress, cancelled=lambda: False, *, engine="parakeet", include_vad=True):
    """Download the requested recognizer and any voice detector it needs."""
    models = Path(models)
    missing = missing_models(models, engine, include_vad=include_vad)
    if not missing:
        return False
    models.mkdir(parents=True, exist_ok=True)
    if VAD in missing:
        download(f"{RELEASES}/{VAD}", models / VAD, "Downloading voice detector", progress, cancelled)
    if PARAKEET in missing:
        archive = models / f"{PARAKEET}.tar.bz2"
        try:
            download(f"{RELEASES}/{PARAKEET}.tar.bz2", archive, "Downloading speech model", progress, cancelled)
            progress("Unpacking speech model")
            with tarfile.open(archive, "r:bz2") as bundle:
                bundle.extractall(models, filter="data")
        except (tarfile.TarError, OSError) as error:
            raise RuntimeError(f"Could not unpack the speech model: {error}") from error
        finally:
            archive.unlink(missing_ok=True)
        if missing_models(models, engine, include_vad=include_vad):
            raise RuntimeError("The speech model download was incomplete. Start compAInion again to retry.")
    if engine == FLUID_SPEECH_PRO:
        folder = models / FLUID_SPEECH_PRO
        folder.mkdir(exist_ok=True)
        for file, size in FLUID_SPEECH_PRO_FILES.items():
            if f"{FLUID_SPEECH_PRO}/{file}" in missing:
                download(f"{FLUID_SPEECH_PRO_URL}/{file}", folder / file, "Downloading Fluid Speech Pro",
                         progress, cancelled, expected_size=size)
    return True
