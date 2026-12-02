#!/usr/bin/env python3
"""Frankie's Karaoke Studio - Song Maker engine: voice separation (macOS).

Separates the lead vocal from a 44.1 kHz stereo WAV with Demucs (Meta,
MIT licence; default model htdemucs_ft, its vocals specialist) on the Apple
GPU when available, and writes:

    <out>/vocals.wav        the separated vocal
    <out>/instrumental.wav  the original minus that vocal (best measured
                            instrumental quality; see the design document)

Progress and the result are JSON lines on stdout:
    {"progress": 0.42}
    {"done": true, "device": "mps", "seconds": 48.1}
    {"error": "plain words"}

    fks_separate.py --mix mix.wav --out <dir> [--model htdemucs_ft] [--device auto|mps|cpu]

Only the given files are read and written. Model weights come from the
demucs package's own verified download (Meta's server, checksummed) into
TORCH_HOME.
"""
import argparse
import json
import sys
import time


def say(**fields):
    print(json.dumps(fields), flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mix", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--model", default="htdemucs_ft")
    parser.add_argument("--device", default="auto")
    args = parser.parse_args()

    started = time.monotonic()
    try:
        import numpy as np
        import soundfile as sf
        import torch
        import tqdm
        import demucs.apply
        from demucs.pretrained import get_model
    except Exception as error:  # noqa: BLE001 - reported to the program
        say(error=f"the separation engine is not installed correctly ({error})")
        return 2

    device = args.device
    if device == "auto":
        device = "mps" if torch.backends.mps.is_available() else "cpu"

    # Progress: demucs reports through tqdm; each model of a bag runs in turn.
    model = get_model(args.model)
    models = len(getattr(model, "models", [model]))
    state = {"model": 0}

    class Progress(tqdm.tqdm):
        def __init__(self, *a, **k):
            k["disable"] = True
            super().__init__(*a, **k)
            self._seen = 0
            self._total = k.get("total") or (len(a[0]) if a and hasattr(a[0], "__len__") else 0)

        def __iter__(self):
            for item in super().__iter__():
                yield item
                self._seen += 1
                if self._total:
                    done = (state["model"] + self._seen / self._total) / models
                    say(progress=round(min(done, 0.999), 3))
            state["model"] += 1

    demucs.apply.tqdm.tqdm = Progress

    try:
        mix, rate = sf.read(args.mix, dtype="float32", always_2d=True)
    except Exception as error:  # noqa: BLE001
        say(error=f"the music could not be read ({error})")
        return 3
    if rate != model.samplerate or mix.shape[1] != 2:
        say(error=f"expected a {model.samplerate} Hz stereo WAV, got {rate} Hz with {mix.shape[1]} channel(s)")
        return 3

    wav = torch.from_numpy(mix.T.copy())
    ref = wav.mean(0)
    mean, std = ref.mean(), ref.std() + 1e-8
    try:
        with torch.no_grad():
            sources = demucs.apply.apply_model(model, ((wav - mean) / std)[None], device=device,
                                               shifts=1, split=True, overlap=0.25, progress=True)[0]
    except Exception as error:  # noqa: BLE001
        say(error=f"the separation failed ({error})")
        return 4
    sources = sources * std + mean
    vocals = sources[model.sources.index("vocals")].cpu().numpy().T
    instrumental = mix - vocals[: len(mix)]

    import os
    os.makedirs(args.out, exist_ok=True)
    for name, data in (("vocals", vocals), ("instrumental", instrumental)):
        partial = os.path.join(args.out, f"{name}.wav.partial")
        sf.write(partial, np.clip(data, -1.0, 1.0), rate, subtype="PCM_16", format="WAV")
        os.replace(partial, os.path.join(args.out, f"{name}.wav"))
    say(done=True, device=device, model=args.model, seconds=round(time.monotonic() - started, 1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
