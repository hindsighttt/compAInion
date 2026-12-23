"""The user's own spellings for dictation: replaces words that are heard wrongly, and finds new ones in the
corrections the user makes to pasted text. Only word pairs are kept, never the text around them.

The app writes dictation-words.txt and dictation-declined.txt: one "heard<tab>correct" pair a line.
"""

from difflib import SequenceMatcher
from pathlib import Path
import re

MAX_WORDS = 3  # "cube cuttle" can be one word, "kubectl".
MAX_LETTERS = 60
MAX_FOUND = 3
SIMILAR = 0.5  # Less alike than this, the user chose another word instead of fixing one.
EDGES = " \t\r\n.,!?;:\"“”‘’'()[]{}<>…"
ENDINGS = {"s", "es", "ed", "d", "ing", "er", "ly", "ies", "'s", "’s"}
# Heard correctly far more often than not, so they must never be replaced everywhere.
COMMON = frozenset("""a about after all also am an and any are as at back be because been before being but by can come
could day did do does done down each even every few find first for from get give go going good got had has have he hear
her here him his how i if in into is it it's its just know knew last let like little long look made make many may me
might more most much must my need new no not now of off on once one only or other our out over own people right said
same say see she should so some still such take than that that's the their them then there there's these they they're
thing think this those through time to too two under until up us use very want was way we we're week weak well went
were what when where which while who whose why will with won work would write year yes you you're your""".split())


def pairs(path):
    """The pairs in a file, or None when it cannot be read just now."""
    try:
        lines = Path(path).read_text(encoding="utf-8-sig").splitlines()
    except FileNotFoundError:
        return []
    except (OSError, ValueError):  # Being replaced.
        return None
    fields = (line.split("\t") for line in lines)
    return [(heard.strip(), correct.strip()) for heard, correct in (row for row in fields if len(row) == 2)
            if heard.strip() and correct.strip()]


class DictationWords:
    def __init__(self, path):
        self.path = Path(path)
        self.known = []

    def load(self):
        found = pairs(self.path)
        if found is not None:
            self.known = found
        return self.known

    def apply(self, text):
        """Every replacement is made once, on what was heard, so one never changes the result of another."""
        words = {" ".join(heard.casefold().split()): (heard, correct) for heard, correct in self.load()}
        if not words:
            return text
        longest = sorted(words, key=len, reverse=True)
        pattern = "|".join(r"\s+".join(map(re.escape, heard.split())) for heard in longest)

        def replace(match):
            heard, correct = words.get(" ".join(match[0].casefold().split()), (None, match[0]))
            # At the start of a sentence.
            if heard and correct.islower() and heard[0].islower() and match[0][0].isupper():
                return correct[0].upper() + correct[1:]
            return correct

        return re.sub(rf"(?<!\w)(?:{pattern})(?!\w)", replace, text, flags=re.IGNORECASE)


def plain(text):
    return "".join(filter(str.isalnum, text)).casefold()


def likeness(heard, correct):
    return SequenceMatcher(None, plain(heard), plain(correct), autojunk=False).ratio()


def inflected(one, other):
    """"deploy" and "deployed": the sentence was changed, not the word."""
    one, other = one.casefold(), other.casefold()
    shared = 0
    while shared < min(len(one), len(other)) and one[shared] == other[shared]:
        shared += 1
    tails = {one[shared:], other[shared:]}
    return shared >= 3 and bool(tails & ENDINGS) and tails <= ENDINGS | {"", "e", "y"}


def worth_learning(heard, correct, starts_sentence):
    if max(len(heard), len(correct)) > MAX_LETTERS or min(len(plain(heard)), len(plain(correct))) < 2:
        return False
    if not re.search(r"[^\W\d_]", heard) or not re.search(r"[^\W\d_]", correct):
        return False
    if heard.casefold() in COMMON:
        return False
    if heard.casefold() == correct.casefold():
        # "github" to "GitHub", or a name in the middle of a sentence. Never only an ordinary capital.
        return heard != correct and (any(letter.isupper() for letter in correct[1:]) or
                                     (correct[0].isupper() and not starts_sentence))
    if " " not in heard + correct and inflected(heard, correct):
        return False
    return likeness(heard, correct) >= SIMILAR


def find_corrections(pasted, edited):
    """The (heard, correct) pairs that turn the pasted text into what the user made of it."""
    before, after = pasted.split(), edited.split()
    if len(after) > 4 * len(before) + 200:
        return []
    old, new = ([word.strip(EDGES) for word in words] for words in (before, after))
    steps = [step for step in SequenceMatcher(None, old, new, autojunk=False).get_opcodes() if step[0] != "equal"]
    changed = sum(end - start for _, start, end, _, _ in steps)
    if changed > max(3, len(before) // 2):  # Written anew.
        return []
    found = []
    for kind, start, end, new_start, new_end in steps:
        if kind != "replace":
            continue
        count, new_count = end - start, new_end - new_start
        if count == new_count and all(likeness(*words) >= SIMILAR for words in zip(old[start:end], new[new_start:new_end])):
            choices = [[(start + i, start + i + 1, new_start + i, new_start + i + 1)] for i in range(count)]
        else:
            # Words typed next to the fixed one belong to the same change; keep the part most like what was heard.
            choices = [[(start, end, first, last) for first, last in
                        ((new_start, new_end), (new_start, min(new_start + count, new_end)),
                         (max(new_end - count, new_start), new_end))]]
        for options in choices:
            _, heard, correct, at = max(((likeness(" ".join(old[a:b]), " ".join(new[c:d])), " ".join(old[a:b]),
                                          " ".join(new[c:d]), a) for a, b, c, d in options
                                         if b - a <= MAX_WORDS and d - c <= MAX_WORDS),
                                        key=lambda option: option[0], default=(0, "", "", 0))
            starts_sentence = at == 0 or before[at - 1][-1] in ".!?:"
            if heard and correct and worth_learning(heard, correct, starts_sentence):
                found.append((heard, correct))
    return list(dict.fromkeys(found))[:MAX_FOUND]
