"""Each delegated run's finish notification is delivered once, and its report is not readable early."""

import json
import tempfile
import unittest
from pathlib import Path
from queue import Empty, Queue
from threading import Event
from unittest.mock import patch

from coding_delegates import CodingDelegates, summarize_output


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


class InterruptTest(unittest.TestCase):
    def setUp(self):
        self.workspace = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        (self.workspace / "runs").mkdir()
        self.queue = Queue()
        self.delegates = CodingDelegates(self.workspace / "runs", self.workspace,
                                         lambda name: self.workspace, lambda text: text,
                                         on_finished=self.queue.put)
        self.launched = []

    def launch(self, session_after="session1", finish_on_own=False):
        """Start a run whose fake agent runs until stopped (or ends at once if finish_on_own)."""
        def execute(run_id, agent, access, session, prompt, cancel, stopped, **rest):
            self.launched.append((run_id, session, prompt))
            while not finish_on_own and not cancel():
                Event().wait(0.01)
            error = "Process cancelled or timed out" if cancel() else None
            return self.delegates.save(run_id, agent, access, ".", None, session, session_after, None,
                                       {"exit_code": 0, "truncated": False}, "partial work", error)

        self.execute = patch.object(self.delegates, "execute", side_effect=execute)
        self.execute.start()
        self.addCleanup(self.execute.stop)
        run_id = "c" * 32
        self.delegates.start(run_id, lambda: False, agent="claude", access="review", relative=".",
                             directory=self.workspace, prefix=["claude"], session=None, model=None,
                             prompt="first", env={}, timeout_seconds=60, resume_run_id=None)
        return run_id

    def wait_for(self, condition):
        for _ in range(500):
            if condition():
                return
            Event().wait(0.01)
        self.fail("timed out")

    def test_stop_with_follow_up_resumes_same_session_and_notifies_once(self):
        run_id = self.launch()
        self.wait_for(lambda: self.launched)
        result = self.delegates.interrupt(lambda _: True, None, run_id, follow_up="also check docs")
        follow_id = result["follow_up_run_id"]
        self.wait_for(lambda: len(self.launched) == 2)
        self.assertEqual(self.delegates.active(), 1)
        self.assertEqual(self.launched[1][:2], (follow_id, "session1"))
        self.assertIn("also check docs", self.launched[1][2])
        self.assertTrue(self.queue.empty())  # the stopped run is superseded, not announced
        self.assertEqual(self.delegates.interrupt(lambda _: True, None, follow_id)["run_id"], follow_id)
        self.assertEqual(self.queue.get(timeout=5)["run_id"], follow_id)
        self.assertEqual(self.delegates.record(run_id)["resumable"], True)

    def test_stop_without_follow_up_reports_and_ends(self):
        run_id = self.launch()
        self.wait_for(lambda: self.launched)
        self.delegates.interrupt(None, None, run_id)
        self.assertEqual(self.queue.get(timeout=5)["run_id"], run_id)
        self.assertEqual(len(self.launched), 1)
        self.assertEqual(self.delegates.active(), 1)  # until the notification is claimed
        self.assertTrue(self.delegates.claim_delivery(run_id))
        self.assertEqual(self.delegates.active(), 0)

    def test_queued_follow_up_waits_for_run_to_end(self):
        run_id = self.launch()
        self.wait_for(lambda: self.launched)
        self.delegates.interrupt(lambda _: True, None, run_id, follow_up="then this", stop=False)
        Event().wait(0.1)
        self.assertEqual(len(self.launched), 1)
        self.delegates.controls[run_id]["stop"].set()
        self.wait_for(lambda: len(self.launched) == 2)

    def test_declined_follow_up_leaves_run_alone(self):
        run_id = self.launch()
        self.wait_for(lambda: self.launched)
        self.assertFalse(self.delegates.interrupt(lambda _: False, None, run_id, follow_up="x")["approved"])
        self.assertFalse(self.delegates.controls[run_id]["stop"].is_set())
        self.delegates.interrupt(None, None, run_id)
        self.queue.get(timeout=5)

    def test_unknown_or_finished_run_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "not in progress"):
            self.delegates.interrupt(None, None, "d" * 32)
        with self.assertRaisesRegex(ValueError, "Choose a run ID"):
            self.delegates.interrupt(None, None, "nope")


class SummaryTest(unittest.TestCase):
    def test_claude_stream_keeps_session_and_partial_text(self):
        lines = [{"type": "system", "subtype": "init", "session_id": "abc-123"},
                 {"type": "assistant", "message": {"content": [{"type": "text", "text": "Half done"}]}}]
        output = "\n".join(json.dumps(line) for line in lines)
        self.assertEqual(summarize_output("claude", output), ("Half done", "abc-123", ""))

    def test_session_survives_truncated_output(self):
        head = json.dumps({"type": "thread.started", "thread_id": "thread-9"})
        self.assertEqual(summarize_output("codex", 'tail only"}', head)[1], "thread-9")


if __name__ == "__main__":
    unittest.main()
