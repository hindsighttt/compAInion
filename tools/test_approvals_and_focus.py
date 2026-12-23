"""Approval rules for MCP calls, and the limit on handing focus back after background input."""
from pathlib import Path
from tempfile import TemporaryDirectory
import threading
import unittest
from unittest import mock

import background_input
from background_input import BackgroundInput
from desktop_agent import DesktopTools


class McpApproval(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.folder = Path(directory.name)
        self.asked = []
        self.answer = True
        self.tools = DesktopTools(self.folder, self.folder / "actions.jsonl", approval=self.approve,
                                  auto_approve=lambda: True)

    def approve(self, summary, _cancelled):
        self.asked.append(summary)
        return self.answer

    def run_tool(self, name, args, cancelled=lambda: False):
        return self.tools.execute(name, args, lambda _status: None, cancelled)

    def test_ask_first_still_asks_when_approvals_are_automatic(self):
        self.assertEqual(self.run_tool("mcp_approval", {"summary": "Use a tool"}), {"approved": True})
        self.assertEqual(self.asked, ["Use a tool"])
        self.assertIn('"approval_mode": "ask"', (self.folder / "actions.jsonl").read_text(encoding="utf-8"))

    def test_declining_is_respected(self):
        self.answer = False
        self.assertEqual(self.run_tool("mcp_approval", {"summary": "Use a tool"}), {"approved": False})

    def test_nothing_is_asked_after_the_session_closes(self):
        self.assertIn("error", self.run_tool("mcp_approval", {"summary": "Use a tool"}, lambda: True))
        self.assertEqual(self.asked, [])

    def test_her_other_tools_keep_following_automatic(self):
        self.tools.handlers["probe"] = lambda confirm, _cancel: {"approved": confirm("Do it?")}
        self.assertEqual(self.run_tool("probe", {}), {"approved": True})
        self.assertEqual(self.asked, [])


class FocusReturn(unittest.TestCase):
    def act(self, windows):
        """Run keep_focus() on a thread against a fake Windows and return (finished, times focus was requested)."""
        fake = mock.Mock(**{"IsWindow.return_value": True, "IsIconic.return_value": False})
        fake.GetForegroundWindow.side_effect = windows(fake)

        def use():
            with BackgroundInput(Path("unused.txt")).keep_focus():
                pass
        with mock.patch.object(background_input, "user32", fake):
            thread = threading.Thread(target=use, daemon=True)
            thread.start()
            thread.join(3)
            finished = not thread.is_alive()
            if not finished:   # let the stuck loop end before the real user32 comes back
                fake.GetForegroundWindow.side_effect = lambda: 1
                thread.join(3)
        return finished, fake.SetForegroundWindow.call_count

    def test_gives_up_when_windows_refuses(self):
        def refusing(_fake):
            first = iter([1])
            return lambda: next(first, 2)
        finished, requests = self.act(refusing)
        self.assertTrue(finished, "keep_focus never returned")
        self.assertGreater(requests, 1)

    def test_hands_focus_back(self):
        def stolen_once(fake):
            first = iter([1])
            return lambda: next(first, 1 if fake.SetForegroundWindow.called else 2)
        self.assertEqual(self.act(stolen_once), (True, 1))


if __name__ == "__main__":
    unittest.main()
