"""Try local speech recognition on a microphone or the same audio file."""

import argparse
from contextlib import ExitStack, contextmanager, nullcontext, suppress
import json
import os
from pathlib import Path
from queue import Empty, Full, Queue
import re
import subprocess
import sys
from threading import Event, Lock, Thread
from time import perf_counter, sleep
import unicodedata

import numpy as np

from live_transcript import latest_samples
from model_setup import FLUID_SPEECH_PRO, FLUID_SPEECH_PRO_FILES, PARAKEET, ensure_speech_models, missing_models

RATE = 16000
CORNER_PEEK_TALK_MODE = 3
SYSTEM_AUDIO_TALK_MODE = 4
MODEL_DIR = Path(__file__).resolve().parents[1] / "build" / "stt-models"
ZIPFORMER = "sherpa-onnx-streaming-zipformer-en-20M-2023-02-17"
ENGINES = ("parakeet", FLUID_SPEECH_PRO, "whisper", "whisper-base", "zipformer")
# The longest audio handed to the recognizer in one call. Longer recordings are decoded in pieces cut at
# their quietest moment, so there is no limit on how long the user may talk.
DECODE_PIECE = 28 * RATE
# Hands-free mode: the voice detector splits continuous speech after this many seconds. Such a split is
# not the end of what the user is saying, so its text is held until they actually pause.
MAX_SPEECH_SECONDS = 12
# After a split, how long without detected speech before the held text is sent anyway.
CONTINUE_GRACE_SECONDS = 1.5
# PortAudio is not thread-safe, and her stream closes just as dictation opens its own.
STREAM_LOCK = Lock()
STREAM_LOCK_SECONDS = 2.0


def split_long_audio(audio, limit=DECODE_PIECE, frame=RATE // 10):
    """Cut audio into pieces of at most `limit` samples, each cut at the quietest 0.1 s in its last third."""
    pieces = []
    start = 0
    while audio.size - start > limit:
        low = start + limit * 2 // 3
        window = audio[low:start + limit]
        frames = window[:window.size // frame * frame].reshape(-1, frame)
        cut = low + int(np.argmin(np.mean(frames * frames, axis=1))) * frame + frame // 2
        pieces.append(audio[start:cut])
        start = cut
    pieces.append(audio[start:])
    return pieces


def decode_long(decode, audio):
    """Transcribe audio of any length by decoding it piece by piece."""
    texts = (decode(np.pad(piece, (0, RATE // 4))) for piece in split_long_audio(audio))
    return " ".join(text for text in texts if text).strip()


def model_file(folder, name):
    path = folder / name
    if not path.is_file() or path.stat().st_size == 0:
        setup = "Setup.command" if sys.platform == "darwin" else "tools/setup_speech_to_text.ps1"
        raise FileNotFoundError(f"Missing {path.name}. Run {setup}.")
    return str(path)


def load_gpu_engine(args):
    """Fluid Speech Pro on the graphics card, or on the processor when the card can't be used or stops working."""
    import gpu_speech

    def give_up(error):
        print(f"The graphics card can't transcribe, so the processor does: {error}", file=sys.stderr, flush=True)
        if notify := getattr(args, "on_gpu_failed", None):
            notify()
        return load_engine(FLUID_SPEECH_PRO, argparse.Namespace(**{**vars(args), "gpu": False}))[0]

    try:
        recognize = gpu_speech.load(args.models)
    except FileNotFoundError:
        raise
    except Exception as error:
        return give_up(error)
    fallback = None
    switching = Lock()

    def decode(samples):
        nonlocal fallback
        if fallback is None:
            try:
                if samples.size > gpu_speech.MAX_SAMPLES:
                    return decode_long(recognize, samples)
                return recognize(samples)
            except Exception as error:  # For example, the driver restarted or a game took all its memory.
                with switching:
                    if fallback is None:
                        fallback = give_up(error)
        return fallback(samples)

    return decode


def load_engine(name, args):
    if name == FLUID_SPEECH_PRO and getattr(args, "gpu", False):
        return load_gpu_engine(args), None

    if name in ("whisper", "whisper-base"):
        from faster_whisper import WhisperModel

        folder = args.models / ("whisper-turbo" if name == "whisper" else name)
        model_file(folder, "model.bin")
        model_file(folder, "tokenizer.json")
        model = WhisperModel(str(folder), device=args.whisper_device,
                             compute_type="int8_float16" if args.whisper_device == "cuda" else "int8",
                             cpu_threads=args.threads, local_files_only=True)

        def decode(samples):
            segments, _ = model.transcribe(samples, language=args.language, beam_size=3,
                                           condition_on_previous_text=False)
            return " ".join(segment.text.strip() for segment in segments).strip()

        return decode, None

    import sherpa_onnx

    if name in ("parakeet", FLUID_SPEECH_PRO):
        fluid_pro = name == FLUID_SPEECH_PRO
        folder = args.models / (FLUID_SPEECH_PRO if fluid_pro else PARAKEET)
        if fluid_pro:
            for file in FLUID_SPEECH_PRO_FILES:
                model_file(folder, file)
        recognizer = sherpa_onnx.OfflineRecognizer.from_transducer(
            encoder=model_file(folder, "encoder-model.int8.onnx" if fluid_pro else "encoder.int8.onnx"),
            decoder=model_file(folder, "decoder.int8.onnx"),
            joiner=model_file(folder, "joiner.int8.onnx"),
            tokens=model_file(folder, "vocab.txt" if fluid_pro else "tokens.txt"),
            model_type="nemo_transducer", sample_rate=RATE, num_threads=args.threads)

        def decode(samples):
            stream = recognizer.create_stream()
            stream.accept_waveform(RATE, samples)
            recognizer.decode_stream(stream)
            return stream.result.text.strip()

        return decode, None

    folder = args.models / ZIPFORMER
    recognizer = sherpa_onnx.OnlineRecognizer.from_transducer(
        encoder=model_file(folder, "encoder-epoch-99-avg-1.int8.onnx"),
        decoder=model_file(folder, "decoder-epoch-99-avg-1.onnx"),
        joiner=model_file(folder, "joiner-epoch-99-avg-1.int8.onnx"),
        tokens=model_file(folder, "tokens.txt"), num_threads=args.threads, sample_rate=RATE,
        enable_endpoint_detection=True, rule1_min_trailing_silence=1.6,
        # Rule 3 ends an utterance after this many seconds even mid-sentence; keep it out of the way
        # so only a real pause (rules 1 and 2) ends what the user is saying.
        rule2_min_trailing_silence=0.55, rule3_min_utterance_length=3600)

    def decode(samples):
        stream = recognizer.create_stream()
        stream.accept_waveform(RATE, samples)
        stream.accept_waveform(RATE, np.zeros(RATE // 4, dtype=np.float32))
        stream.input_finished()
        while recognizer.is_ready(stream):
            recognizer.decode_stream(stream)
        return recognizer.get_result(stream).strip()

    return decode, recognizer


def word_error_rate(reference, hypothesis):
    def words(value):
        return re.findall(r"[^\W_]+(?:'[^\W_]+)*", unicodedata.normalize("NFKC", value)
                          .casefold().replace("’", "'"))

    expected, actual = words(reference), words(hypothesis)
    if not expected:
        raise ValueError("The reference transcript needs at least one word.")
    previous = list(range(len(actual) + 1))
    for index, word in enumerate(expected, 1):
        row = [index]
        for j, other in enumerate(actual, 1):
            row.append(min(row[-1] + 1, previous[j] + 1, previous[j - 1] + (word != other)))
        previous = row
    return previous[-1] / len(expected)


def emit(args, engine, event, text, **metrics):
    if args.json:
        print(json.dumps(dict(event=event, engine=engine, text=text, **metrics), ensure_ascii=True), flush=True)
    elif event in ("partial", "final"):
        print(f"[{event}] {text}", flush=True)
    else:
        accuracy = f", WER {metrics['wer']:.1%}" if "wer" in metrics else ""
        print(f"{engine}: {metrics['seconds']:.2f}s decode, {metrics['load_seconds']:.2f}s load{accuracy}\n{text}",
              flush=True)


def compare_file(args):
    if not args.file.is_file():
        raise FileNotFoundError(args.file)
    decoded = subprocess.run(
        ["ffmpeg", "-nostdin", "-v", "error", "-i", str(args.file.resolve()), "-vn",
         "-ac", "1", "-ar", str(RATE), "-f", "f32le", "pipe:1"],
        capture_output=True, check=False)
    if decoded.returncode:
        raise ValueError(decoded.stderr.decode(errors="replace").strip() or "FFmpeg could not decode the file.")
    audio = np.frombuffer(decoded.stdout, dtype="<f4").copy()
    if not audio.size:
        raise ValueError("The input file contains no audio.")
    reference = args.reference.read_text(encoding="utf-8-sig") if args.reference else None
    engines = (args.engine,)
    if args.engine == "all":
        engines = tuple(name for name in ENGINES if name != FLUID_SPEECH_PRO or not missing_models(
            args.models, FLUID_SPEECH_PRO, include_vad=False))
    for name in engines:
        start = perf_counter()
        decode, streaming = load_engine(name, args)
        loaded = perf_counter()
        text = decode(audio)
        elapsed = perf_counter() - loaded
        metrics = dict(seconds=elapsed, load_seconds=loaded - start, audio_seconds=audio.size / RATE)
        if reference is not None:
            metrics["wer"] = word_error_rate(reference, text)
        emit(args, name, "transcript", text, **metrics)
        del decode, streaming


def shared_microphone_settings(sd, device):
    if sys.platform != "win32":
        return None
    info = sd.query_devices(device, kind="input")
    backend = sd.query_hostapis(info["hostapi"])["name"]
    if backend == "Windows WASAPI":
        return sd.WasapiSettings(exclusive=False, auto_convert=True)
    if backend not in ("MME", "Windows DirectSound"):
        raise ValueError(f"{info['name']} ({backend}) cannot be used for shared microphone capture.")
    return None


@contextmanager
def stream_lock():
    """Held while a PortAudio stream is constructed or closed, never for start or stop: those touch only their
    own stream. It gives up rather than wait for ever behind a call that hangs."""
    if not STREAM_LOCK.acquire(timeout=STREAM_LOCK_SECONDS):
        raise OSError("The audio system is not responding.")
    try:
        yield
    finally:
        STREAM_LOCK.release()


def close_stream(stream):
    try:
        stream.stop()  # Waits for the last blocks, so it stays outside the lock.
    finally:
        try:
            with stream_lock():
                stream.close()
        except OSError as error:  # Left open but stopped; closing beside a hung call could crash.
            print(f"Could not close the microphone: {error}", file=sys.stderr, flush=True)


class HerPreview:
    """The listener's side of a LiveTranscript it shares with dictation: while the user dictates, and once the
    screen holds dictation's words, only something of hers that the listener put there may be changed."""

    def __init__(self, live, dictation):
        self.live, self.dictation = live, dictation
        self.showing = False

    def __getattr__(self, name):  # on(), close() and `settled` are the same for both.
        return getattr(self.live, name)

    def _dictating(self):
        if self.dictation.active:
            self.showing = False  # Dictation cleared the screen when it began.
            return True
        return False

    def due(self):
        return not self._dictating() and self.live.due()

    def offer(self, audio, before=None):
        if not self._dictating():
            self.showing = True
            self.live.offer(audio, before)

    def show(self, text):
        if not self._dictating():
            self.showing = True
            self.live.show(text)

    def finish(self, text):
        if not self._dictating():
            self.showing = False
            self.live.finish(text)

    def hold(self):
        if not self._dictating() and self.showing:
            self.live.hold()

    def clear(self):
        if not self._dictating() and self.showing:
            self.showing = False
            self.live.clear()


def listen(args, on_final=None, should_stop=None, input_controls=None, on_status=None, on_meter=None,
           on_idle=None, live=None, dictation=None):
    """on_idle() is polled between utterances; it may return a callable to run with the mic muted.
    live is an optional LiveTranscript that shows the words while the user is still talking.
    dictation is an optional Dictation that shares the recognizer; she hears nothing while it records."""
    import sounddevice as sd

    decode, streaming = load_engine(args.engine, args)
    recognizing = nullcontext()
    if live or dictation:
        # The preview and dictation use the same recognizer on their own threads, one decode at a time.
        recognize, recognizing = decode, Lock()

        def decode(samples):
            with recognizing:
                return recognize(samples)

        if live and live.load is None:
            live.decode = decode

    def decode_stream():
        while streaming.is_ready(stream):
            with recognizing:  # One step at a time, so another thread's decode can get in between.
                streaming.decode_stream(stream)

    window = 512
    if streaming:
        stream = streaming.create_stream()
    else:
        import sherpa_onnx

        config = sherpa_onnx.VadModelConfig()
        config.sample_rate = RATE
        config.silero_vad.model = model_file(args.models, "silero_vad.onnx")
        config.silero_vad.min_silence_duration = 0.4
        config.silero_vad.max_speech_duration = MAX_SPEECH_SECONDS
        window = config.silero_vad.window_size
        vad = sherpa_onnx.VoiceActivityDetector(config, buffer_size_in_seconds=20)

    meter_until = 0.0
    # Text of speech the detector split because it ran long; sent as one turn once the user pauses.
    pending_texts = []
    pending_at = 0.0

    def update_meter(samples, speech=None):
        nonlocal meter_until
        if on_meter is None:
            return
        if dictation is not None and dictation.active:  # The meter is dictation's until it is done.
            meter_until = 0.0
            return
        if samples is None:
            meter_until = 0.0
            on_meter(None)
            return
        rms = float(np.sqrt(np.mean(samples * samples)))
        now = perf_counter()
        if speech or (speech is None and rms >= 0.012):
            meter_until = now + 0.26
        on_meter(rms if now < meter_until else None)

    def finish_pending():
        text = " ".join(pending_texts).strip()
        pending_texts.clear()
        if text:
            finish_turn(text)
        if on_status:
            on_status("Listening")

    def emit_segments():
        nonlocal pending_at
        while not vad.empty():
            samples = np.asarray(vad.front.samples, dtype=np.float32)
            vad.pop()
            # A segment this long was split by the detector's length limit while the user kept talking.
            split = samples.size >= (MAX_SPEECH_SECONDS - 0.5) * RATE
            if not split:
                update_meter(None)
                if on_status:
                    on_status("Transcribing speech")
            text = decode(np.pad(samples, (0, RATE // 4)))
            if text:
                pending_texts.append(text)
            if split:
                pending_at = perf_counter()
                continue
            finish_pending()
        finish_stale_pending()

    def finish_stale_pending():
        # The user stopped right at a split, so no shorter segment follows to end the turn.
        if (pending_texts and not dictated and not vad.is_speech_detected()
                and perf_counter() - pending_at > CONTINUE_GRACE_SECONDS):
            finish_pending()

    last_partial = ""
    captured = Queue(maxsize=RATE * 8 // window)
    muted = Event()
    dropped = False
    dictated = False  # Dictation began while her input was open; what she had half heard must be dropped.

    def clear_capture():
        while True:
            try:
                captured.get_nowait()
            except Empty:
                return

    def finish_turn(text):
        update_meter(None)
        if live:
            live.finish(text)
        if on_final is None:
            emit(args, args.engine, "final", text)
            return
        run_muted(lambda: on_final(text))

    def dictating(use_system_audio):
        # Computer audio is not the user's voice, so she keeps hearing it.
        return dictation is not None and not use_system_audio and dictation.active

    def read_controls():
        if input_controls is None:
            values = args.device, False, 0, False, bool(getattr(args, "system_audio", False))
        else:
            values = input_controls()
            if len(values) == 4:
                values = (*values, False)
        if dictating(values[4]):
            return (values[0], True, *values[2:])
        return values

    def run_muted(action):
        """Run a reply with the mic muted. In push-to-talk, pressing the key interrupts it and records at once."""
        muted.set()
        interrupted = Event()
        finished = Event()
        watcher = None
        if manual and input_controls is not None:
            initially_active = read_controls()[3]
            current_system = manual == SYSTEM_AUDIO_TALK_MODE

            def watch():
                nonlocal talking, active_input, released_during_reply, dictated
                previous = initially_active
                while not finished.wait(0.02):
                    device, is_muted, mode, active, use_system_audio = read_controls()
                    if interrupted.is_set():
                        if not active or is_muted or mode != manual or use_system_audio != current_system:
                            # Closing may come before the callback notices, so note it here as well.
                            dictated |= dictating(use_system_audio)
                            close_input()
                            released_during_reply = True
                            return
                    elif active and not previous and not is_muted and mode == manual and use_system_audio == current_system:
                        clear_capture()
                        talking = True
                        muted.clear()
                        active_input = ("system", False) if use_system_audio else ("mic", device, False, False)
                        if open_input(device, use_system_audio):
                            interrupted.set()
                        else:
                            talking = False
                            muted.set()
                    previous = active

            watcher = Thread(target=watch, name="talk-interrupt", daemon=True)
            watcher.start()
        try:
            action()
        finally:
            finished.set()
            if watcher is not None:
                watcher.join()
            if interrupted.is_set() and input_open:
                # Status and meter updates belong on this thread; the watcher only flips capture on.
                if on_meter:
                    on_meter(0.0)
                if on_status:
                    on_status("Listening to computer" if manual == SYSTEM_AUDIO_TALK_MODE else "Recording")
            elif not interrupted.is_set():
                clear_capture()
                if not streaming:
                    vad.reset()
                muted.clear()

    def record(audio, frames, timing, status):
        nonlocal dropped, dictated
        # Checked here too: the listener may be busy for the whole of a short dictation.
        if dictating(active_input[0] == "system"):
            dictated = True
            return
        if muted.is_set() or (manual and not talking):
            return
        dropped |= bool(status.input_overflow)
        try:
            captured.put_nowait(audio[:, 0].copy())
        except Full:
            dropped = True

    active_input = None
    input_open = False
    released_during_reply = False
    announced_input = False
    next_check = 0.0
    manual = 0
    talking = False
    manual_chunks = []
    manual_samples = 0

    def idle_status():
        if manual == CORNER_PEEK_TALK_MODE:
            return "Waiting for Corner Peek"
        return "Waiting for talk key" if manual else "Listening"

    def append_manual(samples):
        # No length cap: the whole recording is kept (about 3.8 MB per minute) and decoded in pieces.
        nonlocal manual_samples
        manual_chunks.append(samples)
        manual_samples += samples.size

    def open_input(device, use_system_audio):
        nonlocal input_open, announced_input
        try:
            if use_system_audio:
                from system_audio import SystemAudioStream

                capture.enter_context(SystemAudioStream(samplerate=RATE, blocksize=window, callback=record))
            else:
                with stream_lock():
                    stream = sd.InputStream(
                        device=device, samplerate=RATE, channels=1, dtype="float32", latency="low",
                        blocksize=window, callback=record, extra_settings=shared_microphone_settings(sd, device))
                try:
                    stream.start()
                except BaseException:
                    close_stream(stream)
                    raise
                capture.callback(close_stream, stream)
        except (OSError, RuntimeError, ValueError, sd.PortAudioError) as error:
            if input_controls is None:
                raise
            message = "Computer audio unavailable" if use_system_audio else "Microphone unavailable"
            print(f"{message}: {error}", file=sys.stderr, flush=True)
            if on_status:
                on_status(message)
            return False
        input_open = True
        if not announced_input and not use_system_audio:
            print(f"Listening with {args.engine}. Press Ctrl+C to stop.", file=sys.stderr, flush=True)
            announced_input = True
        return True

    def close_input():
        nonlocal input_open
        capture.close()
        input_open = False

    def finish_manual_capture():
        nonlocal talking, manual_samples, released_during_reply
        close_input()
        talking = False
        released_during_reply = False
        update_meter(None)
        if live:
            live.hold()
        while True:
            try:
                append_manual(captured.get_nowait())
            except Empty:
                break
        audio = np.concatenate(manual_chunks) if manual_samples >= RATE // 8 else None
        manual_chunks.clear()
        manual_samples = 0
        if audio is None or float(np.sqrt(np.mean(audio * audio))) < 0.001:
            if live:
                live.clear()
            return
        if on_status:
            on_status("Transcribing speech")
        text = decode_long(decode, audio)
        if text:
            finish_turn(text)
        elif live:
            live.clear()

    if dictation is not None:
        try:
            dictation.start(decode, live)
        except Exception as error:
            print(f"Dictation unavailable: {type(error).__name__}: {error}", file=sys.stderr, flush=True)
            with suppress(Exception):
                dictation.close()
            dictation = None
    if live and dictation:
        live = HerPreview(live, dictation)

    try:
        with ExitStack() as capture:
            while True:
                if should_stop is not None and should_stop():
                    return
                if perf_counter() >= next_check:
                    next_check = perf_counter() + 0.02
                    device, is_muted, manual_mode, talk_active, use_system_audio = read_controls()
                    controls = (("system", False) if use_system_audio
                                else ("mic", device, is_muted, dictating(False)))
                    mode_changed = manual_mode != manual
                    input_changed = active_input != controls
                    if dictated:  # Handled like any input change below, which drops what she had heard.
                        dictated = released_during_reply = False
                        input_changed = True
                    manual_released = not input_changed and not mode_changed and not talk_active
                    system_ended = manual == SYSTEM_AUDIO_TALK_MODE and not use_system_audio
                    peek_ended = not input_changed and manual == CORNER_PEEK_TALK_MODE and manual_mode == 0
                    if talking and (manual_released or system_ended or peek_ended or released_during_reply):
                        finish_manual_capture()
                        if on_status and not talking:
                            on_status(idle_status())
                        continue
                    if input_changed or mode_changed:
                        close_input()
                        update_meter(None)
                        if live:
                            live.clear()
                        manual_chunks.clear()
                        manual_samples = 0
                        talking = False
                        manual = manual_mode
                        clear_capture()
                        if active_input is not None:
                            if streaming:
                                stream = streaming.create_stream()
                                last_partial = ""
                            else:
                                vad.reset()
                                pending_texts.clear()
                        active_input = controls
                    wants_to_talk = bool(manual and talk_active and not is_muted)
                    if input_changed or mode_changed or talking != wants_to_talk:
                        talking = wants_to_talk
                        if is_muted:
                            if on_status:
                                on_status("Microphone muted")
                        elif not manual or talking:
                            if open_input(device, use_system_audio):
                                if on_status:
                                    on_status(("Listening to computer" if use_system_audio else "Recording")
                                              if talking else idle_status())
                                if talking and on_meter:
                                    on_meter(0.0)
                        elif on_status:
                            on_status(idle_status())
                if on_idle is not None and not talking and not manual_samples and not pending_texts and not (
                        last_partial if streaming else vad.is_speech_detected()):
                    action = on_idle()
                    if action is not None:
                        update_meter(None)
                        run_muted(action)
                        if on_status and not talking:
                            on_status("Microphone muted" if read_controls()[1] else idle_status())
                        continue
                if live:
                    live.on()
                if not input_open:
                    sleep(0.02)
                    continue
                try:
                    samples = captured.get(timeout=0.05 if input_controls else 0.25)
                except Empty:
                    if not streaming and not manual:
                        finish_stale_pending()
                    continue
                if dropped:
                    print("Microphone overrun. Some samples were dropped.", file=sys.stderr)
                    dropped = False
                if manual:
                    if talking:
                        update_meter(samples, True)
                        append_manual(samples)
                        if live and live.due():
                            live.offer(latest_samples(manual_chunks, manual_samples, live.settled))
                elif streaming:
                    update_meter(samples)
                    stream.accept_waveform(RATE, samples)
                    decode_stream()
                    text = streaming.get_result(stream).strip()
                    if streaming.is_endpoint(stream):
                        if text:
                            finish_turn(text)
                        if on_status:
                            on_status("Listening")
                        streaming.reset(stream)
                        last_partial = ""
                    elif text and text != last_partial:
                        if on_status:
                            on_status("Transcribing speech")
                        emit(args, args.engine, "partial", text)
                        if live:
                            live.show(text)
                        last_partial = text
                else:
                    vad.accept_waveform(samples)
                    if on_meter:
                        update_meter(samples, vad.is_speech_detected())
                    emit_segments()
                    if live:
                        if vad.is_speech_detected():
                            if live.due():
                                live.offer(np.asarray(vad.current_segment.samples, dtype=np.float32),
                                           " ".join(pending_texts))
                        elif not pending_texts:
                            live.clear()  # The detector dropped a sound that was not speech.
    except KeyboardInterrupt:
        if on_final is not None:
            return
        if streaming:
            stream.accept_waveform(RATE, np.zeros(RATE // 4, dtype=np.float32))
            stream.input_finished()
            decode_stream()
            text = streaming.get_result(stream).strip()
            if text:
                emit(args, args.engine, "final", text)
        else:
            vad.flush()
            emit_segments()
            if pending_texts:
                finish_pending()
    except sd.PortAudioError as error:
        raise RuntimeError(f"{error}. Try another input with --devices and --device.") from error
    finally:
        update_meter(None)
        if dictation is not None:
            dictation.close()  # Before the preview, which a paste in progress still writes to.
        if live:
            live.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--file", type=Path, help="Audio file for transcription or comparison")
    source.add_argument("--mic", action="store_true", help="Listen on the microphone until Ctrl+C")
    source.add_argument("--system-audio", action="store_true", help="Listen to what the computer plays until Ctrl+C")
    source.add_argument("--devices", action="store_true", help="List local audio devices")
    parser.add_argument("--engine", choices=(*ENGINES, "all"))
    parser.add_argument("--models", type=Path, default=MODEL_DIR)
    parser.add_argument("--reference", type=Path, help="UTF-8 reference transcript for word error rate")
    parser.add_argument("--threads", type=int, default=min(6, os.cpu_count() or 1))
    parser.add_argument("--language", help="Whisper language code, e.g. en, fr or nl. Default is auto.")
    parser.add_argument("--whisper-device", choices=("cpu", "cuda"), default="cpu")
    parser.add_argument("--gpu", action="store_true", help="Run Fluid Speech Pro on the graphics card")
    parser.add_argument("--device", type=int, help="Input device index from --devices")
    parser.add_argument("--json", action="store_true", help="Emit JSON lines for a caller to consume")
    args = parser.parse_args()
    args.engine = args.engine or ("all" if args.file else "parakeet")
    if (args.mic or args.system_audio) and args.engine == "all":
        parser.error("Choose one engine for live listening mode.")
    if args.threads < 1:
        parser.error("--threads must be at least one.")
    try:
        if args.devices:
            import sounddevice as sd

            print(sd.query_devices())
        elif args.mic or args.system_audio:
            if args.engine == FLUID_SPEECH_PRO:
                ensure_speech_models(args.models, lambda status: print(status, file=sys.stderr),
                                     engine=FLUID_SPEECH_PRO)
            listen(args)
        else:
            if args.engine == FLUID_SPEECH_PRO and args.file.is_file():
                ensure_speech_models(args.models, lambda status: print(status, file=sys.stderr),
                                     engine=FLUID_SPEECH_PRO, include_vad=False)
            compare_file(args)
    except (ValueError, RuntimeError, OSError) as error:
        parser.exit(1, f"Speech recognition: {error}\n")


if __name__ == "__main__":
    main()
