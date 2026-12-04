import base64
import http.client
import json
import os
from pathlib import Path
import socket
import struct
from tempfile import TemporaryDirectory
from threading import Event, Thread
from time import sleep, time
import unittest

from remote_bridge import RemoteBridge, active_character, read_frame

TOKEN = "test-token-0123456789"


class WebSocketClient:
    """Just enough of a masked WebSocket client to talk to the bridge."""

    def __init__(self, port, token=TOKEN, audio=False):
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=5)
        key = base64.b64encode(os.urandom(16)).decode()
        self.socket.sendall((f"GET /ws HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                             f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        self.stream = self.socket.makefile("rb")
        status = self.stream.readline()
        assert b"101" in status, status
        while self.stream.readline() not in (b"\r\n", b""):
            pass
        self.send({"type": "hello", "token": token, "audio": audio})

    def send(self, message):
        payload = json.dumps(message).encode()
        mask = os.urandom(4)
        header = struct.pack("!BB", 0x81, 0x80 | len(payload)) if len(payload) < 126 else \
            struct.pack("!BBH", 0x81, 0x80 | 126, len(payload))
        self.socket.sendall(header + mask + bytes(b ^ mask[i & 3] for i, b in enumerate(payload)))

    def receive(self):
        first, second = self.stream.read(2)
        length = second & 0x7F
        if length == 126:
            length = struct.unpack("!H", self.stream.read(2))[0]
        elif length == 127:
            length = struct.unpack("!Q", self.stream.read(8))[0]
        payload = self.stream.read(length)
        opcode = first & 0x0F
        return (opcode, json.loads(payload)) if opcode == 0x1 else (opcode, payload)

    def receive_json(self, kind):
        while True:
            opcode, message = self.receive()
            if opcode == 0x8:
                raise ConnectionError("closed")
            if opcode == 0x1 and message.get("type") == kind:
                return message

    def close(self):
        # The makefile() stream keeps the connection open until it is closed too.
        self.stream.close()
        self.socket.close()


def wait_for(condition, seconds=3):
    deadline = time() + seconds
    while time() < deadline:
        if condition():
            return True
        sleep(0.02)
    return False


class BridgeTests(unittest.TestCase):
    def setUp(self):
        self.directory = TemporaryDirectory()
        library = Path(self.directory.name)
        self.model = library / "model.glb"
        self.model.write_bytes(b"glTF" + bytes(100))
        (library / "abc").mkdir()
        (library / "active.txt").write_text("abc\n", encoding="utf-8")
        (library / "abc" / "profile.cfg").write_text(
            "waifu-character-2\n\"Cissia\"\n" + json.dumps(str(self.model)) +
            "\n\"Idle_Loop\"\n\"Idle_Loop\"\n\"Think_Loop\"\n", encoding="utf-8")
        self.transcribed = []

        def transcribe(samples):
            self.transcribed.append(len(samples))
            return "hello from the phone"

        self.bridge = RemoteBridge(TOKEN, port=0, host="127.0.0.1", library=library, transcribe=transcribe,
                                   log=lambda message: None).start()

    def tearDown(self):
        self.bridge.stop()
        self.directory.cleanup()

    def test_reads_the_active_character(self):
        character = active_character(Path(self.directory.name))
        self.assertEqual(character["name"], "Cissia")
        self.assertEqual(character["idleClip"], "Idle_Loop")
        self.assertEqual(character["thinkingClip"], "Think_Loop")
        self.assertEqual(character["modelBytes"], 104)

    def test_rejects_a_wrong_token(self):
        client = WebSocketClient(self.bridge.port, token="nope")
        try:
            message = client.receive_json("error")
            self.assertIn("token", message["message"])
            self.assertFalse(self.bridge.connected())
        finally:
            client.close()

    def test_welcome_then_say_is_queued_for_the_idle_loop(self):
        self.bridge.publish({"type": "reply", "text": "earlier"})
        client = WebSocketClient(self.bridge.port)
        try:
            welcome = client.receive_json("welcome")
            self.assertEqual(welcome["character"]["name"], "Cissia")
            self.assertNotIn("model", welcome["character"])
            self.assertEqual([item["text"] for item in welcome["history"]], ["earlier"])
            client.send({"type": "say", "text": "  open my notes  "})
            client.receive_json("queued")
            self.assertEqual(self.bridge.next_message(), "open my notes")
            self.assertIsNone(self.bridge.next_message())
            self.bridge.status("Speaking")
            self.assertEqual(client.receive_json("status")["status"], "Speaking")
        finally:
            client.close()

    def test_phone_answers_an_approval_before_the_pc(self):
        client = WebSocketClient(self.bridge.port)
        try:
            client.receive_json("welcome")
            self.assertTrue(wait_for(self.bridge.connected))
            pc_asked, pc_released = Event(), Event()

            def pc_dialog(summary, cancelled):
                pc_asked.set()
                while not cancelled():
                    sleep(0.01)
                pc_released.set()
                return False

            result = {}
            worker = Thread(target=lambda: result.update(
                approved=self.bridge.approval("Run: dir", lambda: False, pc_dialog)))
            worker.start()
            request = client.receive_json("approval")
            self.assertEqual(request["summary"], "Run: dir")
            self.assertTrue(pc_asked.wait(2))
            client.send({"type": "approve", "id": request["id"], "approved": True})
            worker.join(3)
            self.assertTrue(result["approved"])
            self.assertTrue(pc_released.wait(2), "the PC dialog must stop waiting once the phone answered")
            closed = client.receive_json("approvalClosed")
            self.assertEqual((closed["approved"], closed["by"]), (True, "phone"))
        finally:
            client.close()

    def test_without_a_phone_the_pc_dialog_decides(self):
        self.assertTrue(self.bridge.approval("x", lambda: False, lambda summary, cancelled: True))
        self.assertFalse(self.bridge.approval("x", lambda: False, lambda summary, cancelled: False))

    def test_audio_goes_only_to_audio_clients(self):
        listener = WebSocketClient(self.bridge.port, audio=True)
        chat = WebSocketClient(self.bridge.port, audio=False)
        try:
            listener.receive_json("welcome")
            chat.receive_json("welcome")
            self.assertTrue(wait_for(lambda: len(self.bridge.clients) == 2))
            block = struct.pack("<h", 3) + bytes(512)
            self.bridge.audio(block * 2)
            opcode, payload = listener.receive()
            self.assertEqual((opcode, payload), (0x2, b"\x01" + block * 2))
            chat.send({"type": "ping"})
            self.assertEqual(chat.receive(), (0x1, {"type": "pong"}))
        finally:
            listener.close()
            chat.close()

    def test_a_phone_that_stops_reading_never_blocks_the_session(self):
        stalled = WebSocketClient(self.bridge.port, audio=True)
        try:
            self.assertTrue(wait_for(lambda: len(self.bridge.clients) == 1))
            chunk = (struct.pack("<h", 3) + bytes(512)) * 16
            started = time()
            for _ in range(2_000_000 // len(chunk)):
                self.bridge.audio(chunk)
                self.bridge.status(f"Speaking {_ % 2}")
            self.assertLess(time() - started, 1.0)
        finally:
            stalled.close()

    def connect_viewer(self, key=None):
        port, real_key = self.bridge.view_environment().split(":")
        viewer = socket.create_connection(("127.0.0.1", int(port)), timeout=5)
        viewer.sendall(f"compAInion-view {key or real_key}\n".encode())
        return viewer, viewer.makefile("rb")

    @staticmethod
    def view_message(kind, payload):
        return struct.pack("!I", len(payload) + 1) + kind + payload

    def test_viewer_scene_and_poses_reach_drawing_phones_and_watch_follows_them(self):
        viewer, commands = self.connect_viewer()
        try:
            self.assertEqual(sorted(commands.readline() for _ in range(2)), [b"fps 20\n", b"watch 0\n"])
            scene = {"format": 1, "joints": 2, "primitives": []}
            viewer.sendall(self.view_message(b"M", json.dumps(scene).encode())
                           + self.view_message(b"S", b"lighting.enabled = true\n"))
            deadline = time() + 5
            while self.bridge.render_settings is None and time() < deadline:
                sleep(0.02)
            phone = WebSocketClient(self.bridge.port, audio=True)
            try:
                phone.receive_json("welcome")
                # Audio-only phones do not make the PC send poses; turning the view on does, with the scene first.
                phone.send({"type": "view", "on": True, "fps": 12})
                self.assertEqual(phone.receive_json("scene")["scene"], scene)
                self.assertEqual(phone.receive_json("render")["settings"], "lighting.enabled = true\n")
                self.assertEqual({commands.readline() for _ in range(2)}, {b"fps 12\n", b"watch 1\n"})
                pose = b"\x00\x00\x02\x00" + bytes(28) + bytes(28)
                viewer.sendall(self.view_message(b"P", pose))
                while True:
                    opcode, payload = phone.receive()
                    if opcode == 0x2:
                        break
                self.assertEqual(payload, b"\x03" + pose)
                phone.send({"type": "snapshot", "width": 590, "height": 1280, "framing": "close", "yaw": 0.25})
                self.assertEqual(commands.readline(), b"snapshot 590 1280 close 0.2500\n")
            finally:
                phone.close()
            self.assertEqual(commands.readline(), b"watch 0\n")
        finally:
            viewer.close()

    def test_stage_page_and_shaders(self):
        connection = http.client.HTTPConnection("127.0.0.1", self.bridge.port, timeout=5)
        connection.request("GET", "/stage")
        response = connection.getresponse()
        page = response.read().decode("utf-8")
        self.assertEqual(response.status, 200)
        self.assertIn("<script>", page)
        self.assertNotIn(TOKEN, page)
        connection.request("GET", "/shaders")
        response = connection.getresponse()
        response.read()
        self.assertEqual(response.status, 401)
        connection.request("GET", "/shaders", headers={"Authorization": f"Bearer {TOKEN}"})
        response = connection.getresponse()
        shaders = json.loads(response.read())
        self.assertIn("void main()", shaders["lighting.frag"])
        connection.close()

    def test_viewer_with_the_wrong_key_is_dropped(self):
        viewer, commands = self.connect_viewer(key="0" * 32)
        try:
            self.assertEqual(commands.readline(), b"")
        finally:
            viewer.close()

    def test_model_download_needs_the_token(self):
        connection = http.client.HTTPConnection("127.0.0.1", self.bridge.port, timeout=5)
        connection.request("GET", "/model")
        self.assertEqual(connection.getresponse().status, 401)
        connection.close()
        connection = http.client.HTTPConnection("127.0.0.1", self.bridge.port, timeout=5)
        connection.request("GET", "/model", headers={"Authorization": f"Bearer {TOKEN}"})
        response = connection.getresponse()
        self.assertEqual(response.status, 200)
        self.assertEqual(response.read(), self.model.read_bytes())
        etag = response.getheader("ETag")
        connection.request("GET", "/model", headers={"Authorization": f"Bearer {TOKEN}", "If-None-Match": etag})
        response = connection.getresponse()
        response.read()
        self.assertEqual(response.status, 304)
        connection.close()

    def test_voice_note_is_transcribed_and_queued(self):
        self.bridge.ffmpeg = os.environ.get("WAIFU_FFMPEG", "ffmpeg")
        wav = (b"RIFF" + struct.pack("<I", 36 + 3200) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 1, 16000, 32000, 2, 16)
               + b"data" + struct.pack("<I", 3200) + bytes(3200))
        connection = http.client.HTTPConnection("127.0.0.1", self.bridge.port, timeout=20)
        connection.request("POST", "/voice", body=wav, headers={"Authorization": f"Bearer {TOKEN}"})
        response = connection.getresponse()
        body = json.loads(response.read())
        connection.close()
        if response.status == 500 and "decode" in body.get("error", "").lower():
            self.skipTest("FFmpeg is not on PATH")
        self.assertEqual(response.status, 200, body)
        self.assertEqual(body["text"], "hello from the phone")
        self.assertEqual(self.transcribed, [1600])
        self.assertEqual(self.bridge.next_message(), "hello from the phone")

    def test_frames_reject_unmasked_clients(self):
        class Stream:
            def __init__(self, data):
                self.data = data

            def read(self, size):
                chunk, self.data = self.data[:size], self.data[size:]
                return chunk

        with self.assertRaises(ConnectionError):
            read_frame(Stream(b"\x81\x02hi"))


if __name__ == "__main__":
    unittest.main()
