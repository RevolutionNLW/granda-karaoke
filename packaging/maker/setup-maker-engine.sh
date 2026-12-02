#!/bin/bash
# Installs the Karaoke Song Maker engine on a Mac (Apple silicon), once:
#
#   packaging/maker/setup-maker-engine.sh [<engine folder>]
#
# Default folder: ~/Library/Application Support/Granda/FrankiesKaraokeStudio/maker-engine
# (where the program looks for it). Needs: Xcode command line tools (clang,
# git), CMake, and Python 3.12 (python.org or Homebrew) - nothing else on the
# system is changed. Downloads (about 3 GB, from the projects' own servers):
#   - Python packages: PyTorch, demucs 4.0.1 (Meta, MIT) and helpers, into a
#     private virtual environment;
#   - whisper.cpp v1.9.6 (MIT), built here with Metal;
#   - models: Demucs htdemucs_ft (Meta; verified by its own checksum),
#     Whisper large-v3 q5_0 and Silero VAD (SHA-1 checked below).
# Re-running it repairs or completes an installation. Remove the folder to
# uninstall. Frankie's Windows laptop never needs any of this.
set -euo pipefail

ENGINE="${1:-$HOME/Library/Application Support/Granda/FrankiesKaraokeStudio/maker-engine}"
HERE="$(cd "$(dirname "$0")" && pwd)"
TORCH_VERSION=2.15.0
DEMUCS_VERSION=4.0.1
WHISPER_TAG=v1.9.6
WHISPER_COMMIT=96ec4d9823e9d0211944172da35f9f29134af990
WHISPER_MODEL=ggml-large-v3-q5_0.bin
WHISPER_MODEL_SHA1=e6e2ed78495d403bef4b7cff42ef4aaadcfea8de
VAD_MODEL=ggml-silero-v5.1.2.bin
VAD_MODEL_SHA1=a372f48dcf0bd9e4330eef2802bc46e061c19634

fail() { echo "setup-maker-engine: $*" >&2; exit 1; }
say() { echo "== $*"; }

[[ "$(uname -s)" == Darwin ]] || fail "this engine is for macOS"
[[ "$(uname -m)" == arm64 ]] || echo "note: not Apple silicon; the GPU will not be used and making songs is slow"
PYTHON="$(command -v python3.12 || true)"
[[ -n "$PYTHON" ]] || fail "Python 3.12 is needed (python.org installer, or: brew install python@3.12)"
command -v cmake >/dev/null || fail "CMake is needed (cmake.org, or: brew install cmake)"
command -v git >/dev/null || fail "git is needed (xcode-select --install)"

mkdir -p "$ENGINE"
cd "$ENGINE"

say "Python environment"
[[ -x venv/bin/python ]] || "$PYTHON" -m venv venv
venv/bin/python -m pip install --quiet --upgrade pip
venv/bin/python -m pip install --quiet "torch==$TORCH_VERSION" numpy soundfile tqdm einops julius pyyaml
# demucs itself without its own (older) dependency pins: only separation is used.
venv/bin/python -m pip install --quiet --no-deps "demucs==$DEMUCS_VERSION"
venv/bin/python -I -c "import torch, demucs.pretrained, demucs.apply, soundfile; print('torch', torch.__version__, 'mps', torch.backends.mps.is_available())"

say "Separation script and model"
cp "$HERE/engine/fks_separate.py" fks_separate.py
TORCH_HOME="$ENGINE/torch" venv/bin/python -I -c "from demucs.pretrained import get_model; get_model('htdemucs_ft')"

say "whisper.cpp $WHISPER_TAG (Metal)"
if [[ ! -x whisper/bin/whisper-cli ]]; then
    rm -rf whisper-src
    git clone --quiet --depth 1 --branch "$WHISPER_TAG" https://github.com/ggml-org/whisper.cpp.git whisper-src
    [[ "$(git -C whisper-src rev-parse HEAD)" == "$WHISPER_COMMIT" ]] || fail "whisper.cpp $WHISPER_TAG is not the expected commit"
    cmake -S whisper-src -B whisper-src/build -DCMAKE_BUILD_TYPE=Release -DWHISPER_BUILD_TESTS=OFF \
        -DWHISPER_BUILD_EXAMPLES=ON -DBUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_PREFIX="$ENGINE/whisper" >/dev/null
    cmake --build whisper-src/build -j"$(sysctl -n hw.ncpu)" --target whisper-cli >/dev/null
    mkdir -p whisper/bin
    cp whisper-src/build/bin/whisper-cli whisper/bin/whisper-cli
    rm -rf whisper-src
fi

download() {  # name url sha1 (empty sha1: report it)
    local name="$1" url="$2" sha1="$3"
    if [[ -f "models/$name" ]] && [[ -z "$sha1" || "$(shasum -a 1 "models/$name" | cut -d' ' -f1)" == "$sha1" ]]; then
        return
    fi
    mkdir -p models
    curl -fL --retry 5 --retry-all-errors -o "models/$name.partial" "$url"
    local got
    got="$(shasum -a 1 "models/$name.partial" | cut -d' ' -f1)"
    if [[ -n "$sha1" && "$got" != "$sha1" ]]; then
        rm -f "models/$name.partial"
        fail "$name did not download correctly (SHA-1 $got)"
    fi
    mv "models/$name.partial" "models/$name"
}
say "Whisper model"
download "$WHISPER_MODEL" "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/$WHISPER_MODEL" "$WHISPER_MODEL_SHA1"
download "$VAD_MODEL" "https://huggingface.co/ggml-org/whisper-vad/resolve/main/$VAD_MODEL" "$VAD_MODEL_SHA1"

say "Settings"
cat > engine.json.partial <<EOF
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
mv engine.json.partial engine.json
say "The Song Maker engine is ready in: $ENGINE"
du -sh "$ENGINE" | cut -f1 | sed 's/^/   size: /'
