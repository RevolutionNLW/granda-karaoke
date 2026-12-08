#!/usr/bin/env python3
"""Makes a synthetic "sung" song with exactly known word timings, for
measuring how well the Song Maker times words (see
docs/design/v0.2.0-modern-karaoke.md, acceptance fix 3).

    make_synthetic_song.py <out folder> [--seed N] [--voice NAME]

Writes into <out folder> (nothing else is touched):
    mix.wav       44.1 kHz stereo: the voice over a made-up backing (chords,
                  bass and drums)
    voice.wav     the voice alone
    lyrics.txt    the words, one line per line (made-up words, nobody's song)
    truth.json    {"lines": [[[startMs, endMs], ...], ...]}: when each word
                  really starts and ends (where its sound is, measured on the
                  synthesised word itself)

The voice is macOS's own speech synthesis (`say`), one word at a time, at a
pitch from a simple tune, some words drawn out as a singer would hold them,
short joining words quick, a chorus sung twice, a run of "oh"s and lines
sung straight on with no gap. Needs macOS, numpy and soundfile.
"""
import argparse
import json
import os
import random
import subprocess
import sys
import tempfile

import numpy as np
import soundfile as sf

RATE = 44100

# Made-up words (no song's lyrics). "~" marks a held word.
LYRICS = [
    "Morning comes along the river~",
    "Lanterns swinging in the breeze",
    "Every window wakes the city~",
    "Carry me across the sea~",
    "Sing it louder, sing it softer",
    "Hold the moment while it lasts~",
    "Sing it louder, sing it softer",
    "Hold the moment while it lasts~",
    "Oh, oh, oh~",
    "Paper boats and silver ladders",
    "Twenty bridges in the rain~",
    "Sing it louder, sing it softer",
    "Hold the moment while it lasts~",
]
# A simple tune (semitones above the voice's base), one per word, repeating.
TUNE = [0, 2, 4, 5, 7, 5, 4, 2, 0, -1, 0, 4, 7, 9, 7, 4]


def synthesise(word, voice, rate_wpm, pitch, folder):
    path = os.path.join(folder, "w.wav")
    text = f"[[pbas {pitch}]][[pmod 0]]{word}"
    subprocess.run(["say", "-v", voice, "-r", str(rate_wpm), "-o", path, "--file-format=WAVE", "--data-format=LEF32@44100", text],
                   check=True)
    audio, rate = sf.read(path, dtype="float32", always_2d=True)
    audio = audio.mean(axis=1)
    assert rate == RATE, rate
    level = 20 * np.log10(np.abs(audio) + 1e-9)
    sounding = np.nonzero(level > np.max(level) - 45)[0]
    if len(sounding) == 0:
        return np.zeros(1, dtype=np.float32)
    return audio[sounding[0]:sounding[-1] + 1]


def backing(seconds, rng):
    n = int(seconds * RATE)
    t = np.arange(n) / RATE
    out = np.zeros(n, dtype=np.float64)
    beat = 60 / 96
    chords = [[57, 60, 64], [53, 57, 60], [48, 52, 55], [55, 59, 62]]
    for bar in range(int(seconds / (4 * beat)) + 1):
        chord = chords[bar % len(chords)]
        a = int(bar * 4 * beat * RATE)
        b = min(n, int((bar + 1) * 4 * beat * RATE))
        if a >= n:
            break
        tt = t[a:b] - t[a]
        for note in chord:
            f = 440 * 2 ** ((note - 69) / 12)
            saw = 2 * ((tt * f) % 1) - 1
            out[a:b] += 0.05 * saw * np.minimum(1, tt * 20)
        f = 440 * 2 ** ((chord[0] - 24 - 69) / 12)
        out[a:b] += 0.12 * np.sin(2 * np.pi * f * tt)
    for k in range(int(seconds / beat)):
        a = int(k * beat * RATE)
        m = min(n - a, int(0.12 * RATE))
        if m <= 0:
            break
        env = np.exp(-np.arange(m) / (0.03 * RATE))
        out[a:a + m] += 0.35 * np.sin(2 * np.pi * 55 * np.arange(m) / RATE) * env
        h = int(a + beat * RATE / 2)
        mh = min(n - h, int(0.04 * RATE))
        if mh > 0:
            out[h:h + mh] += 0.05 * rng.standard_normal(mh) * np.exp(-np.arange(mh) / (0.008 * RATE))
    # Soften the saw edges a little.
    kernel = np.ones(8) / 8
    return np.convolve(out, kernel, mode="same").astype(np.float32)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("out")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--voice", default="Samantha")
    args = parser.parse_args()
    rng = random.Random(args.seed)
    nrng = np.random.default_rng(args.seed)
    os.makedirs(args.out, exist_ok=True)
    voice_track = []
    truth = []
    cursor = 6.0  # an intro
    k = 0
    with tempfile.TemporaryDirectory() as tmp:
        for li, line in enumerate(LYRICS):
            if li in (4, 9):
                cursor += 7.0  # instrumental breaks
            words = line.split()
            times = []
            straight_on = li in (5, 7)  # sung straight on from the line before
            if not straight_on and li > 0:
                cursor += rng.uniform(0.6, 1.6)
            for word in words:
                held = word.endswith("~")
                text = word.rstrip("~")
                quick = len(text.strip(",.")) <= 3
                rate = 70 if held else (220 if quick else rng.choice([150, 170, 190]))
                pitch = 48 + TUNE[k % len(TUNE)]
                k += 1
                clip = synthesise(text, args.voice, rate, pitch, tmp)
                start = cursor
                voice_track.append((start, clip))
                times.append([round(start * 1000), round((start + len(clip) / RATE) * 1000)])
                cursor = start + len(clip) / RATE + (0.0 if held else rng.uniform(0.02, 0.12))
            truth.append(times)
        seconds = cursor + 4.0
        voice = np.zeros(int(seconds * RATE), dtype=np.float32)
        for start, clip in voice_track:
            a = int(round(start * RATE))
            voice[a:a + len(clip)] += clip[:len(voice) - a]
        voice *= 0.5 / max(1e-6, np.max(np.abs(voice)))
        music = backing(seconds, nrng)
        music *= 0.35 / max(1e-6, np.max(np.abs(music)))
        mix = voice + music
        mix *= 0.9 / np.max(np.abs(mix))
        sf.write(os.path.join(args.out, "mix.wav"), np.stack([mix, mix], axis=1), RATE, subtype="PCM_16")
        sf.write(os.path.join(args.out, "voice.wav"), voice, RATE, subtype="PCM_16")
    with open(os.path.join(args.out, "lyrics.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(line.replace("~", "") for line in LYRICS) + "\n")
    with open(os.path.join(args.out, "truth.json"), "w", encoding="utf-8") as f:
        json.dump({"lines": truth}, f)
    print(json.dumps({"seconds": round(seconds, 1), "words": sum(len(t) for t in truth)}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
