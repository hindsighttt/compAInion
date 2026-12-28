"""Her click-through marker on macOS, with the look and timing of agent_cursor.py.

Windows can only be drawn from a program's main thread here, and the voice session's is busy. So this file is also a
small program of its own that owns the marker's window. AgentCursor starts it and sends it one line per request.
"""

import json
from pathlib import Path
import subprocess
import sys
import threading
import time


class AgentCursor:
    """Send marker updates to the program that shows them."""

    def __init__(self):
        # Windows can hide the marker from every capture. macOS can't, so whoever takes a screenshot hides it first.
        self.excluded_from_capture = False
        self.lock = threading.Lock()
        self.waiting = {}
        self.number = 0
        self.closed = False
        self.ready = threading.Event()
        self.child = subprocess.Popen([sys.executable, str(Path(__file__).resolve())], stdin=subprocess.PIPE,
                                      stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, encoding="utf-8")
        from mac_screen import OWN_PIDS
        OWN_PIDS.add(self.child.pid)
        threading.Thread(target=self.read, name="agent-cursor", daemon=True).start()
        self.ready.wait(5)

    def read(self):
        for line in self.child.stdout:
            answer = json.loads(line)
            if answer.get("ready"):
                self.ready.set()
                continue
            with self.lock:
                waiting = self.waiting.pop(answer["id"], None)
            if waiting:
                waiting.append(answer["shown"])
                waiting[0].set()
        with self.lock:
            self.closed = True
            waiting, self.waiting = list(self.waiting.values()), {}
        for result in waiting:
            result.append(False)
            result[0].set()
        self.child.wait()

    def move(self, x, y, _label=""):
        from agent_cursor import BACKGROUND_SIZE
        left, top = x - BACKGROUND_SIZE // 2, y - BACKGROUND_SIZE // 2
        self.submit((left, top, left + BACKGROUND_SIZE, top + BACKGROUND_SIZE), point=False, wait=False)

    def highlight(self, box):
        return self.submit(box, point=True, wait=True)

    def hide(self):
        hidden = self.submit(None, point=False, wait=True)
        # What asks for this takes a screenshot next, and the window leaves the screen a moment after the program says so.
        from mac_screen import window_list
        deadline = time.monotonic() + 0.3
        while any(info["kCGWindowOwnerPID"] == self.child.pid for info in window_list()) and time.monotonic() < deadline:
            time.sleep(0.01)
        return hidden

    def submit(self, box, point, wait):
        result = [threading.Event()]
        with self.lock:
            if self.closed or not self.ready.is_set():
                return False
            self.number += 1
            number = self.number
            if wait:
                self.waiting[number] = result
            try:
                self.child.stdin.write(json.dumps({"id": number, "box": box and [int(value) for value in box], "point": point}) + "\n")
                self.child.stdin.flush()
            except OSError:
                self.waiting.pop(number, None)
                return False
        if not wait:
            return True
        if not result[0].wait(1):
            with self.lock:
                self.waiting.pop(number, None)
            return False
        return result[1]

    def close(self):
        """The program ends when nobody can write to it any more."""
        try:
            self.child.stdin.close()
        except OSError:
            pass


# ----- The program that owns the window ----------------------------------------------------------------
def main():
    import AppKit
    import numpy as np
    import objc
    import Quartz
    from Foundation import NSObject, NSTimer
    from PyObjCTools import AppHelper

    from agent_cursor import BACKGROUND_SIZE, LINGER_SECONDS, POINT_SECONDS, MarkerSurface
    from mac_screen import POINTER_TITLE, screen_scale

    app = AppKit.NSApplication.sharedApplication()
    app.setActivationPolicy_(AppKit.NSApplicationActivationPolicyAccessory)  # No Dock icon and no menu bar.
    colors = Quartz.CGColorSpaceCreateWithName(Quartz.kCGColorSpaceSRGB)
    style = AppKit.NSWindowStyleMaskBorderless | AppKit.NSWindowStyleMaskNonactivatingPanel
    panel = AppKit.NSPanel.alloc().initWithContentRect_styleMask_backing_defer_(
        AppKit.NSMakeRect(0, 0, 1, 1), style, AppKit.NSBackingStoreBuffered, False)
    panel.setTitle_(POINTER_TITLE)
    panel.setOpaque_(False)
    panel.setBackgroundColor_(AppKit.NSColor.clearColor())
    panel.setHasShadow_(False)
    panel.setIgnoresMouseEvents_(True)
    panel.setHidesOnDeactivate_(False)
    panel.setReleasedWhenClosed_(False)
    panel.setAnimationBehavior_(AppKit.NSWindowAnimationBehaviorNone)
    panel.setSharingType_(AppKit.NSWindowSharingNone)
    panel.setLevel_(AppKit.NSScreenSaverWindowLevel)  # Also over menus, which she may be pointing at.
    panel.setCollectionBehavior_(AppKit.NSWindowCollectionBehaviorCanJoinAllSpaces
                                 | AppKit.NSWindowCollectionBehaviorFullScreenAuxiliary
                                 | AppKit.NSWindowCollectionBehaviorStationary
                                 | AppKit.NSWindowCollectionBehaviorIgnoresCycle)
    panel.contentView().setWantsLayer_(True)

    class Surface(MarkerSurface):
        def allocate(self, width, height):
            self.pixels = np.zeros((width * height, 4), np.uint8)

        def present(self, window, opacity):
            width, height = self.size.cx, self.size.cy
            data = Quartz.CGDataProviderCreateWithCFData(self.pixels.tobytes())
            image = Quartz.CGImageCreate(width, height, 8, 32, width * 4, colors,
                                         Quartz.kCGImageAlphaPremultipliedFirst | Quartz.kCGBitmapByteOrder32Little,
                                         data, None, False, Quartz.kCGRenderingIntentDefault)
            if image is None:
                return False
            Quartz.CATransaction.begin()
            Quartz.CATransaction.setDisableActions_(True)
            window.contentView().layer().setContents_(image)
            Quartz.CATransaction.commit()
            window.setAlphaValue_(opacity / 255)
            return True

        def close(self):
            pass

    class Marker(NSObject):
        def init(self):
            self = objc.super(Marker, self).init()
            self.surface = self.timer = None
            self.started = self.expires = 0.0
            return self

        def hide(self):
            if self.timer:
                self.timer.invalidate()
            self.surface = self.timer = None
            if panel.isVisible():
                panel.orderOut_(None)
                Quartz.CATransaction.flush()
            return True

        def show_point_(self, box, point):
            self.hide()
            left, top, right, bottom = box
            scale = screen_scale()
            if not point:  # Its size is in pixels whatever the display's scale, so it is drawn in points here.
                left, top, right, bottom = (value // scale for value in box)
                left, top = left + (right - left - BACKGROUND_SIZE) // 2, top + (bottom - top - BACKGROUND_SIZE) // 2
                right, bottom, scale = left + BACKGROUND_SIZE, top + BACKGROUND_SIZE, 1
            try:
                self.surface = Surface(left, top, right - left, bottom - top, point, scale)
            except (OSError, MemoryError, ValueError):
                return False
            position, size = self.surface.position, self.surface.size
            # AppKit counts points upwards from the bottom of the main screen.
            above = AppKit.NSScreen.screens()[0].frame().size.height
            panel.setFrame_display_(AppKit.NSMakeRect(position.x / scale, above - (position.y + size.cy) / scale,
                                                      size.cx / scale, size.cy / scale), False)
            self.started = time.monotonic()
            self.expires = self.started + (POINT_SECONDS if point else LINGER_SECONDS)
            if not self.surface.draw(panel, 0):
                self.hide()
                return False
            panel.orderFrontRegardless()
            self.timer = NSTimer.scheduledTimerWithTimeInterval_target_selector_userInfo_repeats_(
                0.03 if point else 0.08, self, "tick:", None, True)
            return bool(panel.isVisible())

        def tick_(self, _timer):
            now = time.monotonic()
            if now >= self.expires or (self.surface and self.surface.point and not self.surface.draw(panel, now - self.started)):
                self.hide()

    marker = Marker.alloc().init()

    def answer(message):
        print(json.dumps(message), flush=True)

    def handle(request):
        box = request["box"]
        shown = marker.hide() if box is None else marker.show_point_(box, request["point"])
        answer({"id": request["id"], "shown": shown})

    def read():
        for line in sys.stdin:
            AppHelper.callAfter(handle, json.loads(line))
        AppHelper.callAfter(app.terminate_, None)  # The voice session is gone, however it ended.

    threading.Thread(target=read, daemon=True).start()
    AppHelper.callAfter(answer, {"ready": True})
    AppHelper.runEventLoop(installInterrupt=False)


if __name__ == "__main__":
    main()
