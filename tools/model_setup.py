"""Download the speech-to-text model on first run, so the installer stays small.

Only the default engine (Parakeet plus the voice-activity detector) is fetched here. The optional Whisper and
Zipformer engines are still installed by setup_speech_to_text.ps1 for development checkouts.
"""

from pathlib import Path
import tarfile
from time import monotonic
import urllib.request

RELEASES = "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models"
PARAKEET = "sherpa-onnx-nemo-parakeet-tdt-0.6b-v3-int8"
PARAKEET_FILES = ("tokens.txt", "encoder.int8.onnx", "decoder.int8.onnx", "joiner.int8.onnx")
VAD = "silero_vad.onnx"


def missing_models(models):
    models = Path(models)
    return [name for name, present in (
        (PARAKEET, all((models / PARAKEET / file).is_file() for file in PARAKEET_FILES)),
        (VAD, (models / VAD).is_file())) if not present]


def download(url, destination, label, progress, cancelled, attempts=3):
    """Stream url into destination (via a .part file), reporting progress("label 42%") about twice a second."""
    destination = Path(destination)
    partial = destination.with_name(destination.name + ".part")
    for attempt in range(attempts):
        try:
            request = urllib.request.Request(url, headers={"User-Agent": "compAInion-setup"})
            with urllib.request.urlopen(request, timeout=30) as response, partial.open("wb") as out:
                total = int(response.headers.get("Content-Length") or 0)
                done, shown = 0, 0.0
                while chunk := response.read(1 << 20):
                    if cancelled():
                        raise RuntimeError("Cancelled")
                    out.write(chunk)
                    done += len(chunk)
                    if monotonic() - shown > 0.5:
                        shown = monotonic()
                        progress(f"{label} {done * 100 // total}%" if total else f"{label} {done >> 20} MB")
            if total and done != total:
                raise OSError("The download ended early")
            partial.replace(destination)
            return
        except (OSError, ValueError) as error:
            partial.unlink(missing_ok=True)
            if attempt == attempts - 1:
                raise RuntimeError(f"Could not download {label.lower()}: {error}. Check your internet connection "
                                   "and start compAInion again.") from error


def ensure_speech_models(models, progress, cancelled=lambda: False):
    """Make sure the default speech model exists under models, downloading what is missing."""
    models = Path(models)
    missing = missing_models(models)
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
        if missing_models(models):
            raise RuntimeError("The speech model download was incomplete. Start compAInion again to retry.")
    return True
