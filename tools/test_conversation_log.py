from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import voice_chat


class ConversationLogTest(unittest.TestCase):
    def setUp(self):
        self.folder = TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.path = Path(self.folder.name) / "conversation.txt"
        self.path.write_text("user\tfrom the last session\n", encoding="utf-8")
        self.add = voice_chat.conversation_log(self.path)

    def lines(self):
        return self.path.read_bytes().decode("utf-8").splitlines(keepends=True)

    def test_a_new_session_starts_empty(self):
        self.assertEqual(self.lines(), [])

    def test_every_message_is_one_line(self):
        self.add({"type": "user", "text": "Hi\nthere\t you", "source": "voice"})
        self.add({"type": "reply", "text": "Héllo ♪\r\n\r\nSecond part."})
        self.add({"type": "error", "message": "No connection"})
        self.add({"type": "done"})
        self.assertEqual(self.lines(), ["user\tHi there you\n", "reply\tHéllo ♪ Second part.\n",
                                        "error\tNo connection\n", "done\t\n"])

    def test_a_stopped_reply_says_so_and_other_events_stay_out(self):
        self.add({"type": "done", "interrupted": True})
        self.add({"type": "status", "text": "Speaking"})
        self.assertEqual(self.lines(), ["stopped\t\n"])

    def test_a_lost_folder_does_not_end_the_conversation(self):
        add = voice_chat.conversation_log(self.path)
        self.path.unlink()
        self.path.mkdir()
        add({"type": "user", "text": "Hi"})


if __name__ == "__main__":
    unittest.main()
