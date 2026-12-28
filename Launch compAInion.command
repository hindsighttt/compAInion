#!/bin/zsh
# Choose a character before opening Studio, like Launch compAInion.cmd on Windows.
cd "$(dirname "$0")" || exit 1
if [[ ! -x build/stt-venv/bin/python ]]; then
    echo "compAInion voice chat isn't set up yet. Run Setup.command in this folder first."
    exit 1
fi
exec build/stt-venv/bin/python tools/voice_chat.py --choose-character
