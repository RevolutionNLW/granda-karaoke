#!/usr/bin/env python3
"""Tests of the word timer's pieces that need no model
(packaging/maker/engine/fks_align.py): how typed words are spelt for the
model, and the alignment path. numpy is needed for the path tests (the
engine's own Python has it):

    <engine venv>/bin/python -I tools/maker-timing/test_fks_align.py
"""
import importlib.util
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "..", "packaging", "maker", "engine", "fks_align.py")
spec = importlib.util.spec_from_file_location("fks_align", SCRIPT)
fks_align = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fks_align)

# The model's letters (wav2vec 2.0 base 960 h): blank, word break, A-Z, apostrophe.
LABELS = ["-", "|"] + list("ETAONIHSRDLUMWCFGYPBVK'XJQZ")
VOCABULARY = {c: k for k, c in enumerate(LABELS)}

try:
    import numpy as np
except ImportError:  # pragma: no cover
    np = None


def spelt(word):
    letters, sure = fks_align.letters_of(word, VOCABULARY)
    return "".join(letters), sure


class Spelling(unittest.TestCase):
    def test_plain_words(self):
        self.assertEqual(spelt("Hello,"), ("HELLO", True))
        self.assertEqual(spelt("don’t"), ("DON'T", True))
        self.assertEqual(spelt("'cause"), ("CAUSE", True))

    def test_accents_and_letters_spelt_out(self):
        self.assertEqual(spelt("café"), ("CAFE", True))
        self.assertEqual(spelt("cœur"), ("COEUR", True))
        self.assertEqual(spelt("straße"), ("STRASSE", True))

    def test_numbers(self):
        self.assertEqual(spelt("21"), ("TWENTYONE", True))
        self.assertEqual(spelt("1999"), ("NINETEENNINETYNINE", True))
        self.assertEqual(spelt("'85"), ("EIGHTYFIVE", True))

    def test_not_sure(self):
        for word in ("007", "123456", "2nd", "4ever", "abc1", "любовь", "愛"):
            self.assertFalse(spelt(word)[1], word)

    def test_very_long_numbers_are_not_sure_and_never_fail(self):
        letters, sure = spelt("9" * 5000)
        self.assertFalse(sure)
        self.assertTrue(letters.startswith("NINENINE"))

    def test_nothing_to_sing(self):
        self.assertEqual(spelt("…"), ("", True))
        self.assertEqual(spelt("-"), ("", True))


class Bounds(unittest.TestCase):
    def test_path_memory_is_bounded(self):
        # A 3-minute song (9000 frames of 20 ms) with 2000 letters fits; two
        # hours of frames with 20,000 letters does not.
        self.assertTrue(fks_align.path_fits(9000, 2000))
        self.assertFalse(fks_align.path_fits(360000, 20000))
        self.assertTrue(fks_align.path_fits(fks_align.MAX_PATH_CELLS, 0))
        self.assertFalse(fks_align.path_fits(fks_align.MAX_PATH_CELLS, 1))


@unittest.skipIf(np is None, "numpy is not installed")
class Path(unittest.TestCase):
    def test_letters_follow_the_frames(self):
        # Frames favour A, then blank, then B: the path finds them there.
        frames = np.full((6, len(LABELS)), -10.0)
        for t, label in enumerate(["A", "A", "-", "-", "B", "B"]):
            frames[t, VOCABULARY[label]] = 0.0
        first, last, _ = fks_align.viterbi(np, frames, np.array([VOCABULARY["A"], VOCABULARY["B"]]))
        self.assertEqual((first[0], last[0]), (0, 1))
        self.assertEqual((first[1], last[1]), (4, 5))

    def test_repeated_letters_need_a_blank_between(self):
        frames = np.zeros((2, len(LABELS)))
        self.assertIsNone(fks_align.viterbi(np, frames, np.array([VOCABULARY["L"], VOCABULARY["L"]])))
        frames = np.zeros((3, len(LABELS)))
        self.assertIsNotNone(fks_align.viterbi(np, frames, np.array([VOCABULARY["L"], VOCABULARY["L"]])))


if __name__ == "__main__":
    unittest.main(verbosity=1)
