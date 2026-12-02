@echo off
setlocal
cd /d "%~dp0"
if not exist "build\stt-venv\Scripts\python.exe" (
    echo compAInion voice chat isn't set up yet. Run Setup.cmd in this folder first.
    pause
    exit /b 1
)
"build\stt-venv\Scripts\python.exe" "tools\voice_chat.py" --choose-character
if errorlevel 1 (
    pause
    exit /b 1
)
