"""Checks connecting this PC to an account, and signing it out again. Nothing here reaches the real server.

    python tools/run_tests.py account

account_test.exe is the app's own account code, with a server on this computer in the real one's place.
ACCOUNT_BUILD names the build folder.
"""
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import threading
import time
import unittest

from account import account_token

BUILD = Path(os.environ.get("ACCOUNT_BUILD", Path(__file__).resolve().parents[1] / "build"))
TOOL = BUILD / f"tests/Release/account_test{'.exe' if sys.platform == 'win32' else ''}"
SECRET, TOKEN, CODE = "cpl_" + "1" * 64, "cpd_" + "2" * 64, "KMPT4827"
PAGE = f"page https://compainion.cc/connect?code={CODE}"
PLAN = {"plan_id": "free", "voice_seconds": 1200, "voice_seconds_used": 60, "replies": 100, "replies_used": 7, "max_devices": 2,
        "resets_at": "2027-01-22T10:11:12.345+00:00"}


class Service:
    """Answers like our server does, or as wrongly as a test asks for. An answer is (status, body, seconds to wait)."""

    def __init__(self):
        self.asked = []  # (method and path, body, Authorization)
        self.headers = []  # All of each request's.
        self.answers = {
            "POST /device/start": [(200, {"device_code": SECRET, "user_code": CODE, "expires_in": 600, "interval": 1})],
            "POST /device/poll": [(202, {"status": "pending"}), (200, {"status": "connected", "token": TOKEN})],
            "GET /me?app_version=0.11.0": [(200, PLAN)],
            "POST /device/sign-out": [(200, {"status": "signed_out"})],
        }
        service = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def answer(self):
                body = self.rfile.read(int(self.headers.get("Content-Length") or 0)).decode()
                name = f"{self.command} {self.path.removeprefix('/functions/v1/api')}"
                service.asked.append((name, json.loads(body) if body else None, self.headers.get("Authorization")))
                service.headers.append(self.headers)
                answers = service.answers.get(name, [(404, {"error": "not_found"})])
                status, said, *wait = answers.pop(0) if len(answers) > 1 else answers[0]
                time.sleep(wait[0] if wait else 0)
                data = said.encode() if isinstance(said, str) else json.dumps(said).encode()
                try:
                    self.send_response(status)
                    if status in (301, 302, 307):
                        self.send_header("Location", "/functions/v1/api/elsewhere")
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                except OSError:
                    pass  # The app didn't wait for it.

            do_GET = do_POST = answer

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.daemon_threads = True
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def names(self):
        return [name for name, *_ in self.asked]


class AccountTest(unittest.TestCase):
    def setUp(self):
        self.folder = TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.file = Path(self.folder.name) / "voice chat é" / "account.key"
        self.service = Service()
        self.addCleanup(self.service.server.server_close)
        self.addCleanup(self.service.server.shutdown)

    def run_steps(self, *steps, port=None):
        result = subprocess.run([str(TOOL), "run", str(self.file), *steps], capture_output=True, timeout=60,
                                env={**os.environ, "ACCOUNT_TEST_PORT": str(port or self.service.server.server_port)})
        said = result.stdout.decode("utf-8", "replace").splitlines()
        self.assertEqual(result.returncode, 0, said)
        self.assertNotIn(TOKEN, "\n".join(said))
        return said

    def connected(self):
        self.run_steps("open", "connect", "for:connected free 7")
        self.assertTrue(self.file.is_file())
        self.service.asked.clear()

    def test_rules(self):
        result = subprocess.run([str(TOOL), "rules", self.folder.name], capture_output=True, text=True, timeout=30)
        self.assertEqual(result.stdout.strip(), "All good")

    def test_goes_from_a_code_to_a_plan(self):
        said = self.run_steps("open", "for:out", "connect", "for:connected free 7")
        self.assertEqual([line for line in said if line not in ("starting", "connected")], ["out", f"waiting {CODE}", PAGE, "connected free 7"])
        start, poll, _, me = self.service.asked
        self.assertEqual((start[0], start[1]["app_version"], start[2]), ("POST /device/start", "0.11.0", None))
        self.assertTrue(1 <= len(start[1]["name"]) <= 60)
        self.assertEqual(poll, ("POST /device/poll", {"device_code": SECRET}, None))
        self.assertEqual(me[2], f"Bearer {TOKEN}")
        self.assertNotIn(TOKEN.encode(), self.file.read_bytes())
        self.assertEqual(account_token(self.file.parent), TOKEN, "the voice session can read it")

    def test_says_nothing_about_this_pc(self):
        self.run_steps("open", "connect", "for:connected free 7")
        sent = {name.lower() for headers in self.service.headers for name in headers}
        self.assertLessEqual(sent, {"connection", "content-type", "user-agent", "content-length", "host", "authorization", "cache-control", "pragma"})

    def test_stays_connected_after_a_restart(self):
        self.connected()
        self.assertEqual(self.run_steps("open", "for:connected free 7")[-1], "connected free 7")
        self.assertEqual(self.service.names(), ["GET /me?app_version=0.11.0"])

    def test_asks_nothing_without_an_account(self):
        self.assertEqual(self.run_steps("open", "wait:300"), ["out"])
        self.assertEqual(self.service.asked, [])

    def test_waits_before_its_first_question(self):
        self.connected()
        self.assertEqual(self.run_steps("open-later", "wait:300"), ["connected"])
        self.assertEqual(self.service.asked, [])

    def test_the_page_being_open_asks_once_a_minute(self):
        self.connected()
        self.run_steps("open-later", *["refresh", "wait:20"] * 20, "for:connected free 7")
        self.assertEqual(len(self.service.asked), 1)

    def test_signing_out_tells_the_server_and_forgets(self):
        self.connected()
        self.assertEqual(self.run_steps("open-later", "sign-out", "wait:500", "open", "wait:200"), ["out"])
        self.assertEqual([(name, bearer) for name, _, bearer in self.service.asked], [("POST /device/sign-out", f"Bearer {TOKEN}")])
        self.assertFalse(self.file.exists())

    def test_signing_out_works_when_the_server_does_not(self):
        for status, body in ((404, {"error": "not_found"}), (500, "broken"), (401, "<html>a hotel's sign-in page")):
            self.setUp()
            self.connected()
            self.service.answers["POST /device/sign-out"] = [(status, body)]
            self.assertEqual(self.run_steps("open-later", "sign-out", "for:out listed")[-1], "out listed")
            self.assertFalse(self.file.exists())

    def test_signed_out_on_the_website(self):
        self.connected()
        self.service.answers["GET /me?app_version=0.11.0"] = [(401, {"error": "signed_out"})]
        self.assertEqual(self.run_steps("open", "for:out removed")[-1], "out removed")
        self.assertFalse(self.file.exists())

    def test_nothing_else_signs_this_pc_out(self):
        self.connected()
        for status, body in ((401, "<html>a hotel's sign-in page"), (401, {"error": "other"}), (403, {"error": "signed_out"}), (500, {"error": "server_error"}),
                             (200, "damaged"), (200, "x" * 100000), (302, {})):
            self.service.answers["GET /me?app_version=0.11.0"] = [(status, body)]
            self.assertEqual(self.run_steps("open", "for:connected offline")[-1], "connected offline", (status, body))
            self.assertTrue(self.file.is_file())
        self.assertNotIn("GET /elsewhere", self.service.names(), "the token follows no redirect")

    def test_without_internet(self):
        self.assertEqual(self.run_steps("open", "connect", "for:out offline", port=1)[-1], "out offline")

    def test_too_many_codes(self):
        self.service.answers["POST /device/start"] = [(429, {"error": "slow_down"})]
        self.assertEqual(self.run_steps("open", "connect", "for:out busy")[-1], "out busy")

    def test_codes_that_are_not_codes(self):
        for change in ({"user_code": "A&next=//evil.example"}, {"user_code": ""}, {"user_code": 5}, {"device_code": "a\r\nb"}, {"user_code": "A" * 40}):
            self.service.answers["POST /device/start"] = [(200, {"device_code": SECRET, "user_code": CODE, "expires_in": 600, "interval": 1, **change})]
            self.assertEqual(self.run_steps("open", "connect", "for:out offline")[-1], "out offline", change)

    def test_a_code_runs_out(self):
        self.service.answers["POST /device/poll"] = [(410, {"error": "expired"})]
        self.assertEqual(self.run_steps("open", "connect", "for:out expired")[-1], "out expired")
        # The app's own clock says so too, when the server can't be reached.
        self.service.answers["POST /device/poll"] = [(500, "broken")]
        self.service.answers["POST /device/start"] = [(200, {"device_code": SECRET, "user_code": CODE, "expires_in": 2, "interval": 1})]
        self.assertEqual(self.run_steps("open", "connect", "for:out expired")[-1], "out expired")

    def test_a_short_outage_while_waiting(self):
        self.service.answers["POST /device/poll"] = [(502, "bad gateway"), (200, {"status": "connected", "token": TOKEN})]
        self.assertEqual(self.run_steps("open", "connect", "for:connected free 7")[-1], "connected free 7")

    def test_cancelling(self):
        said = self.run_steps("open", "connect", f"for:waiting {CODE}", "cancel", "wait:1500")
        self.assertEqual(said[-1], "out")
        self.assertEqual(self.service.names(), ["POST /device/start"])

    def test_cancelling_before_there_is_a_code(self):
        self.service.answers["POST /device/start"] = [(200, {"device_code": SECRET, "user_code": CODE, "expires_in": 600, "interval": 1}, 0.5)]
        said = self.run_steps("open", "connect", "wait:200", "cancel", "wait:1000")
        self.assertNotIn(PAGE, said)
        self.assertEqual(said[-1], "out")

    def test_cancelling_at_the_last_moment_gives_the_place_back(self):
        self.service.answers["POST /device/poll"] = [(200, {"status": "connected", "token": TOKEN}, 1)]
        said = self.run_steps("open", "connect", f"for:waiting {CODE}", "wait:1500", "cancel", "wait:1500")
        self.assertEqual(said[-1], "out")
        self.assertFalse(self.file.exists())
        self.assertEqual(self.service.asked[-1], ("POST /device/sign-out", {}, f"Bearer {TOKEN}"))

    def test_a_token_that_can_not_be_saved(self):
        self.file.parent.parent.joinpath(self.file.parent.name).write_text("a file where the folder should be")
        self.assertEqual(self.run_steps("open", "connect", "for:out unsaved", "wait:300")[-1], "out unsaved")
        self.assertEqual(self.service.asked[-1][0], "POST /device/sign-out")

    def test_closing_the_app_never_waits(self):
        self.connected()
        self.service.answers["GET /me?app_version=0.11.0"] = [(200, PLAN, 10)]
        said = self.run_steps("open", "wait:500", "stop")
        self.assertLess(int(said[-1].split()[2]), 1500)


def main():
    # Mostly waiting, so all at the same time.
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(AccountTest)
    results = []

    def one(test):
        result = unittest.TestResult()
        test.run(result)
        return result

    with ThreadPoolExecutor(6) as pool:
        results = list(pool.map(one, suite))
    wrong = [problem for result in results for problem in result.failures + result.errors]
    for test, text in wrong:
        print(test.id(), text, sep="\n")
    print(f"{len(results) - len({test.id() for test, _ in wrong})} of {len(results)} passed")
    return bool(wrong) or not results


if __name__ == "__main__":
    raise SystemExit(main())
