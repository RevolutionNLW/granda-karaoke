#!/bin/bash
# Installs (or updates) the Karaoke Song Maker engine on a Mac with Apple
# silicon:
#
#   packaging/maker/setup-maker-engine.sh [<engine folder>]
#
# Default folder: ~/Library/Application Support/Granda/FrankiesKaraokeStudio/maker-engine
# (where the program looks for it). Needs: Xcode command line tools (clang,
# git), CMake, and Python 3.12 (python.org or Homebrew); nothing else on the
# system is changed.
#
# Downloads (about 4 GB, over HTTPS only, from the projects' own servers);
# every file is checked against a SHA-256 recorded here or in the lock files
# before it is used:
#   - Python packages: engine/requirements-macos-arm64.lock (ready-built
#     wheels) and engine/demucs.lock (demucs 4.0.1, Meta, MIT; built from
#     its checked source with the checked build tools);
#   - whisper.cpp (MIT): an exact commit, built here with Metal;
#   - models: Demucs htdemucs_ft weights (Meta), Whisper large-v3 q5_0, Silero VAD,
#     and the word timing model (wav2vec 2.0 base fine-tuned on LibriSpeech
#     960 h; Meta, MIT licence; 378 MB, as published for torchaudio), and
#     Kimberley Jensen's Mel-Band RoFormer vocal model (MIT licence; 913 MB,
#     from Hugging Face) for the cleanest music (fks_roformer.py).
#
# Each installation goes into its own folder (versions/<date-time>); only
# when it is complete and working does engine.json switch to it (one
# rename), so an interrupted run never breaks the engine in use. The
# previous version is kept (it may still be in use); older ones are removed. Remove the whole folder to uninstall. Frankie's
# Windows laptop never needs any of this.
set -euo pipefail

ROOT="${1:-$HOME/Library/Application Support/Granda/FrankiesKaraokeStudio/maker-engine}"
HERE="$(cd "$(dirname "$0")" && pwd)"
TORCH_VERSION=2.15.0
DEMUCS_VERSION=4.0.1
# Not the v1.9.6 release itself: with voice detection on, that release gives
# word times without the removed pauses put back (lyrics would be early).
# This later commit maps them back; it is the one measured.
WHISPER_COMMIT=197887742188b0ca0368e350b6815e57a80e1375
WHISPER_MODEL=ggml-large-v3-q5_0.bin
WHISPER_MODEL_SHA256=d75795ecff3f83b5faa89d1900604ad8c780abd5739fae406de19f23ecd98ad1
VAD_MODEL=ggml-silero-v5.1.2.bin
VAD_MODEL_SHA256=29940d98d42b91fbd05ce489f3ecf7c72f0a42f027e4875919a28fb4c04ea2cf
DEMUCS_URL=https://dl.fbaipublicfiles.com/demucs/hybrid_transformer
# Precise word timing (fks_align.py): forced alignment of the typed words to
# the separated voice. MIT licence (wav2vec 2.0, redistributed by torchaudio).
ALIGN_MODEL=wav2vec2_fairseq_base_ls960_asr_ls960.pth
ALIGN_MODEL_SHA256=488fd4f16de84438ffc945334278c1b9fb9b7159a806c1080b16111a958c945d
ALIGN_URL=https://download.pytorch.org/torchaudio/models
# The cleanest music ("ensemble", fks_roformer.py): Mel-Band RoFormer vocals
# by Kimberley Jensen, MIT licence (huggingface.co/KimberleyJSN/melbandroformer).
ROFORMER_MODEL=MelBandRoformer.ckpt
ROFORMER_MODEL_SHA256=87201f4d31afb5bc79993230fc49446918425574db48c01c405e44f365c7559e
ROFORMER_URL=https://huggingface.co/KimberleyJSN/melbandroformer/resolve/main
# htdemucs_ft's four weight files as published by Meta.
DEMUCS_WEIGHTS=(
    "f7e0c4bc-ba3fe64a.th ba3fe64ae8ef66ac9a4857222ce48efbdc5eb3ad375cb79dd13debee5aaa4066"
    "d12395a8-e57c48e6.th e57c48e6b0e38af4f7118d7bd08c49f0a0c0edf7d09143bdd902ea0d237303e6"
    "92cfc3b6-ef3bcb9c.th ef3bcb9c8b40d14ae5d51b6db2587339cc12c6b77c0be151ce6d69002e087bf2"
    "04573f0d-f3cf25b2.th f3cf25b222c4eed7cd49dd8b2c9597d50c18bd154090f7b919cfa5f93cf22c49"
)

fail() { echo "setup-maker-engine: $*" >&2; exit 1; }
say() { echo "== $*"; }
sha256() { shasum -a 256 "$1" | cut -d' ' -f1; }

[[ "$(uname -s)" == Darwin ]] || fail "this engine is for macOS"
[[ "$(uname -m)" == arm64 ]] || fail "this engine is for Apple silicon Macs"
PYTHON="$(command -v python3.12 || true)"
[[ -n "$PYTHON" ]] || fail "Python 3.12 is needed (python.org installer, or: brew install python@3.12)"
command -v cmake >/dev/null || fail "CMake is needed (cmake.org, or: brew install cmake)"
command -v git >/dev/null || fail "git is needed (xcode-select --install)"

# A file from the engine in use, if it checks out (saves downloading again).
CURRENT=""
if [[ -f "$ROOT/engine.json" ]]; then
    CURRENT="$(/usr/bin/sed -n 's/.*"python": "\(versions\/[^/]*\)\/.*/\1/p' "$ROOT/engine.json")"
fi
reuse() {  # relative path, sha256 -> copied into place, or not
    local path="$1" want="$2"
    [[ -n "$CURRENT" && -f "$ROOT/$CURRENT/$path" && "$(sha256 "$ROOT/$CURRENT/$path")" == "$want" ]] || return 1
    mkdir -p "$(dirname "$path")"
    cp "$ROOT/$CURRENT/$path" "$path"
}
download() {  # relative path, url, sha256
    local path="$1" url="$2" want="$3"
    reuse "$path" "$want" && return
    mkdir -p "$(dirname "$path")"
    curl -fsSL --proto '=https' --proto-redir '=https' --retry 5 --retry-all-errors -o "$path.partial" "$url"
    local got
    got="$(sha256 "$path.partial")"
    if [[ "$got" != "$want" ]]; then
        rm -f "$path.partial"
        fail "$(basename "$path") did not download correctly (SHA-256 $got)"
    fi
    mv "$path.partial" "$path"
}

VERSION="versions/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$ROOT/versions"
rm -rf "$ROOT"/versions/*.partial
BUILD="$ROOT/$VERSION.partial"
mkdir -p "$BUILD"
cd "$BUILD"

say "Python environment (exact, hash-checked packages)"
"$PYTHON" -m venv venv
venv/bin/python -m pip install --quiet --disable-pip-version-check --require-hashes --no-deps --only-binary=:all: \
    -r "$HERE/engine/requirements-macos-arm64.lock"
venv/bin/python -m pip install --quiet --disable-pip-version-check --require-hashes --no-deps --no-build-isolation \
    -r "$HERE/engine/demucs.lock"
[[ "$(venv/bin/python -I -c 'import torch; print(torch.__version__)')" == "$TORCH_VERSION" ]] || fail "unexpected PyTorch version"
[[ "$(venv/bin/python -I -c 'import importlib.metadata as m; print(m.version("demucs"))')" == "$DEMUCS_VERSION" ]] || fail "unexpected demucs version"

say "Separation script and weights (checked before they are loaded)"
cp "$HERE/engine/fks_separate.py" fks_separate.py
for entry in "${DEMUCS_WEIGHTS[@]}"; do
    file="${entry%% *}"
    download "torch/hub/checkpoints/$file" "$DEMUCS_URL/$file" "${entry##* }"
done
TORCH_HOME="$BUILD/torch" venv/bin/python -I -c "
import torch
from demucs.pretrained import get_model
get_model('htdemucs_ft')
print('   torch', torch.__version__, '| Apple GPU:', torch.backends.mps.is_available())"

say "Word timing script and model (checked before they are loaded)"
cp "$HERE/engine/fks_align.py" fks_align.py
download "torch/hub/checkpoints/$ALIGN_MODEL" "$ALIGN_URL/$ALIGN_MODEL" "$ALIGN_MODEL_SHA256"
TORCH_HOME="$BUILD/torch" venv/bin/python -I -c "
import torchaudio
torchaudio.pipelines.WAV2VEC2_ASR_BASE_960H.get_model()
print('   word timing model loads')"

say "Cleanest music: RoFormer script and weights (checked before they are loaded)"
cp "$HERE/engine/fks_roformer.py" fks_roformer.py
download "models/$ROFORMER_MODEL" "$ROFORMER_URL/$ROFORMER_MODEL" "$ROFORMER_MODEL_SHA256"
venv/bin/python -I -c "
import sys; sys.path.insert(0, '.')
import fks_roformer
fks_roformer.load('models/$ROFORMER_MODEL', 'cpu')
print('   RoFormer weights load')"

say "whisper.cpp (Metal, commit ${WHISPER_COMMIT:0:7})"
git init --quiet whisper-src
git -C whisper-src fetch --quiet --depth 1 https://github.com/ggml-org/whisper.cpp.git "$WHISPER_COMMIT"
git -C whisper-src checkout --quiet FETCH_HEAD
[[ "$(git -C whisper-src rev-parse HEAD)" == "$WHISPER_COMMIT" ]] || fail "whisper.cpp is not the expected commit"
cmake -S whisper-src -B whisper-src/build -DCMAKE_BUILD_TYPE=Release -DWHISPER_BUILD_TESTS=OFF \
    -DWHISPER_BUILD_EXAMPLES=ON -DBUILD_SHARED_LIBS=OFF >/dev/null
cmake --build whisper-src/build -j"$(sysctl -n hw.ncpu)" --target whisper-cli >/dev/null
mkdir -p whisper/bin
cp whisper-src/build/bin/whisper-cli whisper/bin/whisper-cli
rm -rf whisper-src

say "Whisper models"
download "models/$WHISPER_MODEL" "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/$WHISPER_MODEL" "$WHISPER_MODEL_SHA256"
download "models/$VAD_MODEL" "https://huggingface.co/ggml-org/whisper-vad/resolve/main/$VAD_MODEL" "$VAD_MODEL_SHA256"
whisper/bin/whisper-cli --help >/dev/null 2>&1 || fail "whisper.cpp does not run"

say "Switching to the new engine"
cd "$ROOT"
mv "$VERSION.partial" "$VERSION"
cat > engine.json.partial <<EOF
{
  "format": 1,
  "python": "$VERSION/venv/bin/python",
  "separateScript": "$VERSION/fks_separate.py",
  "separationModel": "htdemucs_ft",
  "alignScript": "$VERSION/fks_align.py",
  "torchHome": "$VERSION/torch",
  "whisperCli": "$VERSION/whisper/bin/whisper-cli",
  "whisperModel": "$VERSION/models/$WHISPER_MODEL",
  "whisperDtw": "large.v3",
  "vadModel": "$VERSION/models/$VAD_MODEL",
  "roformerModel": "$VERSION/models/$ROFORMER_MODEL",
  "musicWays": ["difference", "stems", "ensemble", "roformer"],
  "language": "en"
}
EOF
mv engine.json.partial engine.json
# The engine in use is the one just installed. The one before it is kept
# (a song being made while this ran may still be using it); older ones go.
[[ -n "$CURRENT" ]] || CURRENT="$VERSION"
for old in versions/*; do
    [[ "$old" == "$VERSION" || "$old" == "$CURRENT" ]] || rm -rf "$old"
done
say "The Song Maker engine is ready in: $ROOT"
du -sh "$ROOT" | cut -f1 | sed 's/^/   size: /'
