"""What screen_tools.py asks of the desktop, answered by macOS: the cursor, windows, displays and their pixels.

A window handle here is a CGWindowID. Coordinates are screen pixels as in src/mac/screen.hpp: points times one factor
for every display, from the top left of the main one, so windows, the cursor and captured images all line up.
"""

import ctypes
import os
import subprocess
import tempfile
import threading
import threading
from pathlib import Path

import numpy as np

import AppKit
import ApplicationServices as AX
import objc
import Quartz

SCREEN_PERMISSION = ("macOS doesn't let compAInion see the screen yet. The user can turn it on in System Settings, "
                     "Privacy & Security, Screen & System Audio Recording, and then has to restart compAInion.")
OWN_PROGRAM = "compainion"
STUDIO_TITLE = "compAInion Studio"
POINTER_TITLE = "compAInion pointer"
OWN_PIDS = set()  # Helpers of ours that draw on the screen, such as her cursor.
CAPTURE_SECONDS = 3  # How long macOS may take to answer.
SMALLEST_WINDOW = 40  # Points. Apps keep tiny invisible windows around.

_libc = ctypes.CDLL(None)
_ax = ctypes.CDLL("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices")
# Not in the headers, but the only link between an Accessibility window and its CGWindowID. Window managers rely on it.
_ax_window_id = getattr(_ax, "_AXUIElementGetWindow", None)
if _ax_window_id:
    _ax_window_id.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]
_foundation = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
_foundation.CFArrayCreate.restype = ctypes.c_void_p
_foundation.CFArrayCreate.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p), ctypes.c_long, ctypes.c_void_p]
_foundation.CFRelease.argtypes = [ctypes.c_void_p]


class CGRect(ctypes.Structure):
    _fields_ = [(name, ctypes.c_double) for name in ("x", "y", "width", "height")]


# Apple has given this one up, so a later macOS may no longer have it.
_image_of_windows = getattr(_ax, "CGWindowListCreateImageFromArray", None)
if _image_of_windows:
    _image_of_windows.restype = ctypes.c_void_p
    _image_of_windows.argtypes = [CGRect, ctypes.c_void_p, ctypes.c_uint32]


def screen_access():
    """Whether screenshots and other apps' window titles are allowed. Never asks the user."""
    return bool(Quartz.CGPreflightScreenCaptureAccess())


def require_screen_access():
    if not screen_access():
        raise ValueError(SCREEN_PERMISSION)


def accessibility():
    return bool(AX.AXIsProcessTrusted())


def displays():
    _, found, count = Quartz.CGGetActiveDisplayList(32, None, None)
    return list(found or ())[:count]


def screen_scale():
    """2 when any display is a Retina one, and otherwise 1."""
    scale = 1
    for display in displays():
        mode = Quartz.CGDisplayCopyDisplayMode(display)
        if mode and Quartz.CGDisplayModeGetPixelWidth(mode) > Quartz.CGDisplayModeGetWidth(mode):
            scale = 2
    return scale


def pixels_of(rect, scale):
    left, top = rect.origin.x, rect.origin.y
    return tuple(round(value * scale) for value in (left, top, left + rect.size.width, top + rect.size.height))


# ----- Windows ---------------------------------------------------------------------------------------
def window_list(everything=False):
    options = Quartz.kCGWindowListOptionAll if everything else Quartz.kCGWindowListOptionOnScreenOnly
    return Quartz.CGWindowListCopyWindowInfo(options | Quartz.kCGWindowListExcludeDesktopElements, 0) or []


def window_info(window):
    found = Quartz.CGWindowListCopyWindowInfo(Quartz.kCGWindowListOptionIncludingWindow, window) if window else None
    return found[0] if found else None


def bounds_of(info, scale):
    _, rect = Quartz.CGRectMakeWithDictionaryRepresentation(info["kCGWindowBounds"], None)
    return pixels_of(rect, scale)


def process_id(window):
    info = window_info(window)
    return int(info["kCGWindowOwnerPID"]) if info else 0


def program_path(pid):
    buffer = ctypes.create_string_buffer(4096)
    return os.fsdecode(buffer.value) if _libc.proc_pidpath(pid, buffer, len(buffer)) > 0 else ""


def own_process(pid):
    return pid in OWN_PIDS or Path(program_path(pid)).name.lower() == OWN_PROGRAM


def own_info(info):
    """Whether a window is one of ours: her overlay, the captions, an approval prompt, Studio or her pointer.

    macOS keeps none of them out of a capture by itself, so what this misses, she sees.
    """
    if own_process(int(info["kCGWindowOwnerPID"])) or str(info.get("kCGWindowOwnerName") or "").lower() == OWN_PROGRAM:
        return True
    # The pointer of another session, which is a Python program like any other.
    return info["kCGWindowLayer"] != 0 and info.get("kCGWindowName") == POINTER_TITLE


def ax_value(element, name):
    error, value = AX.AXUIElementCopyAttributeValue(element, name, None)
    return value if error == 0 else None


def ax_window(window):
    """The Accessibility element of a window, or None without the permission."""
    pid = process_id(window)
    if not pid or not _ax_window_id or not accessibility():
        return None
    app = AX.AXUIElementCreateApplication(pid)
    AX.AXUIElementSetMessagingTimeout(app, 1.0)  # An app that hangs must not take her with it.
    for element in ax_value(app, "AXWindows") or ():
        number = ctypes.c_uint32()
        if _ax_window_id(objc.pyobjc_id(element), ctypes.byref(number)) == 0 and number.value == window:
            return element
    return None


def title_of(info):
    # Titles of other apps are part of what Screen Recording covers. Accessibility knows them too.
    title = info.get("kCGWindowName")
    if not title and (element := ax_window(info["kCGWindowNumber"])) is not None:
        title = ax_value(element, "AXTitle")
    return str(title or "")


def window_text(window):
    info = window_info(window)
    return title_of(info) if info else ""


def window_class(window):
    return ""  # macOS has none. Our own windows are recognized by their process.


def process_name(window):
    info = window_info(window)
    return str(info.get("kCGWindowOwnerName") or "") if info else ""


def window_rect(window):
    info = window_info(window)
    if not info:
        raise ValueError("That window is gone")
    return bounds_of(info, screen_scale())


def window_visible(window):
    return window_info(window) is not None


def window_minimized(window):
    """In the Dock, hidden with its app, or in another space: there is nothing of it to see."""
    info = window_info(window)
    return bool(info) and not info.get("kCGWindowIsOnscreen", False)


def cloaked(window):
    return False


def is_own(window):
    info = window_info(window)
    return bool(info) and own_info(info)


def own_windows():
    """compAInion's visible windows (Studio, Live overlay), which show her."""
    # Studio also counts while it is minimized, so she can say where it is.
    return [int(info["kCGWindowNumber"]) for info in window_list(everything=True)
            if own_info(info) and int(info["kCGWindowOwnerPID"]) not in OWN_PIDS
            and (info.get("kCGWindowIsOnscreen") or str(info.get("kCGWindowName") or "").startswith(STUDIO_TITLE))]


def studio_windows():
    """Studio is the only ordinary window compAInion has. Its overlays float above the others."""
    return [window for window in own_windows() if (info := window_info(window)) and studio(info)]


def studio(info):
    # There is no title without Screen Recording, and then no capture either.
    return (own_info(info) and info["kCGWindowLayer"] == 0
            and str(info.get("kCGWindowName") or STUDIO_TITLE).startswith(STUDIO_TITLE))


def ordinary(info):
    """An app's own window, rather than a menu, a panel of the system or something invisible."""
    if info["kCGWindowLayer"] != 0 or not info.get("kCGWindowAlpha", 1):
        return False
    size = info["kCGWindowBounds"]
    if size["Width"] < SMALLEST_WINDOW or size["Height"] < SMALLEST_WINDOW:
        return False
    app = AppKit.NSRunningApplication.runningApplicationWithProcessIdentifier_(info["kCGWindowOwnerPID"])
    return app is not None and app.activationPolicy() == AppKit.NSApplicationActivationPolicyRegular


def top_windows():
    """Visible top-level app windows, front to back, excluding compAInion's own. Minimized ones come last."""
    shown, away = [], []
    titled = screen_access()
    trusted = accessibility()
    minimized = {}
    for info in window_list(everything=True):
        pid, window = int(info["kCGWindowOwnerPID"]), int(info["kCGWindowNumber"])
        if not ordinary(info) or own_info(info):
            continue
        if info.get("kCGWindowIsOnscreen"):
            # Without either permission there are no titles. Her apps are still worth knowing.
            if title_of(info).strip() or not (titled or trusted):
                shown.append(window)
        elif trusted:
            # Apps keep windows that were never shown, and others are in another space.
            if pid not in minimized:
                minimized[pid] = minimized_windows(pid)
            if window in minimized[pid]:
                away.append(window)
        elif titled and str(info.get("kCGWindowName") or "").strip():
            away.append(window)
    return shown + away


def minimized_windows(pid):
    app = AX.AXUIElementCreateApplication(pid)
    AX.AXUIElementSetMessagingTimeout(app, 1.0)
    found = set()
    hidden = ax_value(app, "AXHidden")
    for element in ax_value(app, "AXWindows") or ():
        number = ctypes.c_uint32()
        if (hidden or ax_value(element, "AXMinimized")) and _ax_window_id \
                and _ax_window_id(objc.pyobjc_id(element), ctypes.byref(number)) == 0:
            found.add(number.value)
    return found


def foreground_window():
    # The list is front to back and always current. NSWorkspace needs a run loop to notice a change.
    return next((int(info["kCGWindowNumber"]) for info in window_list() if ordinary(info)), None)


def window_at(x, y):
    """The app window at this point, or one of ours when she herself is drawn there."""
    scale = screen_scale()
    for info in window_list():
        left, top, right, bottom = bounds_of(info, scale)
        if not (left <= x < right and top <= y < bottom):
            continue
        window, pid = int(info["kCGWindowNumber"]), int(info["kCGWindowOwnerPID"])
        if info["kCGWindowLayer"] != 0:
            # The Live overlay lets clicks through where she isn't. Only its pixels tell.
            if pid not in OWN_PIDS and own_info(info) and screen_access() and opaque_at(window, x / scale, y / scale):
                return window
            continue
        if ordinary(info) or own_info(info):
            return window
    return None


def opaque_at(window, x, y):
    image = Quartz.CGWindowListCreateImage(Quartz.CGRectMake(int(x), int(y), 1, 1), Quartz.kCGWindowListOptionIncludingWindow,
                                           window, Quartz.kCGWindowImageBoundsIgnoreFraming)
    return image is not None and bool(image_pixels(image)[:, :, 3].any())


# ----- Cursor and displays -----------------------------------------------------------------------------
def cursor_position():
    point = Quartz.CGEventGetLocation(Quartz.CGEventCreate(None))
    scale = screen_scale()
    return int(point.x * scale), int(point.y * scale)


def display_rects():
    scale = screen_scale()
    found = [pixels_of(Quartz.CGDisplayBounds(display), scale) for display in displays()]
    if not found:
        raise ValueError("macOS could not identify the display")
    return found


def monitor_rect(x, y):
    """The display with this point, or the nearest one."""
    def distance(rect):
        left, top, right, bottom = rect
        return max(left - x, 0, x - right + 1) ** 2 + max(top - y, 0, y - bottom + 1) ** 2
    return min(display_rects(), key=distance)


def monitor_of(bounds):
    """The display with most of this rectangle, or None when it is on none."""
    def shared(rect):
        width = min(rect[2], bounds[2]) - max(rect[0], bounds[0])
        height = min(rect[3], bounds[3]) - max(rect[1], bounds[1])
        return width * height if width > 0 and height > 0 else 0
    best = max(display_rects(), key=shared)
    return best if shared(best) else None


# ----- Pixels ------------------------------------------------------------------------------------------
def image_pixels(image):
    """A CGImage as top-down RGBA, whatever format it has."""
    width, height = Quartz.CGImageGetWidth(image), Quartz.CGImageGetHeight(image)
    pixels = np.zeros((height, width, 4), np.uint8)
    context = Quartz.CGBitmapContextCreate(pixels, width, height, 8, width * 4,
                                           Quartz.CGColorSpaceCreateWithName(Quartz.kCGColorSpaceSRGB),
                                           Quartz.kCGImageAlphaPremultipliedLast)
    if context is None:
        raise ValueError("Could not allocate a screenshot")
    Quartz.CGContextSetBlendMode(context, Quartz.kCGBlendModeCopy)
    Quartz.CGContextDrawImage(context, Quartz.CGRectMake(0, 0, width, height), image)
    Quartz.CGContextFlush(context)
    return pixels


def fit(pixels, width, height):
    """A display that isn't Retina, next to one that is, gives fewer pixels than its place on the desktop has."""
    if pixels.shape[:2] == (height, width):
        return pixels
    rows = np.minimum(np.arange(height) * pixels.shape[0] // height, pixels.shape[0] - 1)
    columns = np.minimum(np.arange(width) * pixels.shape[1] // width, pixels.shape[1] - 1)
    return pixels[rows][:, columns]


def capture_window(window):
    """The system's own tool, for when macOS no longer answers the function. It takes this one window and nothing over it."""
    with tempfile.TemporaryDirectory() as folder:
        file = Path(folder) / "capture.png"
        subprocess.run(["/usr/sbin/screencapture", "-x", "-o", "-l", str(window), str(file)], check=False, timeout=10,
                       stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if not file.is_file():
            return None
        source = Quartz.CGImageSourceCreateWithData(file.read_bytes(), None)
        return Quartz.CGImageSourceCreateImageAtIndex(source, 0, None) if source else None


def with_windows(function, windows):
    """Calls a CGWindowList function with a list of window ids.

    It wants plain numbers in the array where PyObjC puts objects, and then it finds no window at all.
    """
    array = _foundation.CFArrayCreate(None, (ctypes.c_void_p * len(windows))(*windows), len(windows), None)
    try:
        found = function(array)
        if not found:
            return None
        try:
            return objc.objc_object(c_void_p=found)
        finally:
            _foundation.CFRelease(found)  # Python has its own hold on it now.
    finally:
        _foundation.CFRelease(array)


def image_of_windows(area, windows):
    """These windows as they are on the screen, the older way."""
    if not _image_of_windows or not windows:
        return None
    rect = CGRect(area.origin.x, area.origin.y, area.size.width, area.size.height)
    return with_windows(lambda array: _image_of_windows(rect, array, Quartz.kCGWindowImageDefault), windows)


def answered(start):
    """What ScreenCaptureKit hands to the callback of start(callback), or None after an error or too long a wait."""
    done, answer = threading.Event(), []

    def callback(result, error):
        answer.append(result if error is None else None)
        done.set()

    start(callback)
    return answer[0] if done.wait(CAPTURE_SECONDS) else None


def own_on_screen():
    """The processes with a window of ours on the screen."""
    return {int(info["kCGWindowOwnerPID"]) for info in
            Quartz.CGWindowListCopyWindowInfo(Quartz.kCGWindowListOptionOnScreenOnly, 0) or () if own_info(info)}


def image_without_us(area):
    """Part of one display through ScreenCaptureKit (macOS 14 and later), or None when it can't leave out everything of ours."""
    try:
        import ScreenCaptureKit as kit
        manager = kit.SCScreenshotManager
    except (ImportError, AttributeError):
        return None
    content = answered(lambda callback: kit.SCShareableContent
                       .getShareableContentExcludingDesktopWindows_onScreenWindowsOnly_completionHandler_(False, True, callback))
    if content is None:
        return None
    display = next((display for display in content.displays()
                    if Quartz.CGRectContainsRect(Quartz.CGDisplayBounds(display.displayID()), area)), None)
    if display is None:
        return None
    ours = own_on_screen()
    # Whole programs, so that a window they open in the meantime is left out as well.
    left_out = [app for app in content.applications() if app.processID() in ours or own_process(app.processID())]
    pids = {app.processID() for app in left_out}
    if not ours <= pids:
        return None
    content_filter = kit.SCContentFilter.alloc().initWithDisplay_excludingApplications_exceptingWindows_(display, left_out, [])
    bounds, scale = Quartz.CGDisplayBounds(display.displayID()), content_filter.pointPixelScale()
    options = kit.SCStreamConfiguration.alloc().init()
    options.setSourceRect_(Quartz.CGRectMake(area.origin.x - bounds.origin.x, area.origin.y - bounds.origin.y,
                                             area.size.width, area.size.height))
    options.setWidth_(round(area.size.width * scale))
    options.setHeight_(round(area.size.height * scale))
    options.setCaptureResolution_(kit.SCCaptureResolutionBest)
    options.setShowsCursor_(False)
    image = answered(lambda callback: manager.captureImageWithFilter_configuration_completionHandler_(
        content_filter, options, callback))
    # An approval prompt is a program of its own, which may have started after the list was made.
    return image if own_on_screen() <= pids else None


def desktop_pixels(left, top, right, bottom):
    """The desktop as RGB, without compAInion's own windows."""
    require_screen_access()
    scale = screen_scale()
    # Whole points, so a Retina display isn't resampled.
    x1, y1, x2, y2 = left // scale, top // scale, -(-right // scale), -(-bottom // scale)
    area = Quartz.CGRectMake(x1, y1, x2 - x1, y2 - y1)
    # A window can't hide itself from captures here, so both ways leave out ours.
    image = image_without_us(area)
    if image is None:
        # A list of windows without ours. One that opens in the meantime isn't on the list either.
        image = image_of_windows(area, [
            int(info["kCGWindowNumber"]) for info in
            Quartz.CGWindowListCopyWindowInfo(Quartz.kCGWindowListOptionOnScreenOnly, 0) or () if not own_info(info)])
    if image is None:
        # The screencapture tool can't leave windows out, so it is no way around this.
        raise ValueError("macOS would not capture the screen without compAInion's own windows in it. "
                         "Ask me to look at one app's window instead.")
    pixels = fit(image_pixels(image), (x2 - x1) * scale, (y2 - y1) * scale)
    return pixels[top - y1 * scale:bottom - y1 * scale, left - x1 * scale:right - x1 * scale, :3]


def window_pixels(window, bounds):
    """One window as RGB, also when others cover it."""
    require_screen_access()
    info = window_info(window)
    if info and own_info(info) and not studio(info):
        raise ValueError("Of compAInion's own windows, only Studio can be captured")
    image = Quartz.CGWindowListCreateImage(Quartz.CGRectNull, Quartz.kCGWindowListOptionIncludingWindow, window,
                                           Quartz.kCGWindowImageBoundsIgnoreFraming)
    if image is None:
        image = capture_window(window)
    left, top, right, bottom = bounds
    if image is None or window_info(window) is None or window_rect(window) != bounds or right <= left or bottom <= top:
        raise ValueError("The window changed during capture. Ask me to look again.")
    return fit(image_pixels(image), right - left, bottom - top)[:, :, :3]
