#!/bin/bash
# Installs the Karaoke Song Maker engine on a Mac (Apple silicon), once:
#
#   packaging/maker/setup-maker-engine.sh [<engine folder>]
#
# Default folder: ~/Library/Application Support/Granda/FrankiesKaraokeStudio/maker-engine
# (where the program looks for it). Needs: Xcode command line tools (clang,
# git), CMake, and Python 3.12 (python.org or Homebrew); nothing else on the
# system is changed.
#
# Downloads (about 3 GB, over HTTPS from the projects' own servers); every
# file is checked against a SHA-256 recorded here or in the lock file:
#   - Python packages (engine/requirements-macos-arm64.lock, --require-hashes):
#     PyTorch, demucs 4.0.1 (Meta, MIT) and helpers, in a private environment;
#   - whisper.cpp v1.9.6 (MIT; the release commit is checked), built here with Metal;
#   - models: Demucs htdemucs_ft (Meta), Whisper large-v3 q5_0, Silero VAD.
# The engine is built in "<folder>.partial" and replaces an existing one only
# when complete (checked parts of the old one are reused). Remove the folder
# to uninstall. Frankie's Windows laptop never needs any of this.
set -euo pipefail

FINAL="${1:-$HOME/Library/Application Support/Granda/FrankiesKaraokeStudio/maker-engine}"
HERE="$(cd "$(dirname "$0")" && pwd)"
TORCH_VERSION=2.15.0
DEMUCS_VERSION=4.0.1
WHISPER_TAG=v1.9.6
WHISPER_COMMIT=96ec4d9823e9d0211944172da35f9f29134af990
WHISPER_MODEL=ggml-large-v3-q5_0.bin
WHISPER_MODEL_SHA256=d75795ecff3f83b5faa89d1900604ad8c780abd5739fae406de19f23ecd98ad1
VAD_MODEL=ggml-silero-v5.1.2.bin
VAD_MODEL_SHA256=29940d98d42b91fbd05ce489f3ecf7c72f0a42f027e4875919a28fb4c04ea2cf
# htdemucs_ft's four weight files as published by Meta (torch hub checkpoints).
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

ENGINE="$FINAL.partial"
rm -rf "$ENGINE"
mkdir -p "$ENGINE"
cd "$ENGINE"

say "Python environment (exact, hash-checked packages)"
"$PYTHON" -m venv venv
# demucs, openunmix and torchaudio are locked without their older version
# pins (only separation is used; nothing is saved through torchaudio).
venv/bin/python -m pip install --quiet --require-hashes --no-deps \
    -r "$HERE/engine/requirements-macos-arm64.lock"
venv/bin/python -I -c "import torch, demucs.pretrained, demucs.apply, soundfile; print('   torch', torch.__version__, '| Apple GPU:', torch.backends.mps.is_available())"
[[ "$(venv/bin/python -I -c 'import torch; print(torch.__version__)')" == "$TORCH_VERSION" ]] || fail "unexpected PyTorch version"
[[ "$(venv/bin/python -I -c 'import importlib.metadata as m; print(m.version("demucs"))')" == "$DEMUCS_VERSION" ]] || fail "unexpected demucs version"

say "Separation script and model"
cp "$HERE/engine/fks_separate.py" fks_separate.py
mkdir -p torch/hub/checkpoints
for entry in "${DEMUCS_WEIGHTS[@]}"; do
    file="${entry%% *}"
    want="${entry##* }"
    old="$FINAL/torch/hub/checkpoints/$file"
    if [[ -f "$old" && "$(sha256 "$old")" == "$want" ]]; then
        cp "$old" "torch/hub/checkpoints/$file"
    fi
done
TORCH_HOME="$ENGINE/torch" venv/bin/python -I -c "from demucs.pretrained import get_model; get_model('htdemucs_ft')"
for entry in "${DEMUCS_WEIGHTS[@]}"; do
    file="${entry%% *}"
    want="${entry##* }"
    [[ -f "torch/hub/checkpoints/$file" && "$(sha256 "torch/hub/checkpoints/$file")" == "$want" ]] \
        || fail "the Demucs weights ($file) did not check out"
done

say "whisper.cpp $WHISPER_TAG (Metal)"
mkdir -p whisper/bin
if [[ -x "$FINAL/whisper/bin/whisper-cli" && -f "$FINAL/whisper/commit" \
      && "$(cat "$FINAL/whisper/commit")" == "$WHISPER_COMMIT" ]]; then
    cp "$FINAL/whisper/bin/whisper-cli" whisper/bin/whisper-cli
else
    git clone --quiet --depth 1 --branch "$WHISPER_TAG" https://github.com/ggml-org/whisper.cpp.git whisper-src
    [[ "$(git -C whisper-src rev-parse HEAD)" == "$WHISPER_COMMIT" ]] || fail "whisper.cpp $WHISPER_TAG is not the expected commit"
    cmake -S whisper-src -B whisper-src/build -DCMAKE_BUILD_TYPE=Release -DWHISPER_BUILD_TESTS=OFF \
        -DWHISPER_BUILD_EXAMPLES=ON -DBUILD_SHARED_LIBS=OFF >/dev/null
    cmake --build whisper-src/build -j"$(sysctl -n hw.ncpu)" --target whisper-cli >/dev/null
    cp whisper-src/build/bin/whisper-cli whisper/bin/whisper-cli
    rm -rf whisper-src
fi
echo "$WHISPER_COMMIT" > whisper/commit

download() {  # name url sha256 (a checked copy in the previous engine is reused)
    local name="$1" url="$2" want="$3"
    mkdir -p models
    if [[ -f "$FINAL/models/$name" && "$(sha256 "$FINAL/models/$name")" == "$want" ]]; then
        cp "$FINAL/models/$name" "models/$name"
        return
    fi
    curl -fsSL --proto '=https' --proto-redir '=https' --retry 5 --retry-all-errors -o "models/$name.partial" "$url"
    local got
    got="$(sha256 "models/$name.partial")"
    if [[ "$got" != "$want" ]]; then
        rm -f "models/$name.partial"
        fail "$name did not download correctly (SHA-256 $got)"
    fi
    mv "models/$name.partial" "models/$name"
}
say "Whisper model"
download "$WHISPER_MODEL" "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/$WHISPER_MODEL" "$WHISPER_MODEL_SHA256"
download "$VAD_MODEL" "https://huggingface.co/ggml-org/whisper-vad/resolve/main/$VAD_MODEL" "$VAD_MODEL_SHA256"

say "Settings"
cat > engine.json <<EOF
{
  "format": 1,
  "python": "venv/bin/python",
  "separateScript": "fks_separate.py",
  "separationModel": "htdemucs_ft",
  "torchHome": "torch",
  "whisperCli": "whisper/bin/whisper-cli",
  "whisperModel": "models/$WHISPER_MODEL",
  "whisperDtw": "large.v3",
  "vadModel": "models/$VAD_MODEL",
  "language": "en"
}
EOF

# The complete engine replaces the old one. (A Python environment cannot be
# moved, so it is made again in its final place - from the local package
# cache, which pip has just filled.)
cd /
rm -rf "$FINAL.old"
[[ -e "$FINAL" ]] && mv "$FINAL" "$FINAL.old"
mv "$ENGINE" "$FINAL"
rm -rf "$FINAL/venv"
"$PYTHON" -m venv "$FINAL/venv"
"$FINAL/venv/bin/python" -m pip install --quiet --require-hashes --no-deps \
    -r "$HERE/engine/requirements-macos-arm64.lock" \
    || { rm -rf "$FINAL"; [[ -e "$FINAL.old" ]] && mv "$FINAL.old" "$FINAL"; fail "the Python environment could not be finished"; }
"$FINAL/venv/bin/python" -I -c "import torch, demucs.pretrained, demucs.apply, soundfile" \
    || { rm -rf "$FINAL"; [[ -e "$FINAL.old" ]] && mv "$FINAL.old" "$FINAL"; fail "the Python environment does not work"; }
rm -rf "$FINAL.old"
say "The Song Maker engine is ready in: $FINAL"
du -sh "$FINAL" | cut -f1 | sed 's/^/   size: /'
