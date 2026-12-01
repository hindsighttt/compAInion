@echo off
setlocal
cd /d "%~dp0"
if not exist "build\stt-venv\Scripts\python.exe" (
    echo WaifuAI voice setup is missing. See the speech-to-text setup in README.md.
    pause
    exit /b 1
)
"build\stt-venv\Scripts\python.exe" "tools\voice_chat.py" --choose-character
if errorlevel 1 (
    pause
    exit /b 1
)
