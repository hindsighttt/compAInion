"""Try local speech recognition on a microphone or the same audio file."""

import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
from queue import Empty, Full, Queue
import re
import subprocess
import sys
from threading import Event, Thread
from time import perf_counter, sleep
import unicodedata

import numpy as np

RATE = 16000
CORNER_PEEK_TALK_MODE = 3
SYSTEM_AUDIO_TALK_MODE = 4
MODEL_DIR = Path(__file__).resolve().parents[1] / "build" / "stt-models"
PARAKEET = "sherpa-onnx-nemo-parakeet-tdt-0.6b-v3-int8"
ZIPFORMER = "sherpa-onnx-streaming-zipformer-en-20M-2023-02-17"
ENGINES = ("parakeet", "whisper", "whisper-base", "zipformer")
# The longest audio handed to the recognizer in one call. Longer recordings are decoded in pieces cut at
# their quietest moment, so there is no limit on how long the user may talk.
DECODE_PIECE = 28 * RATE
# Hands-free mode: the voice detector splits continuous speech after this many seconds. Such a split is
# not the end of what the user is saying, so its text is held until they actually pause.
MAX_SPEECH_SECONDS = 12
# After a split, how long without detected speech before the held text is sent anyway.
CONTINUE_GRACE_SECONDS = 1.5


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
        raise FileNotFoundError(f"Missing {path.name}. Run tools/setup_speech_to_text.ps1.")
    return str(path)


def load_engine(name, args):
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

    if name == "parakeet":
        folder = args.models / PARAKEET
        recognizer = sherpa_onnx.OfflineRecognizer.from_transducer(
            encoder=model_file(folder, "encoder.int8.onnx"),
            decoder=model_file(folder, "decoder.int8.onnx"),
            joiner=model_file(folder, "joiner.int8.onnx"), tokens=model_file(folder, "tokens.txt"),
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
    for name in ENGINES if args.engine == "all" else (args.engine,):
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


def listen(args, on_final=None, should_stop=None, input_controls=None, on_status=None, on_meter=None,
           on_idle=None):
    """on_idle() is polled between utterances; it may return a callable to run with the mic muted."""
    import sounddevice as sd

    decode, streaming = load_engine(args.engine, args)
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
        if pending_texts and not vad.is_speech_detected() and perf_counter() - pending_at > CONTINUE_GRACE_SECONDS:
            finish_pending()

    last_partial = ""
    captured = Queue(maxsize=RATE * 8 // window)
    muted = Event()
    dropped = False

    def clear_capture():
        while True:
            try:
                captured.get_nowait()
            except Empty:
                return

    def finish_turn(text):
        update_meter(None)
        if on_final is None:
            emit(args, args.engine, "final", text)
            return
        run_muted(lambda: on_final(text))

    def read_controls():
        if input_controls is None:
            return args.device, False, 0, False, bool(getattr(args, "system_audio", False))
        values = input_controls()
        if len(values) == 4:
            return (*values, False)
        return values

    def run_muted(action):
        """Run a reply with the mic muted. In push-to-talk, pressing the key interrupts it and records at once."""
        nonlocal talking, manual_samples
        muted.set()
        interrupted = Event()
        finished = Event()
        watcher = None
        if manual and input_open and input_controls is not None:
            initially_active = read_controls()[3]
            current_system = manual == SYSTEM_AUDIO_TALK_MODE

            def watch():
                nonlocal talking, manual_samples
                previous = initially_active
                while not finished.wait(0.02):
                    _, _, _, active, next_system = read_controls()
                    if active and not previous and next_system == current_system:
                        # Start capturing before anything else so the first word isn't clipped.
                        # The chat side sees the same key press and stops her speech.
                        manual_chunks.clear()
                        manual_samples = 0
                        clear_capture()
                        talking = True
                        interrupted.set()
                        muted.clear()
                        return
                    previous = active

            watcher = Thread(target=watch, name="talk-interrupt", daemon=True)
            watcher.start()
        try:
            action()
        finally:
            finished.set()
            if watcher is not None:
                watcher.join()
            if interrupted.is_set():
                # Status and meter updates belong on this thread; the watcher only flips capture on.
                if on_meter:
                    on_meter(0.0)
                if on_status:
                    on_status("Listening to computer" if manual == SYSTEM_AUDIO_TALK_MODE else "Recording")
            else:
                clear_capture()
                if not streaming:
                    vad.reset()
                muted.clear()

    def record(audio, frames, timing, status):
        nonlocal dropped
        if muted.is_set() or (manual and not talking):
            return
        dropped |= bool(status.input_overflow)
        try:
            captured.put_nowait(audio[:, 0].copy())
        except Full:
            dropped = True

    active_input = None
    input_open = False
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

    def submit_manual():
        if manual_samples < RATE // 8:
            return
        audio = np.concatenate(manual_chunks)
        if float(np.sqrt(np.mean(audio * audio))) < 0.001:
            return
        if on_status:
            on_status("Transcribing speech")
        text = decode_long(decode, audio)
        if text:
            finish_turn(text)

    def finish_manual_capture():
        nonlocal talking, manual_samples
        talking = False
        update_meter(None)
        while True:
            try:
                append_manual(captured.get_nowait())
            except Empty:
                break
        submit_manual()
        manual_chunks.clear()
        manual_samples = 0
        clear_capture()

    try:
        with ExitStack() as capture:
            while True:
                if should_stop is not None and should_stop():
                    return
                if on_idle is not None and not talking and not manual_samples and not pending_texts and not (
                        last_partial if streaming else vad.is_speech_detected()):
                    action = on_idle()
                    if action is not None:
                        update_meter(None)
                        run_muted(action)
                        if on_status and not talking:
                            on_status(idle_status() if input_open else "Microphone muted")
                        continue
                if perf_counter() >= next_check:
                    next_check = perf_counter() + 0.04
                    device, is_muted, manual_mode, talk_active, use_system_audio = read_controls()
                    controls = ("system", False) if use_system_audio else ("mic", device, is_muted)
                    mode_changed = manual_mode != manual
                    input_changed = active_input != controls
                    if input_open and manual == SYSTEM_AUDIO_TALK_MODE and talking and (not use_system_audio or not talk_active):
                        capture.close()
                        input_open = False
                        finish_manual_capture()
                    elif input_open and not input_changed and manual == CORNER_PEEK_TALK_MODE and manual_mode == 0 and talking:
                        finish_manual_capture()
                    if input_changed or mode_changed:
                        update_meter(None)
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
                    if active_input != controls:
                        capture.close()
                        clear_capture()
                        active_input = controls
                        input_open = False
                        if use_system_audio:
                            try:
                                from system_audio import SystemAudioStream

                                talking = bool(manual and talk_active)
                                capture.enter_context(SystemAudioStream(
                                    samplerate=RATE, blocksize=window, callback=record))
                                input_open = True
                                if talking and on_meter:
                                    on_meter(0.0)
                            except (OSError, RuntimeError) as error:
                                talking = False
                                if input_controls is None:
                                    raise
                                print(f"Computer audio unavailable: {error}", file=sys.stderr, flush=True)
                                if on_status:
                                    on_status("Computer audio unavailable")
                        elif is_muted:
                            if on_status:
                                on_status("Microphone muted")
                        else:
                            try:
                                capture.enter_context(sd.InputStream(
                                    device=device, samplerate=RATE, channels=1, dtype="float32",
                                    latency="low", blocksize=window, callback=record))
                                input_open = True
                                print(f"Listening with {args.engine}. Press Ctrl+C to stop.", file=sys.stderr, flush=True)
                            except sd.PortAudioError as error:
                                if input_controls is None:
                                    raise
                                print(f"Microphone unavailable: {error}. Select another microphone in Voice.",
                                      file=sys.stderr, flush=True)
                                if on_status:
                                    on_status("Microphone unavailable")
                    if input_open:
                        talk_changed = talking != talk_active
                        if manual and talking and not talk_active:
                            finish_manual_capture()
                        if on_status and (input_changed or mode_changed or talk_changed):
                            if manual == SYSTEM_AUDIO_TALK_MODE and talk_active:
                                on_status("Listening to computer")
                            elif manual and talk_active:
                                on_status("Recording")
                            else:
                                on_status(idle_status())
                        talking = bool(manual and talk_active)
                        if talking and talk_changed and on_meter:
                            on_meter(0.0)
                if not input_open:
                    sleep(0.1)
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
                elif streaming:
                    update_meter(samples)
                    stream.accept_waveform(RATE, samples)
                    while streaming.is_ready(stream):
                        streaming.decode_stream(stream)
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
                        last_partial = text
                else:
                    vad.accept_waveform(samples)
                    if on_meter:
                        update_meter(samples, vad.is_speech_detected())
                    emit_segments()
    except KeyboardInterrupt:
        if on_final is not None:
            return
        if streaming:
            stream.accept_waveform(RATE, np.zeros(RATE // 4, dtype=np.float32))
            stream.input_finished()
            while streaming.is_ready(stream):
                streaming.decode_stream(stream)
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--file", type=Path, help="Audio file for transcription or comparison")
    source.add_argument("--mic", action="store_true", help="Listen on the microphone until Ctrl+C")
    source.add_argument("--system-audio", action="store_true", help="Listen to Windows computer audio until Ctrl+C")
    source.add_argument("--devices", action="store_true", help="List local audio devices")
    parser.add_argument("--engine", choices=(*ENGINES, "all"))
    parser.add_argument("--models", type=Path, default=MODEL_DIR)
    parser.add_argument("--reference", type=Path, help="UTF-8 reference transcript for word error rate")
    parser.add_argument("--threads", type=int, default=min(6, os.cpu_count() or 1))
    parser.add_argument("--language", help="Whisper language code, e.g. en, fr or nl. Default is auto.")
    parser.add_argument("--whisper-device", choices=("cpu", "cuda"), default="cpu")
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
            listen(args)
        else:
            compare_file(args)
    except (ValueError, RuntimeError, OSError) as error:
        parser.exit(1, f"Speech recognition: {error}\n")


if __name__ == "__main__":
    main()
