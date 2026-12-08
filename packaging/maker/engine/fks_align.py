#!/usr/bin/env python3
"""Frankie's Karaoke Studio - Song Maker engine: precise word timing (macOS).

Times the user's own words against the separated vocal by forced alignment:
an acoustic model (wav2vec 2.0 base, fine-tuned on 960 hours of LibriSpeech;
Meta, MIT licence; via torchaudio) gives, every 20 ms, how likely each letter
is being sung, and the words - exactly as typed, in their order - are laid
over the whole song along the most likely path (CTC Viterbi). Nothing is
recognised: the words are never changed, added or dropped; they are only
given times. Then every word's start is moved back to where its sound
actually begins when the model marked it late (a held note: the model tends
to mark a long vowel near its end), and nothing is placed where the voice is
silent.

    fks_align.py --vocals vocals.wav --words words.json --out timing.json
                 [--device auto|mps|cpu]

words.json: {"lines": [["word", ...], ...]}
timing.json:
    {"format": 1, "model": "wav2vec2-base-960h", "frameMs": 20,
     "lines": [{"words": [{"start": ms, "end": ms, "score": 0..1,
                           "snapped": bool}, ...]}, ...]}
    A word with nothing to sing (only punctuation) has start -1.
    score: how sure the model is that the word is sung there (the mean
    likelihood of its letters on the path); low scores are for the program
    to treat as not sure.

Progress and the result are JSON lines on stdout, as fks_separate.py:
    {"progress": 0.5}
    {"done": true, "device": "mps", "seconds": 4.2, "words": 179}
    {"error": "plain words"}

Only the given files are read and written. The model's weights must already
be in TORCH_HOME (put there, checked, by setup-maker-engine.sh): nothing is
downloaded here.
"""
import argparse
import json
import math
import os
import sys
import time

MODEL_FILE = "wav2vec2_fairseq_base_ls960_asr_ls960.pth"
FRAME_MS = 20
SAMPLE_RATE = 16000

ONES = ("zero one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen "
        "sixteen seventeen eighteen nineteen").split()
TENS = "_ _ twenty thirty forty fifty sixty seventy eighty ninety".split()


def say(**fields):
    print(json.dumps(fields), flush=True)


def spell(n):
    """A number as it is sung ("21" -> "twentyone"; the letters are what matter)."""
    if n < 20:
        return ONES[n]
    if n < 100:
        return TENS[n // 10] + ("" if n % 10 == 0 else ONES[n % 10])
    if n < 1000:
        return ONES[n // 100] + "hundred" + ("" if n % 100 == 0 else spell(n % 100))
    if n < 10000 and n % 100 != 0 and 1100 <= n < 2100:  # a year: "1999" -> nineteen ninetynine
        return spell(n // 100) + spell(n % 100)
    return "".join(ONES[int(d)] for d in str(n))


# The most frames x path states the alignment may hold (bytes; see main).
MAX_PATH_CELLS = 1_500_000_000

# Letters the model does not have, written as it would spell them.
SPELLED_AS = {"Œ": "OE", "Æ": "AE", "Ø": "O", "Ł": "L", "Đ": "D", "Ð": "D", "Þ": "TH", "ẞ": "SS"}


def letters_of(word, vocabulary):
    """The model's letters for a typed word, and whether they are surely how it
    is sung. Accents are left off ("café" -> CAFE) and some letters spelt as
    the model would ("cœur" -> COEUR); a plain number is spelt out ("21" ->
    TWENTYONE). Not sure (the word is placed but given no time, so its line is
    never trusted): a letter the model cannot spell, a number with a leading
    zero or more than four digits, or digits joined to letters ("2nd")."""
    import unicodedata
    out = []
    sure = True
    digits = ""
    text = unicodedata.normalize("NFKD", word.replace("’", "'")).upper()
    text = "".join(SPELLED_AS.get(c, c) for c in text)

    def number():
        nonlocal sure
        if len(digits) > 4 or (len(digits) > 1 and digits[0] == "0"):
            sure = False  # read digit by digit, to help place the rest
            return list("".join(ONES[int(d)] for d in digits).upper())
        return list(spell(int(digits)).upper())

    for c in text:
        if c.isdigit() and c in "0123456789":
            digits += c
            continue
        if digits:
            out += number()
            digits = ""
            if c.isalpha():
                sure = False
        if c in vocabulary and c not in "|-<>":
            out.append(c)
        elif c.isalnum():
            sure = False  # a letter (or digit) of another alphabet
        # Anything else (an accent, punctuation) is left off.
    if digits:
        joined = bool(out) and out[-1] != "'"
        out += number()
        if joined:
            sure = False
    while out and out[0] == "'":
        out.pop(0)
    while out and out[-1] == "'":
        out.pop()
    return out, sure


# ---- The pieces that need no model (tested on their own) --------------------------

def path_fits(frames, tokens):
    """Whether the alignment path of `tokens` letters over `frames` frames
    fits in the memory it may use (one byte per frame and state)."""
    return frames * (2 * tokens + 1) <= MAX_PATH_CELLS


def viterbi(np, log_probs, tokens, blank=0):
    """The most likely CTC path of `tokens` through `log_probs` (frames x
    labels). For each token: its first and last frame and the frames' log
    probabilities. Every token gets at least one frame (the path must fit:
    at least as many frames as tokens, plus one between repeats)."""
    frames = log_probs.shape[0]
    states = 2 * len(tokens) + 1
    ext = np.zeros(states, dtype=np.int64)
    ext[1::2] = tokens
    neg = -1e30
    score = np.full(states, neg)
    score[0] = log_probs[0, blank]
    if states > 1:
        score[1] = log_probs[0, ext[1]]
    back = np.zeros((frames, states), dtype=np.int8)
    skip = np.zeros(states, dtype=bool)
    if states > 3:
        skip[3::2] = ext[3::2] != ext[1:-2:2]
    for t in range(1, frames):
        stay = score
        one = np.concatenate(([neg], score[:-1]))
        two = np.where(skip, np.concatenate(([neg, neg], score[:-2])), neg)
        best = np.maximum(stay, np.maximum(one, two))
        back[t] = np.where(best == stay, 0, np.where(best == one, 1, 2))
        score = best + log_probs[t, ext]
    state = states - 1 if states == 1 or score[states - 1] >= score[states - 2] else states - 2
    if score[state] <= neg / 2:
        return None
    first = [-1] * len(tokens)
    last = [-1] * len(tokens)
    probs = [[] for _ in tokens]
    for t in range(frames - 1, -1, -1):
        if state % 2 == 1:
            k = state // 2
            if last[k] < 0:
                last[k] = t
            first[k] = t
            probs[k].append(float(log_probs[t, ext[state]]))
        state -= int(back[t, state])
    return first, last, probs


def loudness_db(np, audio, rate, step_ms=10):
    """The voice's loudness (dB, RMS over 20 ms) every step_ms."""
    hop = int(rate * step_ms / 1000)
    win = 2 * hop
    count = max(1, (len(audio) - win) // hop + 1)
    if len(audio) < win:
        return np.full(1, -120.0)
    squares = np.concatenate(([0.0], np.cumsum(audio.astype(np.float64) ** 2)))
    starts = np.arange(count) * hop
    rms = np.sqrt((squares[starts + win] - squares[starts]) / win)
    return 20 * np.log10(rms + 1e-9)


def silent_frames(np, db, frames, step_ms=10):
    """CTC frames (20 ms) where the voice is silent: more than 40 dB under
    its loud parts for at least 300 ms."""
    loud = np.percentile(db, 99) if len(db) else 0
    quiet = db < loud - 40
    out = np.zeros(frames, dtype=bool)
    run = 0
    for k in range(len(quiet) + 1):
        if k < len(quiet) and quiet[k]:
            run += 1
            continue
        if run * step_ms >= 300:
            a = (k - run) * step_ms // FRAME_MS + 1
            b = k * step_ms // FRAME_MS - 1
            out[max(0, a):max(0, min(frames, b))] = True
        run = 0
    return out


def onsets(np, db, step_ms=10, rise_db=8.0):
    """Where a sound begins: the energy rises by rise_db or more from the 40 ms
    before to the 40 ms after (local strongest), as (ms, rise)."""
    n = len(db)
    w = 4
    if n < 2 * w + 1:
        return []
    c = np.concatenate(([0.0], np.cumsum(db)))
    k = np.arange(w, n - w)
    after = (c[k + w] - c[k]) / w
    before = (c[k] - c[k - w]) / w
    rise = after - before
    out = []
    for i in range(1, len(rise) - 1):
        if rise[i] >= rise_db and rise[i] >= rise[i - 1] and rise[i] > rise[i + 1]:
            out.append(((i + w) * step_ms, float(rise[i])))
    return out


def snap_starts(_words, starts, ends, found_onsets, longest_ms=1500, late_ms=40):
    """Moves a word's start back to where its sound begins: the latest onset
    between the end of the word before and a moment after the start found
    (at most longest_ms back). Returns the new starts and which moved."""
    new = list(starts)
    moved = [False] * len(starts)
    previous_end = 0
    for i in range(len(starts)):
        if starts[i] < 0:
            continue
        low = max(previous_end + FRAME_MS, starts[i] - longest_ms)
        high = starts[i] + late_ms
        best = None
        for ms, _rise in found_onsets:
            if low <= ms <= high:
                best = ms
            elif ms > high:
                break
        if best is not None and abs(best - starts[i]) >= FRAME_MS:
            new[i] = best
            moved[i] = True
        previous_end = max(previous_end, ends[i])
    return new, moved


def word_ends(np, db, starts, last_letters, total_ms, step_ms=10, fall_db=20.0, quiet_ms=150):
    """When each word stops being sung: when the next one starts, or before
    that where the voice falls silent (by fall_db under how loud it sings,
    for at least quiet_ms) after the word's last letter."""
    loud = np.percentile(db, 99) if len(db) else 0
    sung = db[db > loud - 40]
    level = np.median(sung) if len(sung) else loud
    quiet = db < level - fall_db
    ends = []
    for i, start in enumerate(starts):
        nxt = total_ms
        for later in starts[i + 1:]:
            if later >= 0:
                nxt = later
                break
        if start < 0:
            ends.append(-1)
            continue
        end = nxt
        k = max(0, last_letters[i] // step_ms)
        run = 0
        while k < len(quiet) and k * step_ms < nxt:
            if quiet[k]:
                run += 1
                if run * step_ms >= quiet_ms:
                    end = (k - run + 1) * step_ms
                    break
            else:
                run = 0
            k += 1
        ends.append(int(max(start + FRAME_MS, min(end, nxt))))
    return ends


# ---- Running it --------------------------------------------------------------------

def emissions(np, torch, model, audio16, device, chunk_s=20.0, overlap_s=2.0):
    """Log probabilities of every label, every 20 ms, over the whole voice
    (in overlapping chunks: the model's memory grows with the square of its
    input)."""
    hop = SAMPLE_RATE * FRAME_MS // 1000
    total = max(1, len(audio16) // hop)
    out = None
    chunk = int(chunk_s * SAMPLE_RATE)
    over = int(overlap_s * SAMPLE_RATE)
    start = 0
    while start < len(audio16):
        a = max(0, start - over)
        b = min(len(audio16), start + chunk + over)
        x = torch.from_numpy(audio16[a:b]).float().unsqueeze(0).to(device)
        with torch.inference_mode():
            em, _ = model(x)
            em = torch.log_softmax(em, dim=-1)[0].float().cpu().numpy()
        if out is None:
            out = np.full((total, em.shape[1]), -1e4, dtype=np.float32)
            out[:, 0] = 0.0
        keep = (start - a) // hop
        f = start // hop
        n = min(chunk // hop, len(em) - keep, total - f)
        if n > 0:
            out[f:f + n] = em[keep:keep + n]
        start += chunk
        say(progress=round(min(0.95, 0.1 + 0.8 * start / max(1, len(audio16))), 3))
    return out


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--vocals", required=True)
    parser.add_argument("--words", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--device", default="auto")
    args = parser.parse_args()
    started = time.monotonic()
    try:
        import numpy as np
        import soundfile as sf
        import torch
        import torchaudio
    except Exception as error:  # noqa: BLE001 - reported to the program
        say(error=f"the timing engine is not installed correctly ({error})")
        return 2
    try:
        lines = json.load(open(args.words, encoding="utf-8"))["lines"]
        if not isinstance(lines, list) or not all(isinstance(l, list) and all(isinstance(w, str) for w in l)
                                                  for l in lines):
            raise ValueError("not a list of lines of words")
    except Exception as error:  # noqa: BLE001
        say(error=f"the words could not be read ({error})")
        return 2
    home = os.environ.get("TORCH_HOME", "")
    if not home or not os.path.isfile(os.path.join(home, "hub", "checkpoints", MODEL_FILE)):
        say(error="the word timing model is not installed (set up the Song Maker engine again)")
        return 2
    device = args.device
    if device == "auto":
        device = "mps" if torch.backends.mps.is_available() else "cpu"
    try:
        bundle = torchaudio.pipelines.WAV2VEC2_ASR_BASE_960H
        labels = bundle.get_labels()
        vocabulary = {c: k for k, c in enumerate(labels)}
        model = bundle.get_model().to(device).eval()
        audio, rate = sf.read(args.vocals, dtype="float32", always_2d=True)
        audio = audio.mean(axis=1)
        say(progress=0.05)
        audio16 = torchaudio.functional.resample(torch.from_numpy(audio), rate, SAMPLE_RATE).numpy()
        log_probs = emissions(np, torch, model, audio16, device)
    except Exception as error:  # noqa: BLE001
        say(error=f"the voice could not be timed ({error})")
        return 1

    # Nothing is sung where the voice is silent.
    db = loudness_db(np, audio, rate)
    silent = silent_frames(np, db, log_probs.shape[0])
    log_probs[silent, 1:] -= 30.0

    tokens, owner = [], []
    flat = [(li, wi, w) for li, line in enumerate(lines) for wi, w in enumerate(line)]
    unsure = set()
    try:
        for k, (_li, _wi, w) in enumerate(flat):
            letters, sure = letters_of(w, vocabulary)
            if not sure:
                unsure.add(k)
            if not letters:
                continue
            if tokens:
                tokens.append(vocabulary["|"])
                owner.append(-1)
            for c in letters:
                tokens.append(vocabulary[c])
                owner.append(k)
    except Exception as error:  # noqa: BLE001
        say(error=f"the words could not be read ({error})")
        return 2
    result = [[{"start": -1, "end": -1, "score": 0.0, "snapped": False} for _ in line] for line in lines]
    # The path's memory: one byte per frame and state (a 3-minute song of 2000
    # letters needs about 36 MB). Past the bound it is refused, plainly.
    if not path_fits(log_probs.shape[0], len(tokens)):
        say(error="the song and its words are too long to time to the singing")
        return 1
    try:
        if tokens:
            path = viterbi(np, log_probs, np.array(tokens, dtype=np.int64))
            if path is None:
                say(error="the words do not fit in the song (too many words for its length)")
                return 1
            first, last, probs = path
            spans = {}
            for t, k in enumerate(owner):
                if k < 0:
                    continue
                s = spans.setdefault(k, [first[t], last[t], []])
                s[0] = min(s[0], first[t])
                s[1] = max(s[1], last[t])
                s[2].extend(probs[t])
            keys = sorted(spans)
            starts = [spans[k][0] * FRAME_MS for k in keys]
            ends = [(spans[k][1] + 1) * FRAME_MS for k in keys]
            snapped, moved = snap_starts(keys, starts, ends, onsets(np, db))
            total_ms = int(len(audio) * 1000 / rate)
            sung_ends = word_ends(np, db, snapped, ends, total_ms)
            for i, k in enumerate(keys):
                li, wi, _w = flat[k]
                if k in unsure:
                    continue  # placed (it helps place the rest) but given no time: its line is not trusted
                lp = spans[k][2]
                result[li][wi] = {"start": int(snapped[i]), "end": int(sung_ends[i]),
                                  "score": round(float(np.exp(np.mean(lp))) if lp else 0.0, 3),
                                  "ctcStart": int(starts[i]), "snapped": bool(moved[i])}
    except MemoryError:
        say(error="there is not enough memory to time the words to the singing")
        return 1
    except Exception as error:  # noqa: BLE001
        say(error=f"the words could not be timed to the singing ({error})")
        return 1
    tmp = args.out + ".partial"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump({"format": 1, "model": "wav2vec2-base-960h", "frameMs": FRAME_MS,
                   "lines": [{"words": line} for line in result]}, f)
    os.replace(tmp, args.out)
    say(done=True, device=device, seconds=round(time.monotonic() - started, 1), words=len(flat))
    return 0


if __name__ == "__main__":
    sys.exit(main())
