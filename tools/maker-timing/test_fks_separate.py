#!/usr/bin/env python3
"""Tests of the separation script's own arithmetic and arguments
(packaging/maker/engine/fks_separate.py), without any model: every way makes
the music from the voices as documented (roformer: the original minus
RoFormer's voice alone, the 11 Dec 2026 comparison's "Version 2"), the voice
kept is Demucs's, and the whole-song gain is applied only to what would clip.
The arithmetic needs numpy (the engine's own Python has it; skipped without
it); the arguments are checked with any Python:

    <engine venv>/bin/python -I -B tools/maker-timing/test_fks_separate.py
"""
import importlib.util
import json
import os
import subprocess
import sys
import unittest

try:
    import numpy as np
except ImportError:  # pragma: no cover
    np = None

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "..", "packaging", "maker", "engine", "fks_separate.py")


def load_script():
    spec = importlib.util.spec_from_file_location("fks_separate", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


@unittest.skipIf(np is None, "numpy is not installed")
class Ways(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.script = load_script()
        rng = np.random.default_rng(7)
        cls.mix = rng.uniform(-0.8, 0.8, (1000, 2)).astype(np.float32)
        cls.demucs = rng.uniform(-0.3, 0.3, (1003, 2)).astype(np.float32)   # models may give a few more samples
        cls.roformer = rng.uniform(-0.3, 0.3, (1001, 2)).astype(np.float32)

    def test_roformer_is_the_original_minus_roformers_voice_alone(self):
        music = self.script.music_from("roformer", self.mix, self.demucs, self.roformer)
        np.testing.assert_array_equal(music, self.mix - self.roformer[:1000])

    def test_combined_is_the_original_minus_the_average(self):
        music = self.script.music_from("ensemble", self.mix, self.demucs, self.roformer)
        np.testing.assert_array_equal(music, self.mix - (self.demucs[:1000] + self.roformer[:1000]) / 2)

    def test_the_first_way_is_the_original_minus_demucss_voice(self):
        music = self.script.music_from("difference", self.mix, self.demucs)
        np.testing.assert_array_equal(music, self.mix - self.demucs[:1000])

    def test_the_voices_are_not_changed(self):
        demucs, roformer = self.demucs.copy(), self.roformer.copy()
        self.script.music_from("roformer", self.mix, self.demucs, self.roformer)
        np.testing.assert_array_equal(demucs, self.demucs)
        np.testing.assert_array_equal(roformer, self.roformer)

    def test_only_what_would_clip_is_made_quieter(self):
        self.assertEqual(self.script.gain_for(np.full((10, 2), 0.5, np.float32)), 1.0)
        self.assertEqual(self.script.gain_for(np.full((10, 2), 0.97, np.float32)), 1.0)
        self.assertAlmostEqual(self.script.gain_for(np.array([[1.169, -0.2]])), 0.98 / 1.169)
        self.assertAlmostEqual(self.script.gain_for(np.array([[0.1, -1.96]])), 0.5)
        self.assertEqual(self.script.gain_for(np.zeros((0, 2))), 1.0)


class Arguments(unittest.TestCase):
    def run_script(self, *args):
        return subprocess.run([sys.executable, "-I", "-B", SCRIPT, *args], capture_output=True, text=True, timeout=60)

    def test_every_way_is_offered(self):
        result = self.run_script("--help")
        self.assertEqual(result.returncode, 0)
        self.assertIn("{difference,stems,ensemble,roformer}", result.stdout)

    def test_roformer_alone_needs_the_weights(self):
        # Refused before anything is read (no model, no music needed).
        for way in ("roformer", "ensemble"):
            result = self.run_script("--mix", "missing.wav", "--out", "nowhere", "--instrumental", way)
            self.assertEqual(result.returncode, 2)
            self.assertIn("RoFormer weights", json.loads(result.stdout.strip().splitlines()[-1])["error"])
            self.assertFalse(os.path.exists("nowhere"))

    def test_an_unknown_way_is_refused(self):
        self.assertNotEqual(self.run_script("--mix", "m.wav", "--out", "o", "--instrumental", "version4").returncode, 0)


if __name__ == "__main__":
    unittest.main()
