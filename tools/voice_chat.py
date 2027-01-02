"""Talk to her using local transcription, DeepSeek, and Fish Audio."""

import argparse
import base64
import json
from math import isfinite
import os
from pathlib import Path
from queue import Empty, Queue
import re
import shutil
import signal
import subprocess
import sys
from tempfile import TemporaryDirectory
from time import monotonic_ns, sleep
from typing import NamedTuple

from account import KEYS, own_keys, services
from common import DEFAULT_CHARACTER, character_directory, replace_file
from coding_delegates import AGENTS, command_prefix
from approvals import AppApproval
from desktop_agent import DesktopTools
from dictation import Dictation
import gpu_speech
from live_transcript import LiveTranscript, transcript_file
from model_setup import FLUID_SPEECH_PRO, ensure_speech_models, missing_models
from remote_bridge import RemoteBridge, remote_enabled, remote_token
from scheduled_tasks import describe_schedule
from speech_to_text import (
    CORNER_PEEK_TALK_MODE, ENGINES, MODEL_DIR, RATE, SYSTEM_AUDIO_TALK_MODE, decode_long, listen, load_engine,
    shared_microphone_settings, split_long_audio,
)

PROJECT = Path(__file__).resolve().parents[1]
VOICE_DIR = PROJECT / "build" / "voice-chat"
# A copy built from Git has no prompts of its own, so it starts with the ones in tools.
SYSTEM_PROMPT = next(file for file in (PROJECT / "cissia-system-prompt.txt", PROJECT / "tools/default-personality.txt")
                     if file.is_file() or file.parent != PROJECT)
# How compAInion works (speech rules, tools, settings). Added after her personality on every turn.
OPERATING_PROMPT = next(file for file in (PROJECT / "cissia-operating-prompt.txt", PROJECT / "tools/default-operating-prompt.txt")
                        if file.is_file() or file.parent != PROJECT)
RELEASE = PROJECT / "build" / "Release"
# Extra receivers of every voice status, such as the phone app bridge.
STATUS_LISTENERS = []


class VoiceSettings(NamedTuple):
    device: int = -1
    volume: int = 100
    delay_ms: int = 400
    buffer_reply: int = 1
    mute_mic: int = 0
    mute_voice: int = 0
    talk_mode: int = 0
    talk_key: int = 86
    mute_voice_key: int = -1
    reply_transition_preset: int = 1
    transition_motion: int = 55
    microphone_overlay: int = 1
    fish_model: int = 0
    fish_quality: int = 0
    fish_speed: float = 1.0
    fish_voice_reference: str = DEFAULT_CHARACTER["voice"]
    wait_for_loop_end: int = 1
    emotions: int = 1
    animation_control: int = 0
    screen_access: int = 0
    clipboard_access: int = 0
    talk_modifiers: int = -1
    mute_voice_modifiers: int = -1
    speech_model: int = 0


def read_voice_settings():
    try:
        fields = (VOICE_DIR / "controls.cfg").read_text(encoding="utf-8").split()
        integer_count = VoiceSettings._fields.index("fish_speed")
        settings = VoiceSettings(*map(int, fields[:integer_count]))
        voice_fields = fields[integer_count:]
        # Legacy files put the voice ID directly after the integer settings.
        if len(voice_fields) >= 2:
            speed_field, *voice_fields = voice_fields
            try:
                speed = float(speed_field)
            except ValueError:
                speed = settings.fish_speed
            if isfinite(speed):
                settings = settings._replace(fish_speed=speed)
        if voice_fields and re.fullmatch(r"[a-fA-F0-9]{32}", voice_fields[0]):
            settings = settings._replace(fish_voice_reference=voice_fields[0].lower())
        options = voice_fields[1:]
        # Files from before one of these end there, and the rest keep their defaults.
        for name in ("wait_for_loop_end", "emotions", "animation_control", "screen_access", "clipboard_access"):
            if not options or options[0] not in ("0", "1"):
                return settings
            settings = settings._replace(**{name: int(options.pop(0))})
        if len(options) >= 2:
            try:
                talk_modifiers, mute_modifiers = map(int, options[:2])
            except ValueError:
                pass
            else:
                if -1 <= talk_modifiers <= 7 and -1 <= mute_modifiers <= 7:
                    settings = settings._replace(talk_modifiers=talk_modifiers, mute_voice_modifiers=mute_modifiers)
            if options[2:3] == ["1"]:
                settings = settings._replace(speech_model=1)
        return settings
    except (OSError, ValueError, TypeError):
        return VoiceSettings()

def pop_studio_message(directory):
    """Pop the oldest message typed in Studio's viewport prompt box, if any."""
    inbox = directory / "studio-messages"
    if not inbox.is_dir():
        return None
    for path in sorted(inbox.glob("*.txt")):
        try:
            text = path.read_text(encoding="utf-8").strip()
            path.unlink(missing_ok=True)
        except OSError:
            continue
        if text:
            return text
    return None


def clear_studio_messages(directory):
    inbox = directory / "studio-messages"
    if not inbox.is_dir():
        return
    for path in inbox.glob("*.txt"):
        try:
            path.unlink(missing_ok=True)
        except OSError:
            pass


def read_talk_state(path, mode):
    try:
        fields = path.read_text(encoding="utf-8").split()
    except OSError:
        return mode, False, False
    if fields[2:3] == ["1"]:
        return SYSTEM_AUDIO_TALK_MODE, fields[:1] == ["1"], True
    if mode == 0 and fields[1:2] == ["1"]:
        mode = CORNER_PEEK_TALK_MODE
    return mode, bool(mode and fields[:1] == ["1"]), False


def write_microphone_list():
    import sounddevice as sd

    devices = sd.query_devices()
    apis = sd.query_hostapis()
    compatible = {}
    for index, info in enumerate(devices):
        if not info["max_input_channels"]:
            continue
        try:
            extra_settings = shared_microphone_settings(sd, index)
            sd.check_input_settings(
                device=index, channels=1, dtype="float32", samplerate=RATE, extra_settings=extra_settings)
        except (ValueError, sd.PortAudioError):
            continue
        label = f"{info['name']} ({apis[info['hostapi']]['name']})"
        compatible[index] = " ".join(label.split())
    VOICE_DIR.mkdir(parents=True, exist_ok=True)
    (VOICE_DIR / "microphones.txt").write_text(
        "".join(f"{index}\t{label}\n" for index, label in compatible.items()), encoding="utf-8")
    return compatible


def set_voice_status(state):
    for listener in STATUS_LISTENERS:
        listener(state)
    try:
        # Studio may be reading it.
        replace_file(VOICE_DIR / "status.txt", state + "\n", attempts=3, delay=0.01)
    except OSError as error:
        print(f"Could not publish voice status: {error}", file=sys.stderr)


def conversation_log(path):
    """Shares what is said with Studio's Talk view: one "<kind><tab><text>" line each, for this session only."""
    path.write_text("", encoding="utf-8")

    def add(event):
        kind = "stopped" if event.get("interrupted") else event["type"]
        if kind not in ("user", "reply", "notice", "error", "done", "stopped"):
            return
        text = " ".join(str(event.get("text") or event.get("message") or "").split())
        try:
            with path.open("a", encoding="utf-8", newline="\n") as file:
                file.write(f"{kind}\t{text}\n")
        except OSError as error:
            print(f"Could not share the conversation with Studio: {error}", file=sys.stderr)

    return add


def microphone_meter(directory):
    path = directory / "mic-level.txt"
    active = True

    def publish(level):
        nonlocal active
        if level is None and not active:
            return
        try:
            replace_file(path, f"{monotonic_ns()} {level if level is not None else -1.0:.5f}\n")
            active = level is not None
        except OSError:
            # The next block retries. Meter updates must not interrupt speech capture.
            pass

    publish(None)
    return publish


def first_file(*candidates):
    """The first file that exists. An installer without the character models falls back to the bundled sample."""
    return next((path for path in candidates if path.is_file()), candidates[0])


def starting_look():
    """Studio's arguments for the look a session starts with. Without its file she starts with the normal one."""
    look = DEFAULT_CHARACTER["startingLook"]
    file = first_file(PROJECT / "models" / look, RELEASE / "presets" / look)
    return ["--settings", str(file)] if file.is_file() else []


def bundled_runtime(name):
    """A program shipped in the installer's runtime folder, or the bare name to find on PATH in a dev checkout."""
    path = PROJECT / "runtime" / name
    if path.is_file():
        return str(path)
    program = Path(name).stem
    return program if sys.platform == "win32" else shutil.which(program) or program


def find_mac_programs():
    """An app opened from Finder only knows macOS' own folders, not where Homebrew and others put Node.js, FFmpeg and the
    coding agents. What the user's own PATH has goes first."""
    home = Path.home()

    def number(folder):  # v9 is older than v22.
        return [int(part) for part in re.findall(r"\d+", folder.parent.name)]

    folders = [Path("/opt/homebrew/bin"), Path("/usr/local/bin"), home / ".local/bin", home / ".volta/bin",
               *sorted(home.glob(".nvm/versions/node/*/bin"), key=number, reverse=True)]
    known = os.environ.get("PATH", os.defpath).split(os.pathsep)
    os.environ["PATH"] = os.pathsep.join([*known, *(str(folder) for folder in folders
                                                    if folder.is_dir() and str(folder) not in known)])


def run(args):
    with TemporaryDirectory(prefix="waifu-session-") as directory:
        return run_session(args, Path(directory))


def automatic_approval(path):
    try:
        return path.read_bytes() in (b"automatic\n", b"automatic\r\n")
    except OSError:
        return False


def full_disk_access(path):
    """The Studio panel's "Let her use my whole computer" toggle. Off when missing or unreadable."""
    try:
        return path.read_bytes() in (b"on\n", b"on\r\n")
    except OSError:
        return False


GPU_FAILED = "Graphics card unavailable for speech. Using the processor."


def live_transcript(args, cancelled):
    """The preview of what the user is saying, switched by "Show what I'm saying" in the settings."""
    def load():
        if args.gpu:
            try:
                return gpu_speech.load(args.models)  # The same one that writes the final text, and fast enough.
            except Exception:  # Already reported by the main recognizer.
                pass
        # The other recognizers are too slow to repeat while the user talks, so Parakeet makes their preview.
        ensure_speech_models(args.models, lambda state: print(f"Live transcript: {state}", file=sys.stderr, flush=True),
                             cancelled, engine="parakeet")
        return load_engine("parakeet", args)[0]

    return LiveTranscript(transcript_file(VOICE_DIR / "live-transcript.txt"),
                          lambda: full_disk_access(VOICE_DIR / "show-transcript.txt"), split_long_audio,
                          None if args.engine in ("parakeet", "zipformer") else load)


def run_session(args, session_directory):
    prompt_file = args.system_prompt.resolve(strict=True)
    if not prompt_file.is_file():
        raise ValueError("Choose a text file for her system prompt")
    launcher = PROJECT / "build" / "Release" / "play_lipsync.mjs"
    if not launcher.is_file():
        raise RuntimeError("Build compAInion in Release before starting voice chat.")
    viewer = args.viewer_exe.resolve(strict=True) if args.viewer_exe is not None else None
    microphones = write_microphone_list()
    publish_meter = microphone_meter(VOICE_DIR)
    talk_state = VOICE_DIR / "talk.txt"
    replace_file(talk_state, "0\n", attempts=10)
    clear_studio_messages(VOICE_DIR)
    conversation = VOICE_DIR / "conversation.txt"
    share = conversation_log(conversation)
    set_voice_status("Starting")
    settings = read_voice_settings()
    if args.engine is None:
        args.engine = FLUID_SPEECH_PRO if settings.speech_model == 1 else "parakeet"
    args.gpu = args.engine == FLUID_SPEECH_PRO and full_disk_access(VOICE_DIR / "speech-gpu.txt")
    if args.device is not None:
        if args.device not in microphones:
            raise RuntimeError("The requested microphone is unavailable for shared 16 kHz mono capture.")
        settings = settings._replace(device=args.device)
        replace_file(VOICE_DIR / "controls.cfg", " ".join(map(str, settings)) + "\n", attempts=10)
    command = [bundled_runtime("node/node.exe"), str(launcher), "--deepseek-chat", *starting_look(),
               "--voice-controls", str(VOICE_DIR),
               str(first_file(PROJECT / "models" / DEFAULT_CHARACTER["model"], RELEASE / "assets" / "CesiumMan.glb"))]
    if args.live:
        command.append("--live")
    service = services(VOICE_DIR)
    # Studio never gets these keys. It only needs to know which ones its own settings can't change.
    from_environment = ",".join(name for name in KEYS if os.environ.get(name, "").strip())
    environment = {**{name: value for name, value in os.environ.items() if name not in KEYS and name != "WAIFU_ACCOUNT_TOKEN"},
                   **service, "WAIFU_ENVIRONMENT_KEYS": from_environment,
                   "WAIFU_SYSTEM_PROMPT_FILE": str(prompt_file),
                   "WAIFU_OPERATING_PROMPT_FILE": str(OPERATING_PROMPT),
                   "WAIFU_RESTORE_CHARACTER": "1" if prompt_file == SYSTEM_PROMPT else "0"}
    environment.pop("WAIFU_VIEWER_EXECUTABLE", None)
    environment["WAIFU_FFMPEG"] = bundled_runtime("ffmpeg.exe")
    environment.pop("WAIFU_REMOTE_AUDIO", None)
    environment.pop("WAIFU_REMOTE_VIEW", None)
    bridge = None
    if not args.text and (args.remote or remote_enabled(VOICE_DIR)):
        recognizer = {}

        def transcribe(samples):
            # Loaded on the first voice note only: a second recognizer costs as much memory as the main one.
            if "decode" not in recognizer:
                if args.engine in ("parakeet", FLUID_SPEECH_PRO) and missing_models(
                    args.models, args.engine, include_vad=False
                ):
                    raise RuntimeError("The speech model is still downloading. Try the voice note again when it is ready.")
                recognizer["decode"] = load_engine(args.engine, args)[0]
            return decode_long(recognizer["decode"], samples)

        try:
            bridge = RemoteBridge(remote_token(VOICE_DIR), port=args.remote_port, transcribe=transcribe,
                                  ffmpeg=environment["WAIFU_FFMPEG"]).start()
        except OSError as error:
            print(f"The phone app bridge could not start: {error}", file=sys.stderr)
        else:
            STATUS_LISTENERS.append(bridge.status)
            # play_lipsync.mjs copies each spoken block to stdout so the phone hears her and moves her mouth.
            environment["WAIFU_REMOTE_AUDIO"] = "1"
            # The viewer draws her for the phone with the desktop renderer and sends the pictures here.
            environment["WAIFU_REMOTE_VIEW"] = bridge.view_environment()
    if viewer is not None:
        environment["WAIFU_VIEWER_EXECUTABLE"] = str(viewer)
    environment.pop("WAIFU_DESKTOP_PERMISSION_FILE", None)
    desktop = None
    finished_agents = Queue()
    if not args.chat_only:
        # Kept between sessions: the Studio panel and --permission-mode both update this file.
        permissions = VOICE_DIR / "desktop-permissions.txt"
        mode = args.permission_mode or ("automatic" if automatic_approval(permissions) else "ask")
        permissions.write_text(mode + "\n", encoding="ascii")
        environment["WAIFU_DESKTOP_PERMISSION_FILE"] = str(permissions)
        ask = AppApproval(VOICE_DIR)
        desktop = DesktopTools(args.workspace, VOICE_DIR / "desktop-actions.jsonl",
                               filter(None, [*service.values(), *own_keys(VOICE_DIR).values()]),
                               approval=(lambda summary, cancelled: bridge.approval(summary, cancelled, ask))
                               if bridge else ask,
                               auto_approve=lambda: automatic_approval(permissions),
                               on_agent_finished=finished_agents.put,
                               screen_allowed=lambda: bool(read_voice_settings().screen_access),
                               clipboard_allowed=lambda: bool(read_voice_settings().clipboard_access),
                               full_access=lambda: full_disk_access(VOICE_DIR / "full-disk-access.txt"),
                               background_allowed=lambda: full_disk_access(VOICE_DIR / "background-control.txt"))
    try:
        return converse(args, command, environment, desktop, finished_agents, microphones, publish_meter,
                        talk_state, bridge, share)
    finally:
        conversation.unlink(missing_ok=True)
        if bridge:
            STATUS_LISTENERS.remove(bridge.status)
            bridge.stop()


def converse(args, command, environment, desktop, finished_agents, microphones, publish_meter, talk_state, bridge, share):
    live = None
    told = set()

    def on_screen(text):
        """While she's on the desktop there is no conversation to read, so what she can't say appears next to her."""
        if live:
            live.reply(text)

    def publish(event):
        share(event)
        if bridge:
            bridge.publish(event)

    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          encoding="utf-8", text=True, env=environment) as chat:
        def send(event):
            try:
                chat.stdin.write(json.dumps(event) + "\n")
                chat.stdin.flush()
            except BrokenPipeError as error:
                raise RuntimeError("compAInion closed.") from error

        def turn(text, agent_report=None, scheduled=None, source="pc"):
            try:
                return run_turn(text, agent_report, scheduled, source)
            finally:
                if desktop:
                    desktop.clear_pointing_capture()

        def run_turn(text, agent_report, scheduled, source):
            if scheduled:
                print(f"[Scheduled task: {scheduled['name']}]", flush=True)
                publish({"type": "notice", "text": f"Scheduled task: {scheduled['name']}"})
            elif agent_report:
                outcome = "finished" if agent_report.get("ok") else "failed"
                notice = f"{AGENTS.get(agent_report.get('agent'), 'Agent')} {outcome}: run {agent_report.get('run_id')}"
                print(f"[{notice}]", flush=True)
                publish({"type": "notice", "text": notice})
            else:
                print(f"You: {text}", flush=True)
                publish({"type": "user", "text": text, "source": source})
            set_voice_status("Running scheduled task" if scheduled
                             else "Reading agent report" if agent_report else "Waiting for DeepSeek")
            settings = read_voice_settings()
            started_while_talking = read_talk_state(talk_state, settings.talk_mode)[1]
            send({
                "text": text, "agentReport": agent_report,
                "scheduledTask": {"name": scheduled["name"], "prompt": scheduled["prompt"],
                                  "when": describe_schedule(scheduled["schedule"]),
                                  "actions": scheduled.get("actions", False)} if scheduled else None,
                "replyDelayMs": max(0, min(3000, settings.delay_ms)),
                "bufferReply": bool(settings.buffer_reply),
                "fishModel": settings.fish_model,
                "fishQuality": settings.fish_quality,
                "fishSpeed": settings.fish_speed,
                "fishVoiceReference": settings.fish_voice_reference,
                "emotions": bool(settings.emotions),
                "animationControl": bool(settings.animation_control),
                "screenAccess": bool(settings.screen_access),
                "clipboardAccess": bool(settings.clipboard_access),
                "workspace": str(desktop.workspace) if desktop else None,
                # Asked from the phone: answer there only, without sound at the PC.
                "phoneOnly": source == "phone",
            })
            for line in chat.stdout:
                event = json.loads(line)
                if event.get("status"):
                    set_voice_status(event["status"])
                if "remoteAudio" in event:
                    if bridge:
                        bridge.audio(base64.b64decode(event["remoteAudio"]))
                        if event.get("end"):
                            bridge.audio_end()
                    continue
                if event.get("reply"):
                    print(f"{DEFAULT_CHARACTER['name']}: {event['reply']}", flush=True)
                    publish({"type": "reply", "text": event["reply"]})
                if request := event.get("toolRequest"):
                    publish({"type": "tool", "name": request.get("name")})

                    def tool_cancelled():
                        return chat.poll() is not None or (
                            request.get("name") == "show_screen_highlight" and not started_while_talking
                            and read_talk_state(talk_state, settings.talk_mode)[1]
                        )

                    result = (desktop.execute(request["name"], request["args"], set_voice_status,
                                              tool_cancelled,
                                              allow_pointing=not agent_report and not scheduled and source == "pc")
                              if desktop else {"error": "Desktop tools are disabled"})
                    send({"toolResult": {"id": request["id"], "result": result}})
                if event.get("error"):
                    print(event["error"], file=sys.stderr, flush=True)
                    publish({"type": "error", "message": event["error"]})
                    # A schedule would repeat the same problem all day.
                    if event.get("problem") and source == "pc" and not (scheduled and event["error"] in told):
                        on_screen(event["error"])
                        told.add(event["error"])
                    return False
                if event.get("unspoken"):
                    why = event["speechError"]
                    if source == "pc":
                        on_screen(event["unspoken"] if why in told else f"{event['unspoken']} ({why})")
                    if why not in told:
                        told.add(why)
                        print(why, file=sys.stderr, flush=True)
                        publish({"type": "notice", "text": why})
                if event.get("done"):
                    publish({"type": "done", "interrupted": bool(event.get("interrupted"))})
                    if event.get("interrupted"):
                        print("[Interrupted by you]", flush=True)
                        return True
                    if event.get("unspoken"):
                        return True
                    if event.get("speechError"):
                        print(event["speechError"], file=sys.stderr, flush=True)
                        return False
                    return True
            raise RuntimeError("compAInion closed.")

        def microphone():
            settings = read_voice_settings()
            return settings.device if settings.device in microphones else None

        # A typed session has no microphone to share with dictation.
        dictation = None if args.text else Dictation(VOICE_DIR, microphone, publish_meter)

        def claim(report):
            # Each run's notification enters the conversation once, keyed by its run ID.
            return bool(desktop and isinstance(report, dict)
                        and desktop.delegates.claim_delivery(report.get("run_id")))

        def next_report():
            if dictation and dictation.active:
                return None  # Nothing starts while the user is mid-sentence.
            while True:
                try:
                    report = finished_agents.get_nowait()
                except Empty:
                    break
                if claim(report):
                    return lambda: turn(None, report)
            # Then anything typed in Studio's prompt box, in the order it was sent.
            if text := pop_studio_message(VOICE_DIR):
                return lambda: turn(text, source="pc")
            # Then anything typed or recorded on the phone, in the order it arrived.
            if bridge and (text := bridge.next_message()):
                return lambda: turn(text, source="phone")
            # Agent reports go first. A due scheduled task runs when she is idle, never over the user speaking.
            # due() saves the next run before returning, so a failed turn is not retried on every idle tick.
            task = desktop.scheduler.due() if desktop else None
            return (lambda: turn(None, scheduled=task)) if task else None

        def listen_status(state):
            if state in ("Listening", "Waiting for talk key", "Waiting for Corner Peek") and desktop and desktop.delegates.active():
                state = "Waiting for coding agent"
            if state == "Microphone muted" and dictation and dictation.active:
                state = "Dictating"
            set_voice_status(state)

        if desktop and not args.text:
            # Runs that came due while compAInion was closed: recent ones still happen, old ones wait for the next slot.
            desktop.scheduler.skip_missed()
        try:
            if args.text:
                try:
                    ok = turn(args.text)
                    # Stay open until delegated agents report back, then summarize each one.
                    while desktop and (desktop.delegates.active() or not finished_agents.empty()):
                        try:
                            report = finished_agents.get(timeout=0.5)
                        except Empty:
                            if chat.poll() is not None:
                                break
                            set_voice_status("Waiting for coding agent")
                            continue
                        if claim(report):
                            ok = turn(None, report) and ok
                    return 0 if ok else 1
                finally:
                    set_voice_status("Ready")
            if args.engine in ("parakeet", FLUID_SPEECH_PRO):
                # First run: fetch the speech model now that Studio is open to show the progress.
                ensure_speech_models(args.models, set_voice_status, lambda: chat.poll() is not None, engine=args.engine)
                if args.engine != "parakeet" and not args.gpu and full_disk_access(VOICE_DIR / "show-transcript.txt"):
                    try:
                        ensure_speech_models(args.models, set_voice_status, lambda: chat.poll() is not None,
                                             engine="parakeet")
                    except RuntimeError as error:  # Only the preview needs it.
                        print(f"Live transcript: {error}", file=sys.stderr, flush=True)
                set_voice_status("Ready")

            def input_controls():
                settings = read_voice_settings()
                device = microphone()
                mode = settings.talk_mode if settings.talk_mode in (1, 2) else 0
                mode, active, system_audio = read_talk_state(talk_state, mode)
                if system_audio:
                    return device, False, mode, active, True
                return device, bool(settings.mute_mic), mode, active and not settings.mute_mic, False

            live = live_transcript(args, lambda: chat.poll() is not None)
            args.on_gpu_failed = lambda: live.notice(GPU_FAILED)
            listen(args, on_final=turn, should_stop=lambda: chat.poll() is not None,
                   input_controls=input_controls, on_status=listen_status, on_meter=publish_meter,
                   on_idle=next_report, live=live,
                   dictation=dictation)
            return chat.poll() or 0
        finally:
            try:
                chat.stdin.close()
            except BrokenPipeError:
                pass
            try:
                chat.wait(timeout=5)
            except subprocess.TimeoutExpired:
                chat.terminate()  # On a Mac, play_lipsync.mjs then closes Studio too.


def choose_character():
    library = character_directory()
    entries = []
    for folder in library.iterdir() if library.is_dir() else ():
        if not folder.is_dir() or not re.fullmatch(r"[a-f0-9-]{1,64}", folder.name):
            continue
        try:
            with (folder / "profile.cfg").open(encoding="utf-8") as profile:
                if profile.readline().strip() not in ("waifu-character-1", "waifu-character-2"):
                    continue
                name = json.loads(profile.readline())
            if isinstance(name, str) and name:
                entries.append((name, folder.name))
        except (OSError, ValueError):
            continue

    entries.sort(key=lambda entry: (entry[0].casefold(), entry[1]))
    active = library / "active.txt"
    previous = active.read_text(encoding="utf-8").strip() if active.is_file() else ""
    if not entries:
        print("No saved characters yet. Opening Studio with the default character.")
        return True

    print("Choose a compAInion character")
    for number, (name, folder) in enumerate(entries, 1):
        print(f"  {number}. {name}" + (" (last used)" if folder == previous else ""))
    default = next((i for i, (_, folder) in enumerate(entries, 1) if folder == previous), 1)
    while True:
        try:
            choice = input(f"Enter a number [{default}], or Q to quit: ").strip().lower()
        except EOFError:
            return False
        if choice == "q":
            return False
        if not choice:
            choice = str(default)
        if choice in {str(i) for i in range(1, len(entries) + 1)}:
            with TemporaryDirectory(prefix="selection-", dir=library) as staging:
                marker = Path(staging) / "active.txt"
                marker.write_text(entries[int(choice) - 1][1] + "\n", encoding="utf-8")
                marker.replace(active)
            return True
        print("Choose one of the listed numbers.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--text", help="Send a single typed message instead of opening the microphone")
    parser.add_argument("--choose-character", action="store_true", help="Pick a saved character before opening compAInion")
    parser.add_argument("--viewer-exe", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--live", action="store_true", help="Start as a desktop overlay instead of opening Studio")
    parser.add_argument("--workspace", type=Path, default=PROJECT, help="Folder she can work in (default: this project)")
    parser.add_argument("--chat-only", action="store_true", help="Disable desktop tools for this session")
    parser.add_argument("--permission-mode", choices=("ask", "automatic"), default=None,
                        help="Ask before desktop actions or approve them automatically. "
                             "Remembered for later sessions; omit it to keep the last choice")
    parser.add_argument("--system-prompt", type=Path, default=SYSTEM_PROMPT,
                        help="UTF-8 prompt file (default: cissia-system-prompt.txt in the project, else tools/default-personality.txt)")
    parser.add_argument("--agents-status", action="store_true", help="List detected coding CLIs and exit")
    parser.add_argument("--engine", choices=ENGINES, help="Override the speech model selected in Studio")
    parser.add_argument("--device", type=int, help="Microphone index from speech_to_text.py --devices")
    parser.add_argument("--language", help="Whisper language code. Default is auto.")
    parser.add_argument("--remote", action="store_true",
                        help="Let the compAInion phone app connect (also on when remote_bridge.py --enable was run)")
    parser.add_argument("--remote-port", type=int, default=8765, help=argparse.SUPPRESS)
    parser.set_defaults(models=MODEL_DIR, threads=min(6, os.cpu_count() or 1),
                        whisper_device="cpu", json=False)
    args = parser.parse_args()
    if sys.platform == "darwin":
        find_mac_programs()
        # Being told to stop ends the session like Ctrl+C does, so Studio and Node.js aren't left behind.
        signal.signal(signal.SIGTERM, signal.default_int_handler)
    if args.agents_status:
        for key, name in AGENTS.items():
            print(f"{name}: {'available' if command_prefix(key) else 'missing from PATH'}")
        return 0
    try:
        if args.choose_character and not choose_character():
            return 0
        return run(args)
    except (OSError, RuntimeError, ValueError) as error:
        print(str(error), file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
