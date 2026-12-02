from functools import partial
from http.server import HTTPServer, SimpleHTTPRequestHandler
import io
from pathlib import Path
import tarfile
from tempfile import TemporaryDirectory
from threading import Thread
import unittest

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

    def test_cancel_stops_the_download(self):
        with self.assertRaises(RuntimeError):
            model_setup.download(f"{model_setup.RELEASES}/{model_setup.VAD}", self.models / "x", "Test",
                                 lambda _: None, lambda: True, attempts=1)


if __name__ == "__main__":
    unittest.main()
