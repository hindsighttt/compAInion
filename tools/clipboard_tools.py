"""Read what the user copied: text, an image, or files from Explorer or Finder. Local only; nothing is sent from here."""

import ctypes
from ctypes import wintypes
from pathlib import Path
import sys
import time

import numpy as np

from screen_tools import encode_png, shrink

TEXT_LIMIT = 12000
PREVIEW_LIMIT = 2000
PREVIEW_FILES = 3
PREVIEW_BYTES = 64 * 1024
FILE_LIMIT = 50


def read_files(paths, count):
    """What there is to say about copied files. Only the first of them are given; count is how many there are."""
    files, previews = [], 0
    for path in paths[:FILE_LIMIT]:
        path = Path(path)
        entry = {"name": path.name, "folder": path.parent.name}
        try:
            if path.is_dir():
                entry["kind"] = "folder"
            else:
                entry["size_bytes"] = path.stat().st_size
                # A short look inside small text files, so she can say what they are.
                if previews < PREVIEW_FILES and entry["size_bytes"] <= PREVIEW_BYTES:
                    raw = path.read_bytes()
                    if b"\x00" not in raw:
                        entry["preview"] = raw.decode("utf-8", errors="replace")[:PREVIEW_LIMIT]
                        previews += 1
        except OSError:
            entry["unreadable"] = True
        files.append(entry)
    result = {"kind": "files", "count": count, "files": files}
    if count > FILE_LIMIT:
        result["note"] = f"Only the first {FILE_LIMIT} of {count} are listed."
    return result


def copied_text(text):
    result = {"kind": "text", "characters": len(text), "text": text[:TEXT_LIMIT]}
    if len(text) > TEXT_LIMIT:
        result["note"] = f"Only the first {TEXT_LIMIT} of {len(text)} characters are included."
    return result


if sys.platform == "darwin":
    from mac_clipboard import Pasteboard

    def read_clipboard(board=None):
        """What is on the clipboard. Images come back as PNG bytes under "png"."""
        copied = Pasteboard(board)
        if copied.private():
            # A password manager asks that nobody but the app it is pasted into reads this.
            return {"kind": "other", "formats": ["private"], "note": "Something private is copied, such as a password, so it wasn't read."}
        if paths := copied.paths():
            return read_files(paths, len(paths))
        image = copied.image()
        if image is not None:
            rgb, _ = shrink(image)
            result = {"kind": "image", "size": [int(rgb.shape[1]), int(rgb.shape[0])], "png": encode_png(rgb)}
            # Some apps copy an image with a caption or alt text too.
            if (text := copied.text()).strip():
                result["text_too"] = text[:PREVIEW_LIMIT]
            return result
        if text := copied.text():
            return copied_text(text)
        if not (formats := copied.formats()):
            return {"kind": "empty"}
        return {"kind": "other", "formats": formats,
                "note": "Something is copied, but it isn't text, an image, or files."}
else:
    user32 = ctypes.windll.user32
    kernel32 = ctypes.windll.kernel32
    shell32 = ctypes.windll.shell32

    user32.GetClipboardData.restype = wintypes.HANDLE
    user32.GetClipboardData.argtypes = [wintypes.UINT]
    user32.EnumClipboardFormats.argtypes = [wintypes.UINT]
    user32.GetClipboardFormatNameW.argtypes = [wintypes.UINT, wintypes.LPWSTR, ctypes.c_int]
    kernel32.GlobalLock.restype = ctypes.c_void_p
    kernel32.GlobalLock.argtypes = [wintypes.HANDLE]
    kernel32.GlobalUnlock.argtypes = [wintypes.HANDLE]
    kernel32.GlobalSize.restype = ctypes.c_size_t
    kernel32.GlobalSize.argtypes = [wintypes.HANDLE]
    shell32.DragQueryFileW.argtypes = [wintypes.HANDLE, wintypes.UINT, wintypes.LPWSTR, wintypes.UINT]

    CF_UNICODETEXT, CF_DIB, CF_HDROP = 13, 8, 15
    STANDARD_FORMATS = {1: "text", 2: "bitmap", 3: "metafile", 7: "OEM text", 8: "image", 13: "text", 14: "metafile",
                        15: "files", 16: "locale", 17: "image"}

    class Clipboard:
        def __enter__(self):
            # Another app may hold the clipboard for a moment while it writes; retry briefly.
            for _ in range(20):
                if user32.OpenClipboard(None):
                    return self
                time.sleep(0.025)
            raise ValueError("The clipboard is busy in another app. Try again in a moment.")

        def __exit__(self, *_):
            user32.CloseClipboard()

    def locked_bytes(handle):
        pointer = kernel32.GlobalLock(handle)
        if not pointer:
            raise ValueError("Could not read the clipboard")
        try:
            return ctypes.string_at(pointer, kernel32.GlobalSize(handle))
        finally:
            kernel32.GlobalUnlock(handle)

    def format_names():
        names, current = [], 0
        while current := user32.EnumClipboardFormats(current):
            if current in STANDARD_FORMATS:
                names.append(STANDARD_FORMATS[current])
            else:
                buffer = ctypes.create_unicode_buffer(128)
                if user32.GetClipboardFormatNameW(current, buffer, 128):
                    names.append(buffer.value)
        return list(dict.fromkeys(names))[:12]

    def dib_to_rgb(data):
        """Decode a CF_DIB (BITMAPINFOHEADER + pixels) into an RGB array. Handles 24 and 32 bit images."""
        size, width, height, _planes, bits, compression = (
            int(value) for value in np.frombuffer(data[:20], "<i4,<i4,<i4,<u2,<u2,<u4")[0])
        if bits not in (24, 32) or compression not in (0, 3) or width <= 0 or height == 0:
            raise ValueError(f"This copied image uses a format that isn't supported ({bits} bit)")
        offset = size + (12 if compression == 3 and size == 40 else 0)  # BI_BITFIELDS masks follow a basic header
        stride = (width * bits // 8 + 3) & ~3
        rows = abs(height)
        pixels = np.frombuffer(data, np.uint8, stride * rows, offset).reshape(rows, stride)[:, :width * bits // 8]
        pixels = pixels.reshape(rows, width, bits // 8)
        if height > 0:
            pixels = pixels[::-1]  # Positive height means the rows are stored bottom-up.
        return np.ascontiguousarray(pixels[:, :, 2::-1])  # BGR(A) to RGB

    def dropped_paths(drop):
        count = shell32.DragQueryFileW(drop, 0xFFFFFFFF, None, 0)
        paths = []
        for index in range(min(count, FILE_LIMIT)):
            length = shell32.DragQueryFileW(drop, index, None, 0)
            buffer = ctypes.create_unicode_buffer(length + 1)
            shell32.DragQueryFileW(drop, index, buffer, length + 1)
            paths.append(buffer.value)
        return paths, count

    def read_clipboard():
        """What is on the clipboard. Images come back as PNG bytes under "png"."""
        with Clipboard():
            formats = format_names()
            if user32.IsClipboardFormatAvailable(CF_HDROP):
                handle = user32.GetClipboardData(CF_HDROP)
                if handle:
                    return read_files(*dropped_paths(handle))
            if user32.IsClipboardFormatAvailable(CF_DIB):
                handle = user32.GetClipboardData(CF_DIB)
                if handle:
                    rgb, _ = shrink(dib_to_rgb(locked_bytes(handle)))
                    result = {"kind": "image", "size": [int(rgb.shape[1]), int(rgb.shape[0])], "png": encode_png(rgb)}
                    # Some apps copy an image with a caption or alt text too.
                    if user32.IsClipboardFormatAvailable(CF_UNICODETEXT):
                        text = clipboard_text()
                        if text.strip():
                            result["text_too"] = text[:PREVIEW_LIMIT]
                    return result
            if user32.IsClipboardFormatAvailable(CF_UNICODETEXT):
                text = clipboard_text()
                return copied_text(text)
            if not formats:
                return {"kind": "empty"}
            return {"kind": "other", "formats": formats,
                    "note": "Something is copied, but it isn't text, an image, or files."}

    def clipboard_text():
        handle = user32.GetClipboardData(CF_UNICODETEXT)
        if not handle:
            return ""
        return locked_bytes(handle).decode("utf-16-le", errors="replace").split("\x00", 1)[0]
