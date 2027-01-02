#!/bin/bash
# One-time setup for compAInion on a Mac: checks what it needs, builds it, installs local speech-to-text, saves the
# DeepSeek and Fish Audio keys to ignored files, and offers a desktop shortcut. Safe to run again: what is there stays.
#   tools/setup_mac.sh [--engine parakeet|whisper|whisper-base|zipformer|all] [--speech-only] [--skip-build] [--skip-shortcut]
# --speech-only installs speech-to-text and nothing else, as setup_speech_to_text.ps1 does on Windows.
# Made for the bash that comes with macOS, which is version 3.2.
set -u

project=$(cd "$(dirname "$0")/.." && pwd -P)
cd "$project" || exit 1
build="$project/build"
voice="$build/voice-chat"
models="$build/stt-models"
python="$build/stt-venv/bin/python"
engine=parakeet
speech_only=0 skip_build=0 skip_shortcut=0

step() { printf '\n\033[36m== %s\033[0m\n' "$1"; }
fail() { printf '\n\033[31m%s\033[0m\n' "$1" >&2; exit 1; }

while [ $# -gt 0 ]; do
    case "$1" in
        --engine) engine=${2:-}; shift ;;
        --speech-only) speech_only=1 ;;
        --skip-build) skip_build=1 ;;
        --skip-shortcut) skip_shortcut=1 ;;
        *) fail "Unknown option $1. See the top of tools/setup_mac.sh." ;;
    esac
    shift
done
case "$engine" in
    parakeet|whisper|whisper-base|zipformer|all) ;;
    *) fail "Choose parakeet, whisper, whisper-base, zipformer or all after --engine." ;;
esac

[ "$(uname -s)" = Darwin ] || fail "This script is for macOS. On Windows, run Setup.cmd."

# Started from Finder, the shell may not know where Homebrew puts programs.
for folder in "$HOME/.local/bin" /usr/local/bin /opt/homebrew/bin; do
    case ":$PATH:" in *":$folder:"*) ;; *) [ -d "$folder" ] && PATH="$PATH:$folder" ;; esac
done
export PATH

# at_least <version> <major> <minor>
at_least() {
    local major=${1%%.*} rest=${1#*.}
    local minor=${rest%%.*}
    [ "$major" -gt "$2" ] || { [ "$major" -eq "$2" ] && [ "$minor" -ge "$3" ]; }
}
version_of() { "$@" 2>/dev/null | sed -n 's/[^0-9]*\([0-9][0-9]*\.[0-9][0-9]*\).*/\1/p' | head -1; }

if command -v brew >/dev/null; then with_brew() { echo "Run: brew install $1"; }
else with_brew() { echo "Install Homebrew from https://brew.sh, then run: brew install $1"; }; fi

step 'Checking what compAInion needs'
missing=''
need() { missing="$missing
- $1"; }

xcode-select -p >/dev/null 2>&1 && xcrun --find clang++ >/dev/null 2>&1 || need "Apple's command line tools. Run: xcode-select --install"
if [ $speech_only = 0 ] && [ $skip_build = 0 ]; then
    version=$(version_of cmake --version)
    if [ -n "$version" ] && at_least "$version" 3 24; then echo "CMake $version found."; else need "CMake 3.24 or newer. $(with_brew cmake)"; fi
fi
# The python3 that comes with Apple's tools can be older, so look for a newer one beside it.
system_python=''
for candidate in python3 python3.14 python3.13 python3.12 python3.11 python3.10; do
    version=$(version_of "$candidate" --version)
    if [ -n "$version" ] && at_least "$version" 3 10; then system_python=$candidate; break; fi
done
if [ -n "$system_python" ]; then echo "Python $version found."; else need "Python 3.10 or newer. $(with_brew python)"; fi
if [ $speech_only = 0 ]; then
    version=$(version_of node --version)
    if [ -n "$version" ] && at_least "$version" 20 0; then echo "Node.js $version found."; else need "Node.js 20 or newer. $(with_brew node)"; fi
fi
[ -z "$missing" ] || fail "Still needed:$missing

Then run Setup.command again."
command -v ffmpeg >/dev/null || echo "FFmpeg isn't installed. Only voice notes from the phone app and lip-syncing a file need it. $(with_brew ffmpeg)"

step 'Installing local speech-to-text (about 650 MB, first run only)'
# A Python that was updated or removed leaves an environment that no longer starts.
if ! "$python" -c 'import sys; sys.exit(sys.version_info < (3, 10))' 2>/dev/null; then
    "$system_python" -m venv --clear "$build/stt-venv" || fail 'Could not create the speech-to-text Python environment.'
fi
"$python" -m pip install --disable-pip-version-check --quiet -r tools/requirements-runtime.txt Jinja2 ||
    fail 'Could not install the speech-to-text packages. Check your internet connection and run Setup.command again.'
case "$engine" in whisper|whisper-base|all)
    "$python" -m pip install --disable-pip-version-check --quiet 'faster-whisper==1.2.1' || fail 'Could not install Whisper.' ;;
esac
"$python" - "$project" "$models" "$engine" <<'PYTHON' || fail 'Speech-to-text setup failed. Check your internet connection and run Setup.command again.'
from pathlib import Path
import sys
import tarfile

project, models, engine = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
sys.path.insert(0, str(project / "tools"))
from model_setup import RELEASES, VAD, download, ensure_speech_models

WHISPER = {
    "whisper": ("whisper-turbo", "mobiuslabsgmbh/faster-whisper-large-v3-turbo",
                ("config.json", "preprocessor_config.json", "tokenizer.json", "vocabulary.json", "model.bin")),
    "whisper-base": ("whisper-base", "Systran/faster-whisper-base", ("config.json", "tokenizer.json", "vocabulary.txt", "model.bin")),
}
ZIPFORMER = "sherpa-onnx-streaming-zipformer-en-20M-2023-02-17"
ZIPFORMER_FILES = ("tokens.txt", "encoder-epoch-99-avg-1.int8.onnx", "decoder-epoch-99-avg-1.onnx", "joiner-epoch-99-avg-1.int8.onnx")
shown = ""


def progress(message):
    global shown
    if message != shown:
        shown = message
        print(f"\r\033[K{message}", end="", flush=True)


def go():
    models.mkdir(parents=True, exist_ok=True)
    if engine in ("parakeet", "all"):
        ensure_speech_models(models, progress)
    elif engine != "zipformer" and not (models / VAD).is_file():
        download(f"{RELEASES}/{VAD}", models / VAD, "Downloading voice detector", progress, lambda: False)
    for name, (folder, repository, files) in WHISPER.items():
        if engine not in (name, "all"):
            continue
        (models / folder).mkdir(exist_ok=True)
        for file in files:
            path = models / folder / file
            if not path.is_file() or not path.stat().st_size:
                download(f"https://huggingface.co/{repository}/resolve/main/{file}", path, f"Downloading {folder}", progress, lambda: False)
    if engine in ("zipformer", "all") and not all((models / ZIPFORMER / file).is_file() for file in ZIPFORMER_FILES):
        archive = models / f"{ZIPFORMER}.tar.bz2"
        download(f"{RELEASES}/{ZIPFORMER}.tar.bz2", archive, "Downloading Zipformer", progress, lambda: False)
        with tarfile.open(archive, "r:bz2") as bundle:
            bundle.extractall(models, filter="data")
        archive.unlink()


try:
    go()
except (OSError, RuntimeError, tarfile.TarError) as error:
    print(f"\n{error}", file=sys.stderr)
    sys.exit(1)
finally:
    if shown:
        print()
PYTHON
echo 'Speech-to-text is ready.'
[ $speech_only = 0 ] || exit 0

if [ $skip_build = 0 ]; then
    step 'Building compAInion (a few minutes the first time)'
    # Python here is the environment above, which has the Jinja2 that one of the libraries is generated with. A build
    # folder keeps the generator it was made with.
    set -- -S "$project" -B "$build" -DCMAKE_BUILD_TYPE=Release "-DPython_EXECUTABLE=$python"
    if [ ! -f "$build/CMakeCache.txt" ] && command -v ninja >/dev/null; then set -- "$@" -G Ninja; fi
    cmake "$@" || fail 'CMake could not prepare the build. The lines above say why.'
    cmake --build "$build" --config Release --parallel "$(sysctl -n hw.ncpu)" || fail 'The build failed. The lines above say why.'
fi
[ -x "$build/Release/compAInion" ] || fail "Missing $build/Release/compAInion. Run Setup.command again without --skip-build."

step 'API keys'
mkdir -p "$voice" || fail "Could not create $voice."
save_key() { # name, file, environment variable, address
    local path="$voice/$2" value
    if [ -n "$(printenv "$3" | tr -d '[:space:]')" ]; then
        echo "$1: using the $3 environment variable."
        return
    fi
    if [ -s "$path" ] && [ -n "$(tr -d '[:space:]' < "$path")" ]; then
        chmod 600 "$path"
        echo "$1: key already saved."
        return
    fi
    echo "$1 key (get one at $4)"
    # read -s of this bash can still show what is typed, so the terminal itself is told not to.
    if [ -t 0 ]; then
        local terminal
        terminal=$(stty -g) && stty -echo || fail "Could not hide the key while you type it. Add it in Settings, API keys, instead."
        trap 'stty "$terminal"; echo; exit 130' INT TERM HUP
        IFS= read -r -p "Paste your $1 API key: " value
        stty "$terminal"
        trap - INT TERM HUP
    else
        IFS= read -r value
    fi
    echo
    value=$(printf '%s' "$value" | tr -d '[:space:]')
    [ -n "$value" ] || fail "No $1 key entered. Run Setup.command again when you have one, or add it in Settings, API keys."
    (umask 077 && printf '%s' "$value" > "$path") && chmod 600 "$path" || fail "Could not save $path."
    echo "$1: saved to build/voice-chat/$2 (never shared or committed)."
}
save_key DeepSeek deepseek.key DEEPSEEK_API_KEY https://platform.deepseek.com/api_keys
save_key 'Fish Audio' fish.key FISH_API_KEY https://fish.audio/app/api-keys/

app="$build/Release/compAInion.app"
shortcut="$HOME/Desktop/compAInion.app"
if [ $skip_shortcut = 0 ] && [ -d "$app" ] && [ ! -e "$shortcut" ] && [ ! -L "$shortcut" ]; then
    step 'Desktop shortcut'
    read -r -p 'Add a compAInion shortcut to your desktop? [Y/n] ' answer
    case "$answer" in
        [nN]*) ;;
        *) ln -s "$app" "$shortcut" && echo 'Shortcut added.' ;;
    esac
fi

step 'Done'
echo 'Start compAInion by double-clicking build/Release/compAInion.app (or the desktop shortcut).'
echo 'Use "Launch compAInion.command" to pick a character first.'
echo 'macOS asks for the microphone the first time she listens. README.md lists the other permissions.'
