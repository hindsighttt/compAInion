"""What the user copied, read from the macOS pasteboard for clipboard_tools.py."""

import AppKit
import numpy as np
import Quartz

from mac_screen import image_pixels

# What password managers put next to a secret (nspasteboard.org): not for anyone but the app it is pasted into.
PRIVATE_TYPES = {"org.nspasteboard.ConcealedType", "org.nspasteboard.TransientType", "com.agilebits.onepassword"}
FRIENDLY_TYPES = {"public.utf8-plain-text": "text", "public.utf16-external-plain-text": "text", "public.rtf": "formatted text",
                  "public.html": "HTML", "public.png": "image", "public.tiff": "image", "public.file-url": "files",
                  "com.adobe.pdf": "PDF"}
IMAGE_TYPES = ("public.png", "public.tiff", "public.jpeg", "public.heic", "com.compuserve.gif")


class Pasteboard:
    def __init__(self, board=None):
        self.board = board or AppKit.NSPasteboard.generalPasteboard()
        self.types = [str(name) for name in self.board.types() or ()]

    def private(self):
        return any(name in PRIVATE_TYPES for name in self.types)

    def formats(self):
        # Every type is there twice, once under its old name.
        names = [FRIENDLY_TYPES.get(name, name) for name in self.types if name.count(".") > 0 and not name.startswith("dyn.")]
        return list(dict.fromkeys(names))[:12]

    def paths(self):
        found = self.board.readObjectsForClasses_options_(
            [AppKit.NSURL], {AppKit.NSPasteboardURLReadingFileURLsOnlyKey: True}) or ()
        return [str(url.path()) for url in found if url.path()]

    def image(self):
        """The copied picture as RGB over white, or None."""
        for name in IMAGE_TYPES:
            if name not in self.types or (data := self.board.dataForType_(name)) is None:
                continue
            source = Quartz.CGImageSourceCreateWithData(data, None)
            image = Quartz.CGImageSourceCreateImageAtIndex(source, 0, None) if source else None
            if image is None:
                raise ValueError("This copied image uses a format that isn't supported")
            pixels = image_pixels(image)
            # Premultiplied, so what is missing is the white behind it.
            return np.minimum(pixels[:, :, :3].astype(np.uint16) + 255 - pixels[:, :, 3:], 255).astype(np.uint8)
        return None

    def text(self):
        return str(self.board.stringForType_(AppKit.NSPasteboardTypeString) or "")
