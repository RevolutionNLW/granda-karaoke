#!/usr/bin/env python3
"""Scores word timings against a synthetic song's known timing (see
make_synthetic_song.py and docs/design/v0.2.0-modern-karaoke.md,
acceptance fix 3).

    score_timing.py <truth.json> <name>=<timing> [<name>=<timing> ...]

<timing> is a Song Maker project (.fksproj) or the engine word timer's
result (voice-timing.json); its lines and words must be the song's own.
For each, prints how far word starts are from where they are really sung
(ms): median, mean, 90th percentile and largest error, how many are more
than 100 and 200 ms out, the median signed error (bias: + is late), and
how many words have no time. Reads only the files named.
"""
import json
import statistics
import sys


def starts(path):
    with open(path, encoding="utf-8") as f:
        lines = json.load(f)["lines"]
    out = []
    for line in lines:
        words = []
        for w in line["words"]:
            s = w.get("start") if isinstance(w, dict) else w[0]
            words.append(s if s is not None and s >= 0 else None)
        out.append(words)
    return out


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    with open(sys.argv[1], encoding="utf-8") as f:
        truth = json.load(f)["lines"]
    for spec in sys.argv[2:]:
        name, _, path = spec.partition("=")
        timing = starts(path)
        if len(timing) != len(truth) or any(len(a) != len(b) for a, b in zip(timing, truth)):
            print(f"{name}: not the song's words")
            continue
        errors = []
        untimed = 0
        for true_line, line in zip(truth, timing):
            for (true_start, _), start in zip(true_line, line):
                if start is None:
                    untimed += 1
                else:
                    errors.append(start - true_start)
        if not errors:
            print(f"{name}: no word has a time")
            continue
        size = sorted(abs(e) for e in errors)
        p90 = size[min(len(size) - 1, int(round(0.9 * (len(size) - 1))))]
        print(f"{name:<12} words {len(errors):3d}  untimed {untimed:2d}  median {statistics.median(size):5.0f}  "
              f"mean {statistics.mean(size):5.0f}  p90 {p90:5.0f}  max {size[-1]:5.0f}  "
              f">100 ms {sum(e > 100 for e in size):3d}  >200 ms {sum(e > 200 for e in size):3d}  "
              f"bias {statistics.median(errors):+5.0f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
