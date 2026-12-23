from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from dictation_words import DictationWords, find_corrections


class ApplyTest(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.file = Path(folder.name) / "dictation-words.txt"
        self.words = DictationWords(self.file)

    def check(self, lines, *examples):
        self.file.write_text("\n".join(lines) + "\n", encoding="utf-8")
        for heard, expected in examples:
            self.assertEqual(self.words.apply(heard), expected)

    def test_replaces_whole_words_only(self):
        self.check(["Versal\tVercel"], ("Deploy on Versal.", "Deploy on Vercel."), ("versal's logs", "Vercel's logs"),
                   ("Universal and Versalia", "Universal and Versalia"))

    def test_several_words(self):
        self.check(["cube cuttle\tkubectl"], ("run cube  cuttle now", "run kubectl now"), ("Cube cuttle.", "Kubectl."))

    def test_one_replacement_does_not_change_another(self):
        self.check(["one\ttwo", "two\tthree", "open code\tOpenCode", "code\tCode"],
                   ("one two open code code", "two three OpenCode Code"))

    def test_special_characters(self):
        self.check(["see plus\tC++", "c#\tC\\1", "strasse\tStraße", "émile\tÉmile"],
                   ("see plus and C# in strasse with émile", "C++ and C\\1 in Straße with Émile"))

    def test_missing_and_malformed_files(self):
        self.assertEqual(self.words.apply("hello"), "hello")
        self.check(["", "nothing", "a\tb\tc", "\tempty", "good\tfine"], ("good a", "fine a"))
        self.file.write_bytes(b"\xff\xfe\x00bad")
        self.assertEqual(self.words.apply("good"), "fine")  # The last list that could be read.


class FindTest(unittest.TestCase):
    def check(self, *examples):
        for before, after, expected in examples:
            with self.subTest(after=after):
                self.assertEqual(find_corrections(before, after), expected)

    def test_finds_a_fixed_word(self):
        text = "I will deploy it on Versal today, okay?"
        self.check((text, text.replace("Versal", "Vercel"), [("Versal", "Vercel")]),
                   (text, "I will deploy it on Vercel, and then today, okay?", [("Versal", "Vercel")]),
                   (text, text.replace("Versal", "Vercel") + " I typed more afterwards.", [("Versal", "Vercel")]),
                   ("Ask Sissia.", "Ask Cissia.", [("Sissia", "Cissia")]),
                   ("Please run cube cuttle again now", "Please run kubectl again now", [("cube cuttle", "kubectl")]),
                   ("I use open code every day", "I use OpenCode every day", [("open code", "OpenCode")]),
                   ("Ask Jon and Katrin about it now", "Ask John and Catrin about it now",
                    [("Jon", "John"), ("Katrin", "Catrin")]))

    def test_capitals(self):
        self.check(("push it to github now", "push it to GitHub now", [("github", "GitHub")]),
                   ("I told cissia about it", "I told Cissia about it", [("cissia", "Cissia")]),
                   ("hello there my friend", "Hello there my friend", []),
                   ("Fine. then we go", "Fine. Then we go", []),
                   ("on that Same bosom", "on that same bosom", []))

    def test_ignores_ordinary_edits(self):
        text = "We deploy the big update over there tomorrow"
        self.check((text, text, []), (text, text + ".", []), (text, "", []),
                   (text, text.replace("big", "large"), []), (text, text.replace("deploy", "deployed"), []),
                   (text, text.replace("there", "their"), []), (text, text.replace("big ", ""), []),
                   (text, text.replace("big", "very big"), []), (text, text.replace("update", "updates"), []),
                   (text, "Something else entirely was written here instead of it", []),
                   ("It costs 15 euros now", "It costs 50 euros now", []))

    def test_very_long_text_is_not_compared(self):
        self.assertEqual(find_corrections("Ask Jon", "Ask John " + "word " * 5000), [])


if __name__ == "__main__":
    unittest.main()
