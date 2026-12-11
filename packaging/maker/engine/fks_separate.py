#!/usr/bin/env python3
"""Frankie's Karaoke Studio - Song Maker engine: voice separation (macOS).

Separates the lead vocal from a 44.1 kHz stereo WAV with Demucs (Meta,
MIT licence; default model htdemucs_ft, its vocals specialist) on the Apple
GPU when available, and writes:

    <out>/vocals.wav        the separated vocal
    <out>/instrumental.wav  the original minus that vocal (best measured
                            instrumental quality; see the design document),
                            or with --instrumental stems the model's own
                            instrumental (its other parts added up): the
                            other way to try when the first sounds wrong;
                            ensemble: the original minus the average of
                            Demucs's and Mel-Band RoFormer's voices;
                            roformer: the original minus RoFormer's voice
                            alone (vocals.wav is Demucs's in every way, so
                            the words are timed the same whichever is chosen)

Neither is ever clipped: a part that would go past full scale is made
quieter as a whole (reported as "gain").

Progress and the result are JSON lines on stdout:
    {"progress": 0.42}
    {"done": true, "device": "mps", "seconds": 48.1, "instrumental": "difference",
     "gain": {"vocals": 1.0, "instrumental": 0.93}}
    {"error": "plain words"}

    fks_separate.py --mix mix.wav --out <dir> [--model htdemucs_ft] [--device auto|mps|cpu]
                    [--instrumental difference|stems|ensemble|roformer]
                    [--roformer <weights>]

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


def music_from(way, mix, vocals, other=None):
    """The music without the voice: (samples, 2) float arrays. vocals is
    Demucs's voice, other RoFormer's (ensemble and roformer)."""
    if way == "roformer":
        return mix - other[: len(mix)]
    if way == "ensemble":
        return mix - (vocals[: len(mix)] + other[: len(mix)]) / 2
    return mix - vocals[: len(mix)]


def gain_for(data):
    """Quieter as a whole rather than clipped (distorted) where it peaks."""
    peak = float(abs(data).max()) if data.size else 0.0
    return 0.98 / peak if peak > 0.98 else 1.0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mix", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--model", default="htdemucs_ft")
    parser.add_argument("--device", default="auto")
    parser.add_argument("--instrumental", default="difference", choices=["difference", "stems", "ensemble", "roformer"])
    # ensemble: the voice is also found by Mel-Band RoFormer (fks_roformer.py,
    # these weights); the music is the original minus the average of the two
    # voices. roformer: the original minus RoFormer's voice alone (the
    # comparison's "Version 2", 11 Dec 2026). Either way the voice kept (for
    # listening and word timing) is Demucs's.
    parser.add_argument("--roformer", default="")
    args = parser.parse_args()
    if args.instrumental in ("ensemble", "roformer") and not args.roformer:
        say(error="the cleaner music needs the RoFormer weights (--roformer)")
        return 2
    # Of the whole job, Demucs's part (the rest is RoFormer's, about three
    # times as long on the reference Mac).
    share = 0.25 if args.instrumental in ("ensemble", "roformer") else 1.0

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
                    say(progress=round(min(done * share, 0.999), 3))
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
    vocal_index = model.sources.index("vocals")
    # A copy: a view would keep all four stems in memory while RoFormer runs.
    vocals = sources[vocal_index].cpu().numpy().T.copy()
    if args.instrumental == "stems":
        others = [i for i in range(len(model.sources)) if i != vocal_index]
        instrumental = sum(sources[i] for i in others).cpu().numpy().T[: len(mix)]
    elif args.instrumental in ("ensemble", "roformer"):
        del sources, model
        import gc
        gc.collect()
        if device == "mps":
            torch.mps.empty_cache()
        elif device == "cuda":
            torch.cuda.empty_cache()
        try:
            import os
            sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
            import fks_roformer
            roformer = fks_roformer.load(args.roformer, device)
            other = fks_roformer.separate_voice(
                roformer, torch.from_numpy(mix.T.copy()), device,
                progress=lambda f: say(progress=round(min(share + (1 - share) * f, 0.999), 3))).numpy().T
        except Exception as error:  # noqa: BLE001
            say(error=f"the separation failed ({error})")
            return 4
        instrumental = music_from(args.instrumental, mix, vocals, other)
    else:
        instrumental = music_from(args.instrumental, mix, vocals)

    import os
    os.makedirs(args.out, exist_ok=True)
    gains = {}
    for name, data in (("vocals", vocals), ("instrumental", instrumental)):
        gain = gain_for(data)
        gains[name] = round(gain, 4)
        partial = os.path.join(args.out, f"{name}.wav.partial")
        sf.write(partial, np.clip(data * gain, -1.0, 1.0), rate, subtype="PCM_16", format="WAV")
        os.replace(partial, os.path.join(args.out, f"{name}.wav"))
    say(done=True, device=device, model=args.model, seconds=round(time.monotonic() - started, 1),
        instrumental=args.instrumental, gain=gains)
    return 0


if __name__ == "__main__":
    sys.exit(main())
