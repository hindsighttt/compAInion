from functools import partial
from http.server import HTTPServer, SimpleHTTPRequestHandler
import io
from pathlib import Path
import tarfile
from tempfile import TemporaryDirectory
from threading import Thread
import unittest
from unittest.mock import patch

import model_setup


class QuietHandler(SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


class ModelSetup(unittest.TestCase):
    def setUp(self):
        self.directory = TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        root = Path(self.directory.name)
        self.served, self.models = root / "served", root / "models"
        self.served.mkdir()
        (self.served / model_setup.VAD).write_bytes(b"vad")
        with tarfile.open(self.served / f"{model_setup.PARAKEET}.tar.bz2", "w:bz2") as bundle:
            for file in model_setup.PARAKEET_FILES:
                data = file.encode()
                info = tarfile.TarInfo(f"{model_setup.PARAKEET}/{file}")
                info.size = len(data)
                bundle.addfile(info, io.BytesIO(data))
        server = HTTPServer(("127.0.0.1", 0), partial(QuietHandler, directory=str(self.served)))
        Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)  # Cleanups run last-in first-out: stop serving, then close.
        self.addCleanup(server.shutdown)
        self.original = model_setup.RELEASES
        model_setup.RELEASES = f"http://127.0.0.1:{server.server_port}"
        self.addCleanup(setattr, model_setup, "RELEASES", self.original)

    def test_downloads_once_then_does_nothing(self):
        messages = []
        self.assertEqual(len(model_setup.missing_models(self.models)), 2)
        self.assertTrue(model_setup.ensure_speech_models(self.models, messages.append))
        self.assertEqual(model_setup.missing_models(self.models), [])
        self.assertIn("Unpacking speech model", messages)
        self.assertEqual(list(self.models.glob("*.part")) + list(self.models.glob("*.tar.bz2")), [])
        self.assertFalse(model_setup.ensure_speech_models(self.models, messages.append))

    def test_failure_leaves_no_partial_files_and_explains(self):
        (self.served / model_setup.VAD).unlink()
        with self.assertRaisesRegex(RuntimeError, "internet connection"):
            model_setup.ensure_speech_models(self.models, lambda _: None)
        self.assertEqual(list(self.models.glob("*.part")), [])

    def test_carries_on_where_a_download_was_cut_off(self):
        data, asked = bytes(range(256)) * 16, []

        class Ranges(QuietHandler):
            def do_GET(self):
                asked.append(self.headers.get("Range"))
                start = int((asked[-1] or "bytes=0-")[6:-1])
                if start >= len(data):
                    return self.send_error(416)
                self.send_response(206 if start else 200)
                self.send_header("Content-Length", str(len(data) - start))
                self.end_headers()
                self.wfile.write(data[start:])

        server = HTTPServer(("127.0.0.1", 0), Ranges)
        Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        self.models.mkdir()
        target = self.models / "model"
        for already, requests in ((data[:1000], ["bytes=1000-"]), (data + b"too much", [f"bytes={len(data) + 8}-", None])):
            asked.clear()
            (self.models / "model.part").write_bytes(already)
            model_setup.download(f"http://127.0.0.1:{server.server_port}/x", target, "Test", lambda _: None, lambda: False)
            self.assertEqual(target.read_bytes(), data)
            self.assertEqual(asked, requests)
            self.assertFalse((self.models / "model.part").exists())

    def test_cancel_stops_the_download(self):
        with self.assertRaises(RuntimeError):
            model_setup.download(f"{model_setup.RELEASES}/{model_setup.VAD}", self.models / "x", "Test",
                                 lambda _: None, lambda: True, attempts=1)

    def test_pro_downloads_external_weights_and_repairs_incomplete_files(self):
        files = {"encoder-model.int8.onnx": b"graph", "encoder-model.int8.onnx.data": b"external weights"}
        for file, data in files.items():
            (self.served / file).write_bytes(data)
        sizes = {file: len(data) for file, data in files.items()}
        progress = []
        engine = model_setup.FLUID_SPEECH_PRO
        with (
            patch.object(model_setup, "FLUID_SPEECH_PRO_URL", model_setup.RELEASES),
            patch.dict(model_setup.FLUID_SPEECH_PRO_FILES, sizes, clear=True),
        ):
            ensure_pro = partial(model_setup.ensure_speech_models, self.models, progress.append,
                                 engine=engine, include_vad=False)
            self.assertTrue(ensure_pro())
            self.assertFalse(ensure_pro())
            self.assertFalse((self.models / model_setup.VAD).exists())
            self.assertFalse((self.models / model_setup.PARAKEET).exists())
            folder = self.models / engine
            weights = folder / "encoder-model.int8.onnx.data"
            weights.write_bytes(b"truncated")
            self.assertTrue(ensure_pro())
            self.assertEqual(weights.read_bytes(), files[weights.name])

    def test_cancelled_download_removes_temporary_file(self):
        self.models.mkdir()
        cancelled = iter((False, True))
        with self.assertRaisesRegex(RuntimeError, "Cancelled"):
            model_setup.download(f"{model_setup.RELEASES}/{model_setup.VAD}", self.models / "x", "Test",
                                 lambda _: None, lambda: next(cancelled))
        self.assertEqual(list(self.models.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
