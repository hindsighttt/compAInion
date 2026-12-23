"""Studio must know every status a reply can show, or she looks idle while she is working on it."""

import re
import unittest
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]


class StatusTests(unittest.TestCase):
    def test_studio_knows_every_reply_status(self):
        table = (PROJECT / "src" / "voice_controls.cpp").read_text(encoding="utf-8")
        table = table[table.index("replyStatuses[]{"):]
        known = set(re.findall(r'^    \{"([^"]+)"', table[:table.index("\n};")], re.MULTILINE))
        sent = set(re.findall(r'sendStatus\("([^"]+)"\)', (PROJECT / "tools" / "play_lipsync.mjs").read_text(encoding="utf-8")))
        self.assertGreater(len(sent), 5)
        self.assertEqual(sent - known, set())


if __name__ == "__main__":
    unittest.main()
