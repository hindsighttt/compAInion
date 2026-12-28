"""What several of the voice chat's programs share: replacing files, where things are, and the default character."""

import json
import os
from pathlib import Path
import sys
from time import sleep

PROJECT = Path(__file__).resolve().parents[1]
# Who the app comes with: her name, voice, model and looks. Studio is built with the same file.
DEFAULT_CHARACTER = json.loads((Path(__file__).parent / "default-character.json").read_text(encoding="utf-8"))
# Also finds the dialog's window, to close it once the phone has answered.
APPROVAL_TITLE = "compAInion — Approve desktop action"


def replace_file(path, content, *, attempts=1, delay=0.005):
    """Write next to the file, then swap it in, so nobody reads half a file.

    Windows can't swap a file that another program has open. Give attempts when one reads it often."""
    path = Path(path)
    staging = path.with_name(f"{path.name}.{os.getpid()}.tmp")
    if isinstance(content, bytes):
        staging.write_bytes(content)
    else:
        staging.write_text(content, encoding="utf-8")
    for left in reversed(range(attempts)):
        try:
            staging.replace(path)
            return
        except PermissionError:
            if not left:
                raise
            sleep(delay)


def app_data():
    """Where this user's apps keep their files, or None when that isn't known. LOCALAPPDATA also moves it on a Mac, for tests."""
    local = os.environ.get("LOCALAPPDATA")
    if not local and sys.platform == "darwin":
        return str(Path.home() / "Library" / "Application Support")
    return local


def character_directory():
    """The folder with everyone's saved characters, as main.cpp finds it."""
    custom = os.environ.get("WAIFU_CHARACTER_DIRECTORY")
    local = app_data()
    return (Path(custom).resolve() if custom else Path(local) / "WaifuAI" / "characters"
            if local else PROJECT / "build" / "Release" / "characters")
