#!/usr/bin/env python3
"""Tests of the RoFormer runner's chunking (packaging/maker/engine/fks_roformer.py)
with stand-in models: every sample of a song of any length is covered, the
overlapping chunks add back up exactly, and a small real model (random
weights, the true layer shapes) runs a whole song. Needs torch (the engine's
own Python has it); skipped without it:

    <engine venv>/bin/python -I -B tools/maker-timing/test_fks_roformer.py
"""
import importlib.util
import os
import sys
import unittest

try:
    import torch
except ImportError:  # pragma: no cover
    torch = None

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "..", "packaging", "maker", "engine", "fks_roformer.py")


def load_runner():
    spec = importlib.util.spec_from_file_location("fks_roformer", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


@unittest.skipIf(torch is None, "torch is not installed")
class Chunking(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.runner = load_runner()
        cls.chunk = cls.runner.CHUNK

    def separate(self, model, samples, seed=1):
        generator = torch.Generator().manual_seed(seed)
        mix = torch.rand(2, samples, generator=generator) * 2 - 1
        seen = []
        voice = self.runner.separate_voice(model, mix, "cpu", progress=seen.append)
        self.assertEqual(tuple(voice.shape), (2, samples))
        self.assertTrue(seen and abs(seen[-1] - 1.0) < 1e-9)
        self.assertEqual(seen, sorted(seen))
        return mix, voice

    def test_a_model_that_hears_everything_gives_back_the_music(self):
        # Shorter than a chunk (zero padding), one chunk and a bit, and
        # several chunks not a whole number of steps long (reflected).
        for samples in (1000, self.chunk + 12345, 3 * self.chunk + 7, 5 * self.chunk // 2):
            with self.subTest(samples=samples):
                mix, voice = self.separate(lambda x: x, samples)
                self.assertLess(float((voice - mix).abs().max()), 1e-5)

    def test_what_a_model_hears_is_scaled_not_smeared(self):
        mix, voice = self.separate(lambda x: x * 0.25, 2 * self.chunk + 999)
        self.assertLess(float((voice - mix * 0.25).abs().max()), 1e-5)

    def test_every_chunk_is_whole(self):
        sizes = []

        def model(x):
            sizes.append(tuple(x.shape))
            return x
        self.separate(model, 2 * self.chunk + 5)
        self.assertTrue(sizes)
        self.assertTrue(all(size == (1, 2, self.chunk) for size in sizes))

    def test_a_small_real_model_runs_a_song(self):
        # The true layers with fewer of them and random weights: shapes,
        # the mel bands and the output layout, on the CPU.
        config = dict(self.runner.KJ_VOCALS)
        config.update(depth=1, dim=32, dim_head=16, heads=2, mask_estimator_depth=1)
        torch.manual_seed(0)
        model = self.runner.MelBandRoformer(**config).eval()
        mix, voice = self.separate(model, self.chunk + 4410)
        self.assertTrue(bool(torch.isfinite(voice).all()))


if __name__ == "__main__":
    sys.exit(0 if unittest.main(exit=False).result.wasSuccessful() else 1)
