"""Which service a voice session talks through: the person's own keys, or their account in the website's version.

Studio connects the account and saves its token (src/account.cpp). Here it is only read. first_start.cpp makes the same
choice, to know whether she can talk at all.
"""

import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import re

# The website's installer adds this file (websiteCopy in src/updates.cpp). That version only talks through an account.
WEBSITE_MARK = Path(__file__).resolve().parents[1] / "website-version.txt"
KEYS = {"DEEPSEEK_API_KEY": "deepseek.key", "FISH_API_KEY": "fish.key"}


class Blob(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("data", ctypes.POINTER(ctypes.c_char))]


def account_token(directory):
    """The token, or "" when there is none or another Windows user made it."""
    try:
        kept = (directory / "account.key").read_bytes()
    except OSError:
        return ""
    if not 0 < len(kept) <= 8192:
        return ""
    unprotect = ctypes.WinDLL("crypt32").CryptUnprotectData
    unprotect.argtypes = [ctypes.POINTER(Blob), ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                          wintypes.DWORD, ctypes.POINTER(Blob)]
    free = ctypes.WinDLL("kernel32").LocalFree
    free.argtypes = [ctypes.c_void_p]
    out = Blob()
    never_ask = 1  # CRYPTPROTECT_UI_FORBIDDEN
    buffer = ctypes.create_string_buffer(kept, len(kept))
    if not unprotect(ctypes.byref(Blob(len(kept), buffer)), None, None, None, None, never_ask, ctypes.byref(out)):
        return ""
    try:
        token = ctypes.string_at(out.data, out.size).decode("ascii", "replace")
    finally:
        free(out.data)
    return token if re.fullmatch(r"\w{1,200}", token, re.ASCII) else ""


def own_keys(directory):
    """Both keys by variable name. A missing one is empty."""
    keys = {}
    for variable, name in KEYS.items():
        keys[variable] = os.environ.get(variable, "").strip()
        if not keys[variable] and (directory / name).is_file():
            keys[variable] = (directory / name).read_text(encoding="utf-8-sig").strip()
    return keys


def services(directory):
    """The environment play_lipsync.mjs needs for the service in use: WAIFU_ACCOUNT_TOKEN, or both keys."""
    token = account_token(directory)
    if WEBSITE_MARK.is_file():
        if token:
            return {"WAIFU_ACCOUNT_TOKEN": token}
        raise RuntimeError("She can't talk without your compAInion account. Close compAInion and open it again to sign in.")
    keys = own_keys(directory)
    if all(keys.values()):
        return keys
    raise RuntimeError("She can't talk yet. Add your DeepSeek and Fish Audio keys in Settings "
                       "(or set DEEPSEEK_API_KEY and FISH_API_KEY), then start again.")
