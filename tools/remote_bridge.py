"""Let the compAInion phone app connect to the running voice session.

The bridge is off unless build/voice-chat/remote-access.txt says "on" (or voice_chat.py gets --remote).
It listens on the local network on one port:

  GET  /health   no token; says this is compAInion and which protocol it speaks
  GET  /ws       WebSocket. The first message must be {"type": "hello", "token": ..., "audio": bool, "view": bool}.
                 Binary frames start with one byte: 1 = speech blocks, 3 = her pose, 4 = a snapshot PNG
  GET  /model    the active character's GLB (Authorization: Bearer <token>)
  GET  /shaders  the viewer's GLSL sources as JSON (token required)
  GET  /stage    the phone's full-screen stage page, which draws her with WebGL ports of the PC renderer
  POST /voice    a recorded voice note; it is transcribed here and sent as her next turn

Every phone message waits for her to be idle, exactly like a scheduled task, so it never talks over the user
at the PC. Desktop approvals go to the phone and the PC dialog at the same time and the first answer wins.

Run `python tools/remote_bridge.py --enable` once to turn it on, create the pairing token and print the
addresses to type into the app. Use Tailscale (or another VPN) to reach the PC away from home; never forward
this port to the internet, because an approved request can run commands on this computer.
"""

import argparse
import base64
from collections import deque
import ctypes
import hashlib
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from itertools import count
import json
import os
from pathlib import Path
from queue import Empty, Full, Queue
import secrets
import socket
import struct
import subprocess
import sys
from threading import Event, Lock, Thread
from time import time

PROTOCOL = 1
DEFAULT_PORT = 8765
WEBSOCKET_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
MAX_FRAME = 1 << 20
MAX_VOICE_BYTES = 20 << 20
MAX_VIEW_FRAME = 8 << 20
AUDIO_FRAME = b"\x01"
POSE_FRAME = b"\x03"
SNAPSHOT_FRAME = b"\x04"
# A phone further behind than this many queued messages skips poses until it catches up.
POSE_BACKLOG = 2
SHADER_FILES = ("avatar.vert", "mesh_inputs.glsl", "lighting.frag", "normals.frag", "shadow.frag", "outline.frag",
                "fullscreen.vert", "screen_inputs.glsl", "ao.frag", "ao_blur.frag", "composite.frag")
STAGE_DIR = Path(__file__).resolve().parent / "remote_stage"
APPROVAL_TITLE = "compAInion — Approve desktop action"

PROJECT = Path(__file__).resolve().parents[1]
VOICE_DIR = PROJECT / "build" / "voice-chat"


def remote_enabled(directory=VOICE_DIR):
    try:
        return (directory / "remote-access.txt").read_bytes().strip() == b"on"
    except OSError:
        return False


def remote_token(directory=VOICE_DIR, renew=False):
    """The pairing token, created on first use. build/ and *.key are git-ignored."""
    path = directory / "remote.key"
    if not renew:
        try:
            token = path.read_text(encoding="utf-8-sig").strip()
            if len(token) >= 16:
                return token
        except OSError:
            pass
    directory.mkdir(parents=True, exist_ok=True)
    token = secrets.token_urlsafe(18)
    path.write_text(token + "\n", encoding="utf-8")
    return token


def character_directory():
    custom = os.environ.get("WAIFU_CHARACTER_DIRECTORY")
    local = os.environ.get("LOCALAPPDATA")
    return (Path(custom).resolve() if custom else Path(local) / "WaifuAI" / "characters"
            if local else PROJECT / "build" / "Release" / "characters")


def active_character(library=None):
    """Name, model file and idle clip of the character Studio last used, or None."""
    library = library or character_directory()
    try:
        folder = library / (library / "active.txt").read_text(encoding="utf-8-sig").strip()
        lines = (folder / "profile.cfg").read_text(encoding="utf-8-sig").splitlines()
    except (OSError, ValueError):
        return None
    if len(lines) < 6 or not lines[0].startswith("waifu-character"):
        return None

    def quoted(line):
        try:
            return json.loads(line)
        except ValueError:
            return line.strip().strip('"')

    model = Path(quoted(lines[2]))
    try:
        stat = model.stat()
    except OSError:
        return None
    return {"id": folder.name, "name": quoted(lines[1]), "model": model, "idleClip": quoted(lines[3]),
            "thinkingClip": quoted(lines[5]), "modelBytes": stat.st_size,
            "modelVersion": f"{stat.st_size:x}-{stat.st_mtime_ns:x}"}


def public_character(character):
    return None if character is None else {key: value for key, value in character.items() if key != "model"}


def close_approval_dialog():
    """Close the PC's approval MessageBox once the phone has answered."""
    if sys.platform != "win32":
        return
    user32 = ctypes.windll.user32
    window = user32.FindWindowW(None, APPROVAL_TITLE)
    if window:
        # A Yes/No box has no Cancel, so it ignores WM_CLOSE. Press No; the phone's answer is already final.
        user32.PostMessageW(window, 0x0111, 7, 0)  # WM_COMMAND, IDNO


def local_addresses():
    """IPv4 addresses the phone can try: the one with the default route first, other LAN ones, then Tailscale."""
    found = set()
    primary = None
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            found.add(info[4][0])
    except OSError:
        pass
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.connect(("192.0.2.1", 9))  # No packet is sent; this only picks the outgoing interface.
            primary = probe.getsockname()[0]
            found.add(primary)
    except OSError:
        pass
    found = {address for address in found if not address.startswith(("127.", "169.254."))}

    def tailscale(address):
        first, second = (int(part) for part in address.split(".")[:2])
        return first == 100 and 64 <= second < 128

    return sorted(found, key=lambda address: (address != primary, tailscale(address), address))


# --- WebSocket (RFC 6455), server side only -------------------------------------------------------------

def read_exact(stream, size):
    data = stream.read(size)
    if data is None or len(data) != size:
        raise ConnectionError("WebSocket closed")
    return data


def read_frame(stream):
    """One complete message as (opcode, payload). Clients must mask their frames."""
    message, message_opcode = bytearray(), None
    while True:
        first, second = read_exact(stream, 2)
        opcode, final = first & 0x0F, bool(first & 0x80)
        length = second & 0x7F
        if not second & 0x80:
            raise ConnectionError("Unmasked client frame")
        if length == 126:
            length = struct.unpack("!H", read_exact(stream, 2))[0]
        elif length == 127:
            length = struct.unpack("!Q", read_exact(stream, 8))[0]
        if length > MAX_FRAME or len(message) + length > MAX_FRAME:
            raise ConnectionError("WebSocket message too large")
        mask = read_exact(stream, 4)
        payload = bytearray(read_exact(stream, length))
        for i in range(length):
            payload[i] ^= mask[i & 3]
        if opcode >= 0x8:  # Control frames may arrive between fragments.
            return opcode, bytes(payload)
        if opcode:
            message_opcode = opcode
        message += payload
        if final:
            return message_opcode or 0x1, bytes(message)


def frame(opcode, payload):
    length = len(payload)
    if length < 126:
        header = struct.pack("!BB", 0x80 | opcode, length)
    elif length < 1 << 16:
        header = struct.pack("!BBH", 0x80 | opcode, 126, length)
    else:
        header = struct.pack("!BBQ", 0x80 | opcode, 127, length)
    return header + payload


class Client:
    """One phone connection. Frames go through a bounded queue and a writer thread of their own, so a phone that
    stops reading (locked screen, bad Wi-Fi) can never block the voice session that publishes to it."""

    QUEUE_FRAMES = 128  # About 12 s of speech.

    def __init__(self, connection, stream, audio, view=False):
        self.connection = connection
        self.stream = stream
        self.audio = audio
        self.view = view
        self.open = True
        self.outbox = Queue(maxsize=self.QUEUE_FRAMES)

    def start(self):
        Thread(target=self.pump, daemon=True).start()

    def pump(self):
        while (data := self.outbox.get()) is not None:
            try:
                self.stream.write(data)
                self.stream.flush()
            except OSError:
                self.close()
                return

    def write_now(self, opcode, payload):
        """Before start(): write directly, for the pairing reply."""
        try:
            self.stream.write(frame(opcode, payload))
            self.stream.flush()
        except OSError:
            pass

    def send(self, opcode, payload):
        if not self.open:
            return False
        try:
            self.outbox.put_nowait(frame(opcode, payload))
            return True
        except Full:
            if opcode != 0x2:
                # Too far behind even for events: drop it and let the app reconnect for a fresh welcome.
                self.close()
            return False  # Speech that cannot keep up is skipped.

    def send_json(self, event):
        return self.send(0x1, json.dumps(event, ensure_ascii=False).encode("utf-8"))

    def send_pose(self, pose):
        """Poses are only worth sending fresh: skip one rather than queue it behind a slow network."""
        if self.outbox.qsize() > POSE_BACKLOG:
            return False
        return self.send(0x2, POSE_FRAME + pose)

    def close(self):
        if not self.open:
            return
        self.open = False
        try:
            self.outbox.put_nowait(None)
        except Full:
            pass
        try:
            self.connection.shutdown(socket.SHUT_RDWR)  # Also unblocks a write stuck on a full TCP window.
        except OSError:
            pass


# --- Bridge ----------------------------------------------------------------------------------------------

class RemoteBridge:
    def __init__(self, token, port=DEFAULT_PORT, host="0.0.0.0", transcribe=None, ffmpeg="ffmpeg",
                 library=None, log=None):
        self.token = token
        self.port = port
        self.host = host
        self.transcribe = transcribe  # float32 16 kHz mono samples -> text, or None to refuse voice notes
        self.ffmpeg = ffmpeg
        self.library = library
        self.log = log or (lambda message: print(message, file=sys.stderr, flush=True))
        self.clients = []
        self.clients_lock = Lock()
        self.messages = Queue()
        self.history = deque(maxlen=60)
        self.state = "Starting"
        self.character = active_character(library)
        self.approvals = {}
        self.approval_ids = count(1)
        self.approvals_lock = Lock()
        self.transcribe_lock = Lock()
        self.stopping = Event()
        self.server = None
        # The viewer's scene and pose stream (src/remote_view.cpp) connects here, on this PC only.
        self.view_key = secrets.token_hex(16)
        self.view_listener = None
        self.viewer = None
        self.viewer_lock = Lock()
        self.view_lines = {"watch": "watch 0", "fps": "fps 20"}
        self.scene = None          # The viewer's scene manifest (JSON), for phones that draw her.
        self.render_settings = None  # Its render.cfg text.
        self.shader_dir = PROJECT / "shaders"

    # Lifecycle

    def start(self):
        bridge = self

        class Handler(RemoteHandler):
            pass

        Handler.bridge = bridge
        self.server = ThreadingHTTPServer((self.host, self.port), Handler)
        self.server.daemon_threads = True
        self.port = self.server.server_address[1]
        Thread(target=self.server.serve_forever, kwargs={"poll_interval": 0.25}, daemon=True).start()
        Thread(target=self.watch_character, daemon=True).start()
        self.view_listener = socket.create_server(("127.0.0.1", 0))
        Thread(target=self.accept_viewers, daemon=True).start()
        self.log(f"Phone app bridge listening on port {self.port}")
        return self

    def view_environment(self):
        """WAIFU_REMOTE_VIEW for the viewer process: where to send its scene and poses, and the key to send first."""
        return f"{self.view_listener.getsockname()[1]}:{self.view_key}"

    def stop(self):
        self.stopping.set()
        with self.clients_lock:
            clients, self.clients = self.clients, []
        for client in clients:
            client.close()
        if self.view_listener:
            self.view_listener.close()
        with self.viewer_lock:
            if self.viewer:
                self.viewer.close()
        if self.server:
            self.server.shutdown()
            self.server.server_close()

    def connected(self):
        with self.clients_lock:
            return any(client.open for client in self.clients)

    # Events from the voice session

    def broadcast(self, event, audio_only=False):
        with self.clients_lock:
            clients = [client for client in self.clients if client.open and (client.audio or not audio_only)]
        for client in clients:
            client.send_json(event)
        self.prune()

    def prune(self):
        with self.clients_lock:
            self.clients = [client for client in self.clients if client.open]
        self.update_watching()

    def publish(self, event):
        event = {**event, "at": time()}
        if event.get("type") in ("user", "reply", "notice"):
            self.history.append(event)
        self.broadcast(event)

    def status(self, state):
        if state != self.state:
            self.state = state
            self.broadcast({"type": "status", "status": state})

    def audio(self, packets):
        """Raw speech blocks from play_lipsync.mjs: int16 viseme, then 256 int16 samples at 44.1 kHz."""
        if not packets:
            return
        with self.clients_lock:
            clients = [client for client in self.clients if client.open and client.audio]
        for client in clients:
            client.send(0x2, AUDIO_FRAME + packets)

    def viewers(self):
        with self.clients_lock:
            return [client for client in self.clients if client.open and client.view]

    def scene_events(self):
        events = []
        if self.scene is not None:
            events.append({"type": "scene", "scene": self.scene,
                           "modelVersion": (self.character or {}).get("modelVersion")})
        if self.render_settings is not None:
            events.append({"type": "render", "settings": self.render_settings})
        return events

    def view_message(self, kind, payload):
        """One message from the viewer: D shader folder, M scene, S settings, P pose, J snapshot picture."""
        if kind == b"P":
            for client in self.viewers():
                if payload[1:2] == b"\x01":
                    client.send(0x2, POSE_FRAME + payload)  # A snapshot's pose must not be skipped.
                else:
                    client.send_pose(payload)
        elif kind == b"J":
            for client in self.viewers():
                client.send(0x2, SNAPSHOT_FRAME + payload)
        elif kind == b"D":
            folder = Path(payload.decode("utf-8", "replace"))
            if all((folder / name).is_file() for name in SHADER_FILES):
                self.shader_dir = folder
        elif kind in (b"M", b"S"):
            text = payload.decode("utf-8", "replace")
            if kind == b"M":
                self.scene = json.loads(text)
            else:
                self.render_settings = text
            for client in self.viewers():
                for event in self.scene_events():
                    if event["type"] == ("scene" if kind == b"M" else "render"):
                        client.send_json(event)

    def shaders(self):
        return {name: (self.shader_dir / name).read_text(encoding="utf-8-sig") for name in SHADER_FILES}

    # The viewer's scene and pose stream

    def accept_viewers(self):
        while not self.stopping.is_set():
            try:
                connection, _ = self.view_listener.accept()
            except OSError:
                return
            Thread(target=self.read_viewer, args=(connection,), daemon=True).start()

    def read_viewer(self, connection):
        try:
            connection.settimeout(5)
            stream = connection.makefile("rb")
            hello = stream.readline(200).decode("ascii", "replace").split()
            if len(hello) != 2 or hello[0] != "compAInion-view" or not hmac.compare_digest(
                    hello[1].encode("ascii"), self.view_key.encode("ascii")):
                connection.close()
                return
            connection.settimeout(None)
            with self.viewer_lock:
                if self.viewer:
                    self.viewer.close()
                self.viewer = connection
                lines = list(self.view_lines.values())
            self.send_view_lines(lines)
            while True:
                length = struct.unpack("!I", read_exact(stream, 4))[0]
                if not 0 < length <= MAX_VIEW_FRAME:
                    break
                body = read_exact(stream, length)
                self.view_message(body[:1], body[1:])
        except (ConnectionError, OSError, ValueError, struct.error):
            pass
        finally:
            with self.viewer_lock:
                if self.viewer is connection:
                    self.viewer = None
            connection.close()

    def send_view_lines(self, lines):
        with self.viewer_lock:
            viewer = self.viewer
            if viewer is None:
                return
            try:
                viewer.sendall("".join(line + "\n" for line in lines).encode("ascii"))
            except OSError:
                pass

    def set_view(self, key, line):
        with self.viewer_lock:
            changed = self.view_lines.get(key) != line
            self.view_lines[key] = line
        if changed:
            self.send_view_lines([line])

    def update_watching(self):
        with self.clients_lock:
            watching = any(client.open and client.view for client in self.clients)
        self.set_view("watch", f"watch {int(watching)}")

    def audio_end(self):
        self.broadcast({"type": "speechEnd"}, audio_only=True)

    def next_message(self):
        try:
            return self.messages.get_nowait()
        except Empty:
            return None

    def watch_character(self):
        while not self.stopping.wait(2.0):
            current = active_character(self.library)
            if (current or {}).get("modelVersion") != (self.character or {}).get("modelVersion") or \
                    (current or {}).get("id") != (self.character or {}).get("id"):
                self.character = current
                self.broadcast({"type": "character", "character": public_character(current)})

    # Approvals

    def approval(self, summary, cancelled, fallback):
        """Ask the phone and the PC together. Without a phone connected this is just the PC dialog."""
        if not self.connected():
            return fallback(summary, cancelled)
        decided = Event()
        result = {}
        lock = Lock()

        def decide(value, by):
            with lock:
                if "value" not in result:
                    result.update(value=bool(value), by=by)
                    decided.set()

        identifier = next(self.approval_ids)
        with self.approvals_lock:
            self.approvals[identifier] = {"summary": summary, "decide": decide}
        self.publish({"type": "approval", "id": identifier, "summary": summary})

        def ask_pc():
            answer = fallback(summary, lambda: cancelled() or decided.is_set())
            if not decided.is_set() and not cancelled():
                decide(answer, "pc")

        Thread(target=ask_pc, daemon=True).start()
        try:
            while not decided.wait(0.1):
                if cancelled():
                    break
        finally:
            with self.approvals_lock:
                self.approvals.pop(identifier, None)
        if result.get("by") == "phone":
            close_approval_dialog()
        approved = bool(result.get("value")) and not cancelled()
        self.publish({"type": "approvalClosed", "id": identifier, "approved": approved,
                      "by": result.get("by", "cancelled")})
        return approved

    def answer(self, identifier, approved):
        with self.approvals_lock:
            pending = self.approvals.get(identifier)
        if pending:
            pending["decide"](approved, "phone")
        return pending is not None

    # Phone input

    def welcome(self):
        with self.approvals_lock:
            approvals = [{"id": key, "summary": value["summary"]} for key, value in self.approvals.items()]
        return {"type": "welcome", "protocol": PROTOCOL, "status": self.state,
                "character": public_character(self.character), "history": list(self.history),
                "approvals": approvals, "voiceNotes": self.transcribe is not None}

    def handle_message(self, client, message):
        kind = message.get("type")
        if kind == "say":
            text = str(message.get("text", "")).strip()[:4000]
            if text:
                self.messages.put(text)
                client.send_json({"type": "queued", "text": text})
        elif kind == "approve":
            if not self.answer(message.get("id"), message.get("approved") is True):
                client.send_json({"type": "notice", "text": "That approval was already answered."})
        elif kind == "audio":
            client.audio = message.get("enabled") is True
        elif kind == "view":
            # Whether this phone draws her (and so wants poses), and how many poses a second.
            try:
                if "fps" in message:
                    self.set_view("fps", f"fps {max(2, min(30, int(message['fps'])))}")
            except (TypeError, ValueError):
                pass
            if "on" in message:
                was = client.view
                client.view = message.get("on") is True
                if client.view and not was:
                    for event in self.scene_events():
                        client.send_json(event)
                self.update_watching()
        elif kind == "snapshot":
            # Development check: the PC renders the current pose at this size and framing for comparison.
            try:
                width, height = int(message.get("width", 0)), int(message.get("height", 0))
                framing = "close" if message.get("framing") == "close" else "full"
                yaw = max(-3.2, min(3.2, float(message.get("yaw", 0))))
            except (TypeError, ValueError):
                return
            if 64 <= width <= 2048 and 64 <= height <= 2048:
                self.send_view_lines([f"snapshot {width} {height} {framing} {yaw:.4f}"])
        elif kind == "ping":
            client.send_json({"type": "pong"})

    def voice_note(self, body):
        if self.transcribe is None:
            raise RuntimeError("Voice notes are off in this session")
        decoded = subprocess.run(
            [self.ffmpeg, "-nostdin", "-v", "error", "-i", "pipe:0", "-ac", "1", "-ar", "16000", "-f", "f32le",
             "pipe:1"], input=body, capture_output=True, timeout=120, check=False)
        if decoded.returncode != 0 or not decoded.stdout:
            raise RuntimeError("Could not decode the voice note")
        import numpy as np

        samples = np.frombuffer(decoded.stdout[:len(decoded.stdout) // 4 * 4], dtype=np.float32).copy()
        with self.transcribe_lock:
            text = self.transcribe(samples).strip()
        if text:
            self.messages.put(text)
        return text


class RemoteHandler(BaseHTTPRequestHandler):
    bridge: RemoteBridge = None
    protocol_version = "HTTP/1.1"
    server_version = "compAInion"

    def log_message(self, format, *args):
        pass

    def cors(self):
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Headers", "Authorization, Content-Type, If-None-Match, ngrok-skip-browser-warning")
        self.send_header("Access-Control-Expose-Headers", "ETag, Content-Length")

    def reply(self, code, body=b"", content_type="application/json", headers=()):
        if isinstance(body, (dict, list)):
            body = json.dumps(body).encode("utf-8")
        self.send_response(code)
        self.cors()
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for name, value in headers:
            self.send_header(name, value)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def authorized(self):
        supplied = self.headers.get("Authorization", "")
        return supplied.startswith("Bearer ") and hmac.compare_digest(
            supplied[7:].strip().encode("utf-8"), self.bridge.token.encode("utf-8"))

    def do_OPTIONS(self):
        self.reply(204, content_type="text/plain")

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        if path == "/health":
            return self.reply(200, {"app": "compAInion", "protocol": PROTOCOL})
        if path == "/ws":
            return self.websocket()
        if path == "/model":
            return self.model()
        if path == "/stage":
            return self.stage()
        if path == "/shaders":
            if not self.authorized():
                return self.reply(401, {"error": "Wrong pairing token"})
            try:
                return self.reply(200, self.bridge.shaders(), headers=[("Cache-Control", "no-store")])
            except OSError as error:
                return self.reply(500, {"error": str(error)})
        self.reply(404, {"error": "Not found"})

    def stage(self):
        """The phone's stage page, one self-contained document: its WebView sends the tunnel's skip header only
        with this request. It holds no secrets; the app injects the pairing token before it runs."""
        try:
            page = (STAGE_DIR / "stage.html").read_text(encoding="utf-8")
            script = (STAGE_DIR / "stage.js").read_text(encoding="utf-8")
        except OSError:
            return self.reply(404, {"error": "The stage page is missing"})
        body = page.replace("<!-- stage.js -->", "<script>\n" + script.replace("</script", "<\\/script") + "\n</script>")
        self.reply(200, body.encode("utf-8"), "text/html; charset=utf-8", headers=[("Cache-Control", "no-store")])

    do_HEAD = do_GET

    def do_POST(self):
        if self.path.split("?", 1)[0] != "/voice":
            return self.reply(404, {"error": "Not found"})
        if not self.authorized():
            return self.reply(401, {"error": "Wrong pairing token"})
        try:
            body = self.read_body()
        except (ConnectionError, ValueError):
            body, self.close_connection = None, True
        if not body:
            return self.reply(413, {"error": "Send a voice note of up to 20 MB"})
        try:
            text = self.bridge.voice_note(body)
        except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
            return self.reply(500, {"error": str(error)})
        self.reply(200, {"text": text})

    def read_body(self):
        """The request body, or None when it is empty or over the limit. Accepts chunked uploads."""
        if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
            body = bytearray()
            while True:
                size = int(self.rfile.readline(64).split(b";", 1)[0].strip() or b"0", 16)
                if size == 0:
                    self.rfile.readline(64)
                    return bytes(body) or None
                if len(body) + size > MAX_VOICE_BYTES:
                    self.close_connection = True
                    return None
                body += read_exact(self.rfile, size)
                self.rfile.readline(64)
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            return None
        if not 0 < length <= MAX_VOICE_BYTES:
            self.close_connection = True
            return None
        return read_exact(self.rfile, length)

    def model(self):
        if not self.authorized():
            return self.reply(401, {"error": "Wrong pairing token"})
        character = self.bridge.character
        if character is None:
            return self.reply(404, {"error": "No active character"})
        etag = f'"{character["modelVersion"]}"'
        if self.headers.get("If-None-Match") == etag:
            return self.reply(304, headers=[("ETag", etag)])
        try:
            source = open(character["model"], "rb")
        except OSError:
            return self.reply(404, {"error": "The model file is missing"})
        with source:
            size = os.fstat(source.fileno()).st_size
            self.send_response(200)
            self.cors()
            self.send_header("Content-Type", "model/gltf-binary")
            self.send_header("Content-Length", str(size))
            self.send_header("ETag", etag)
            self.send_header("Cache-Control", "private, max-age=0, must-revalidate")
            self.end_headers()
            if self.command != "HEAD":
                while chunk := source.read(1 << 20):
                    self.wfile.write(chunk)

    def websocket(self):
        key = self.headers.get("Sec-WebSocket-Key")
        if self.headers.get("Upgrade", "").lower() != "websocket" or not key:
            return self.reply(400, {"error": "Expected a WebSocket upgrade"})
        accept = base64.b64encode(hashlib.sha1((key + WEBSOCKET_GUID).encode("ascii")).digest()).decode("ascii")
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        self.wfile.flush()
        self.close_connection = True
        bridge = self.bridge
        client = Client(self.connection, self.wfile, audio=False)
        try:
            self.connection.settimeout(10)
            opcode, payload = read_frame(self.rfile)
            hello = json.loads(payload) if opcode == 0x1 else {}
            token = str(hello.get("token", "")).encode("utf-8")
            if hello.get("type") != "hello" or not hmac.compare_digest(token, bridge.token.encode("utf-8")):
                client.write_now(0x1, json.dumps({"type": "error", "message": "Wrong pairing token"}).encode("utf-8"))
                client.write_now(0x8, struct.pack("!H", 4401))
                return
            client.audio = hello.get("audio") is True
            client.view = hello.get("view") is True
            self.connection.settimeout(90)  # The app pings every 20 s.
            client.start()
            client.send_json(bridge.welcome())
            if client.view:
                for event in bridge.scene_events():
                    client.send_json(event)
            with bridge.clients_lock:
                bridge.clients.append(client)
            bridge.update_watching()
            while client.open and not bridge.stopping.is_set():
                opcode, payload = read_frame(self.rfile)
                if opcode == 0x8:
                    client.send(0x8, payload[:2])
                    break
                if opcode == 0x9:
                    client.send(0xA, payload)
                elif opcode == 0x1:
                    try:
                        message = json.loads(payload)
                    except ValueError:
                        continue
                    if isinstance(message, dict):
                        bridge.handle_message(client, message)
        except (ConnectionError, OSError, ValueError):
            pass
        finally:
            client.close()
            bridge.prune()


def main():
    parser = argparse.ArgumentParser(description="Pair the compAInion phone app with this PC.")
    parser.add_argument("--enable", action="store_true", help="Turn the phone bridge on for the next voice session")
    parser.add_argument("--disable", action="store_true", help="Turn the phone bridge off")
    parser.add_argument("--new-token", action="store_true", help="Replace the pairing token (unpairs every phone)")
    args = parser.parse_args()
    VOICE_DIR.mkdir(parents=True, exist_ok=True)
    if args.enable or args.disable:
        (VOICE_DIR / "remote-access.txt").write_text("on\n" if args.enable else "off\n", encoding="ascii")
    token = remote_token(renew=args.new_token)
    print(f"Phone bridge: {'on' if remote_enabled() else 'off'} (port {DEFAULT_PORT}; restart voice chat to apply)")
    print(f"Pairing token: {token}")
    for index, address in enumerate(local_addresses()):
        print(f"Address: {address}:{DEFAULT_PORT}{'  (try this first)' if index == 0 else ''}")
    print("Away from home, install Tailscale on the PC and the phone and use the 100.x address.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
