"""Each delegated run's finish notification is delivered once, and its report is not readable early."""

import tempfile
import unittest
from pathlib import Path
from queue import Empty, Queue
from unittest.mock import patch

from coding_delegates import CodingDelegates


RUN_ID = "a" * 32


class DeliveryTest(unittest.TestCase):
    def setUp(self):
        self.workspace = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.queue = Queue()
        self.seen_during_callback = None
        self.delegates = CodingDelegates(self.workspace / "runs", self.workspace,
                                         lambda name: self.workspace, lambda text: text,
                                         on_finished=self.finished)
        (self.workspace / "runs").mkdir()

    def finished(self, answer):
        # A tool call landing right as the process exits must not see the report.
        self.seen_during_callback = self.delegates.read_report(None, None, answer["run_id"])
        self.queue.put(answer)

    def run_job(self, run_id=RUN_ID):
        self.delegates.running[run_id] = {"run_id": run_id, "agent": "claude", "access": "review", "cwd": "."}

        def execute(**job):
            return self.delegates.save(run_id, "claude", "review", ".", None, None, "session1", None,
                                       {"exit_code": 0, "truncated": False}, "All tests pass.", None)

        with patch.object(self.delegates, "execute", side_effect=execute):
            self.delegates.background(run_id=run_id, resume_run_id=None, agent="claude", access="review",
                                      relative=".", model=None, session=None)

    def test_report_withheld_until_claimed_then_delivered_once(self):
        self.run_job()
        self.assertEqual(self.seen_during_callback["status"], "finishing")
        self.assertNotIn("report", self.seen_during_callback)
        self.assertEqual(self.delegates.active(), 1)
        listed = self.delegates.list_runs(None, None)["runs"]
        self.assertEqual([run["status"] for run in listed], ["finishing"])
        with patch("coding_delegates.command_prefix", return_value=["claude.exe"]), \
                self.assertRaisesRegex(ValueError, "background notification"):
            self.delegates.delegate(lambda _: True, lambda: False, "claude", "again", resume_run_id=RUN_ID)

        report = self.queue.get_nowait()
        self.assertTrue(self.delegates.claim_delivery(report["run_id"]))
        self.assertFalse(self.delegates.claim_delivery(report["run_id"]))
        self.assertEqual(self.delegates.active(), 0)
        with self.assertRaises(Empty):
            self.queue.get_nowait()

        reread = self.delegates.read_report(None, None, RUN_ID)
        self.assertEqual(reread["report"], "All tests pass.")
        self.assertTrue(reread["already_delivered"])
        self.assertEqual([run["status"] for run in self.delegates.list_runs(None, None)["runs"]], ["finished"])

    def test_repeated_finish_for_same_run_is_not_queued_twice(self):
        self.run_job()
        self.run_job()
        self.assertEqual(self.queue.qsize(), 1)
        self.assertTrue(self.delegates.claim_delivery(RUN_ID))
        self.run_job()
        self.assertEqual(self.queue.qsize(), 1)

    def test_unknown_run_cannot_be_claimed(self):
        self.assertFalse(self.delegates.claim_delivery("b" * 32))
        self.assertFalse(self.delegates.claim_delivery(None))

    def test_failed_callback_releases_report(self):
        def broken(answer):
            raise RuntimeError("queue closed")

        self.delegates.on_finished = broken
        self.run_job()
        self.assertEqual(self.delegates.active(), 0)
        self.assertEqual(self.delegates.read_report(None, None, RUN_ID)["report"], "All tests pass.")
        self.assertNotIn("already_delivered", self.delegates.read_report(None, None, RUN_ID))


if __name__ == "__main__":
    unittest.main()
