"""What the first start needs before there is a voice session: the microphone, the speech model and the person's name.

Studio runs this next to its first-start window. It reads one command per line and answers with lines of
tab-separated text, so nothing here needs an API key. It stops when Studio closes the pipe.
"""

import argparse
import ctypes
import json
import os
from pathlib import Path
import re
import sys
from threading import Event, Lock, Thread
from time import sleep
import unicodedata

from common import replace_file
from model_setup import ensure_speech_models, missing_models

PRIVACY = r"Software\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\ConsentStore\microphone"
OUTPUT = Lock()
BLOCKED = (4551, 4556, 4557, 4558, 4559, 4580, 4581, 4582)  # As in src/windows_block.hpp.


def say(*fields):
    with OUTPUT:
        print("\t".join(" ".join(str(field).split()) for field in fields), flush=True)


def plain_name(text):
    """The rules she follows herself when she remembers a name (memoryStore in play_lipsync.mjs)."""
    name = " ".join(unicodedata.normalize("NFC", text).split())[:40].strip()
    return "" if any(c in "<>{}[]`" or unicodedata.category(c)[0] == "C" for c in name) else name


def remember_name(directory, text):
    path = directory / "memory.json"
    try:
        memory = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        memory = {}
    if not isinstance(memory, dict):
        memory = {}
    if name := plain_name(text):
        memory["preferredName"] = name
    else:
        memory.pop("preferredName", None)
    directory.mkdir(parents=True, exist_ok=True)
    replace_file(path, json.dumps(memory, ensure_ascii=False, indent=2) + "\n", attempts=5)


def progress_of(message):
    """How far the whole download is, from the message Studio normally shows."""
    if message.startswith("Unpacking"):
        return 0.99
    found = re.search(r"(\d+)%$", message)
    return int(found[1]) / 100 * 0.98 if found and "speech model" in message else None


def blocked_by_windows(error):
    """Whether Windows refused to load a library, such as with Smart App Control, rather than it being missing."""
    if getattr(error, "winerror", None) in BLOCKED:
        return True
    if sys.platform != "win32":
        return False
    text = str(error)  # Python and cffi only put Windows' reason in the message: in words or as a number.
    return any(reason and reason in text or re.search(rf"\b0x{code:x}\b", text)
               for code in BLOCKED for reason in [ctypes.FormatError(code).strip()] if reason != "<no description>")


def microphone_blocked():
    """Whether Windows keeps the microphone from desktop apps, or macOS from this one. Never asks for it."""
    if sys.platform == "darwin":
        import AVFoundation

        status = AVFoundation.AVCaptureDevice.authorizationStatusForMediaType_(AVFoundation.AVMediaTypeAudio)
        return status in (AVFoundation.AVAuthorizationStatusDenied, AVFoundation.AVAuthorizationStatusRestricted)
    import winreg

    for key in (PRIVACY, PRIVACY + r"\NonPackaged"):
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key) as opened:
                if winreg.QueryValueEx(opened, "Value")[0] == "Deny":
                    return True
        except OSError:
            pass
    return False


class Helper:
    def __init__(self, directory, models):
        self.directory, self.models = directory, models
        self.quit, self.ears, self.fetching = Event(), Event(), Event()
        self.commands = Thread(target=self.read_commands, name="commands", daemon=True)

    def read_commands(self):
        for line in sys.stdin:
            command, _, rest = line.rstrip("\r\n").partition(" ")
            if command == "ears":
                (self.ears.set if rest == "1" else self.ears.clear)()
            elif command == "download" and not self.fetching.is_set():
                self.fetching.set()
                Thread(target=self.fetch, name="download", daemon=True).start()
            elif command == "name":
                try:
                    remember_name(self.directory, rest)
                except OSError as error:
                    say("error", f"Could not save your name: {error}")
        self.quit.set()

    def ready(self):
        return not missing_models(self.models)

    def fetch(self):
        def progress(message):
            if (value := progress_of(message)) is not None:
                say("download", f"{value:.4f}")

        try:
            ensure_speech_models(self.models, progress, self.quit.is_set)
            say("download", 1)
        except (OSError, RuntimeError) as error:
            if not self.quit.is_set():
                say("download failed", error)
        finally:
            self.fetching.clear()

    # ----- Hearing -----------------------------------------------------------------------------------
    def controls(self):
        """The same choices the voice session reads: device, muted, mode, talk key held, computer audio."""
        import voice_chat

        settings = voice_chat.read_voice_settings()
        mode = settings.talk_mode if settings.talk_mode in (1, 2) else 0
        _, active, _ = voice_chat.read_talk_state(self.directory / "talk.txt", mode)
        device = settings.device if settings.device in self.microphones else None
        return device, False, mode, bool(mode and active), False

    def stop_hearing(self):
        return self.quit.is_set() or not self.ears.is_set()

    def blocked(self):
        say("blocked", "privacy" if microphone_blocked() else "device")

    def watch_permission(self):
        """macOS only asks once the microphone is opened, and gives silence after a no, so look what was answered."""
        was_blocked = microphone_blocked()
        while not self.quit.wait(0.5):
            is_blocked = microphone_blocked()
            if is_blocked and not was_blocked and self.ears.is_set():
                self.blocked()
            was_blocked = is_blocked

    def show_level(self):
        """Until the speech model is here, the microphone can still be tried."""
        import numpy as np
        import sounddevice as sd

        from speech_to_text import RATE, close_stream, shared_microphone_settings, stream_lock

        loud = 0

        def level(audio, frames, timing, status):
            nonlocal loud
            rms = float(np.sqrt(np.mean(audio * audio)))
            loud += rms >= 0.012
            say("level", f"{rms:.5f}")

        stream, opened, failed = None, None, None
        try:
            while not self.stop_hearing() and not self.ready():
                device, _, mode, active, _ = self.controls()
                wanted = (device, mode) if not mode or active else None
                if stream and wanted != opened:
                    close_stream(stream)
                    stream = None
                    say("level", -1)
                    say("status", "Waiting for talk key")
                    if loud >= 6:
                        say("heard", "")
                if not wanted:
                    failed = None
                elif not stream and wanted != failed:
                    loud = 0
                    try:
                        with stream_lock():
                            stream = sd.InputStream(device=device, samplerate=RATE, channels=1, dtype="float32", blocksize=512,
                                                    callback=level, extra_settings=shared_microphone_settings(sd, device))
                        stream.start()
                        opened = wanted
                        say("status", "Recording" if mode else "Listening")
                    except (OSError, ValueError, sd.PortAudioError):
                        failed = wanted  # Not again until something is changed.
                        if stream:
                            close_stream(stream)
                            stream = None
                        self.blocked()
                if stream and not mode and loud >= 24:
                    loud = 0
                    say("heard", "")
                sleep(0.03)
        finally:
            if stream:
                close_stream(stream)
                say("level", -1)

    def hear(self):
        import voice_chat
        from speech_to_text import listen

        if microphone_blocked():
            self.blocked()
        self.microphones = voice_chat.write_microphone_list()
        say("microphones", *(f"{index}={label}" for index, label in self.microphones.items()))
        if not self.ready():
            self.show_level()
        if self.stop_hearing():
            return

        def status(message):
            if message == "Microphone unavailable":
                self.blocked()
            else:
                say("status", message)

        args = argparse.Namespace(engine="parakeet", gpu=False, models=self.models, threads=min(6, os.cpu_count() or 1), json=False,
                                  language=None, device=None)
        listen(args, on_final=lambda text: say("heard", text), should_stop=self.stop_hearing, input_controls=self.controls,
               on_status=status, on_meter=lambda rms: say("level", -1 if rms is None else f"{rms:.5f}"))

    def run(self):
        try:
            import sounddevice  # noqa: F401
            import sherpa_onnx  # noqa: F401
            import voice_chat
        except (ImportError, OSError) as error:
            say("packages", "blocked" if blocked_by_windows(error) else "missing", error)
            return 1
        voice_chat.VOICE_DIR = self.directory
        self.directory.mkdir(parents=True, exist_ok=True)
        replace_file(self.directory / "talk.txt", "0\n", attempts=10)
        say("packages", "ok")
        if self.ready():
            say("download", 1)
        self.commands.start()
        if sys.platform == "darwin":
            Thread(target=self.watch_permission, name="permission", daemon=True).start()
        while not self.quit.is_set():
            if not self.ears.wait(0.1):
                continue
            try:
                # Microphones that were plugged in since are only found after a fresh start.
                sounddevice._terminate()
                sounddevice._initialize()
                self.hear()
            except Exception as error:  # Hearing must not take the rest of the setup down with it.
                print(f"Hearing: {error!r}", file=sys.stderr, flush=True)
                self.blocked()
                while not self.stop_hearing():
                    sleep(0.05)
        return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="The voice chat folder")
    parser.add_argument("--models", type=Path, default=Path(__file__).resolve().parents[1] / "build" / "stt-models")
    args = parser.parse_args()
    for stream in (sys.stdin, sys.stdout):
        stream.reconfigure(encoding="utf-8", errors="replace")
    code = Helper(args.directory.resolve(), args.models).run()
    sys.stdout.flush()
    os._exit(code)  # A download may still be waiting for the network.


if __name__ == "__main__":
    main()
