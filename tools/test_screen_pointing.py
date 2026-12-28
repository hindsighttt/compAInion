import sys
import unittest
from unittest import mock

import numpy as np

from screen_tools import PointingFrame


def frame(width, height, factor=2, left=0, top=0):
    # Every pixel holds its own position, so a part of the picture shows where it was taken from.
    y, x = np.mgrid[:height, :width]
    rgb = np.stack([x % 256, y % 256, x // 256 * 16 + y // 256], axis=2).astype(np.uint8)
    return PointingFrame((left, top, left + width * factor, top + height * factor), rgb, factor, None, None)


class ScreenPointing(unittest.TestCase):
    def test_zoom_maps_back_to_the_same_pixels(self):
        # Targets at every edge, where a taskbar can be, on wide, ordinary and upright screens.
        for width, height in ((1280, 540), (1280, 360), (960, 540), (540, 960), (300, 200)):
            for box in ([0, 0, 40, 20], [width - 40, 0, width, 20], [0, height - 20, 40, height],
                        [width - 40, height - 20, width, height], [width // 2, height // 2, width // 2 + 40, height // 2 + 20]):
                with self.subTest(size=(width, height), box=box):
                    shot = frame(width, height)
                    rgb, left, top, scale = shot.zoom(box)
                    x1, y1, x2, y2 = box
                    part = rgb[(y1 - top) * scale:(y2 - top) * scale:scale, (x1 - left) * scale:(x2 - left) * scale:scale]
                    np.testing.assert_array_equal(part, shot.rgb[y1:y2, x1:x2])

    def test_zoom_keeps_a_large_target_whole(self):
        rgb, left, top, scale = frame(1280, 540).zoom([100, 50, 900, 500])
        self.assertLessEqual((left, top), (100, 50))
        self.assertGreaterEqual(left + rgb.shape[1] // scale, 900)
        self.assertGreaterEqual(top + rgb.shape[0] // scale, 500)

    def test_desktop_box_starts_at_the_display_not_its_work_area(self):
        self.assertEqual(frame(1280, 540).desktop_box([10, 5, 60, 20]), (20, 10, 120, 40))
        self.assertEqual(frame(960, 540, left=-1920, top=300).desktop_box([10, 5, 60, 20]), (-1900, 310, -1800, 340))

    def test_boxes_outside_the_screenshot_are_refused(self):
        for box in ([0, 0, 1281, 10], [5, 5, 5, 10], [-1, 0, 5, 5], [0.5, 0, 5, 5], None):
            with self.subTest(box=box), self.assertRaises(ValueError):
                frame(1280, 540).zoom(box)


class Capturing:
    """Quartz, except for what setUp() puts in its place."""

    def __getattr__(self, name):
        import Quartz
        return getattr(Quartz, name)


@unittest.skipUnless(sys.platform == "darwin", "Windows hides these windows from captures itself")
class OwnWindowsOnMac(unittest.TestCase):
    """macOS shows compAInion's windows in every capture, so mac_screen.py has to leave them out."""

    OWN, OTHER, HELPER = 501, 502, 503

    def setUp(self):
        import mac_screen
        self.mac = mac_screen
        paths = {self.OWN: "/Applications/compAInion.app/Contents/MacOS/compAInion", self.OTHER: "/Applications/Notes.app/Contents/MacOS/Notes"}

        def window(number, pid, layer, title, owner):
            return {"kCGWindowNumber": number, "kCGWindowOwnerPID": pid, "kCGWindowLayer": layer, "kCGWindowName": title,
                    "kCGWindowOwnerName": owner, "kCGWindowIsOnscreen": True, "kCGWindowAlpha": 1,
                    "kCGWindowBounds": {"X": 0, "Y": 0, "Width": 100, "Height": 50}}
        self.windows = [
            window(1, self.HELPER, 1000, "compAInion pointer", "Python"),
            window(2, self.OWN, 101, "Approve", "compAInion"),
            window(3, self.OWN, 25, "compAInion Live", "compAInion"),
            window(4, self.OWN, 25, "Captions", "compAInion"),
            window(5, self.OWN, 0, "compAInion Studio | Model", "compAInion"),
            window(6, self.OTHER, 0, "compAInion Studio notes", "Notes"),
            window(7, 504, 25, None, "compAInion"),  # Its path can't be read.
            window(8, self.OTHER, -2147483623, None, "Dock"),  # The wallpaper.
        ]
        self.image = self.picture(200, 100)
        self.quartz = Capturing()
        self.quartz.CGWindowListCopyWindowInfo = lambda _options, number: [
            info for info in self.windows if not number or info["kCGWindowNumber"] == number]
        self.listed = mock.Mock(return_value=self.image)
        self.kit = self.capture_kit()
        kit = mock.patch.dict(sys.modules, ScreenCaptureKit=self.kit)
        kit.start()
        self.addCleanup(kit.stop)
        self.quartz.CGWindowListCreateImage = mock.Mock(return_value=self.image)
        self.run_tool = mock.Mock()
        for name, value in (("Quartz", self.quartz), ("screen_access", lambda: True), ("screen_scale", lambda: 2),
                            ("image_of_windows", self.listed), ("CAPTURE_SECONDS", 0.1),
                            ("program_path", lambda pid: paths.get(pid, "")), ("subprocess", mock.Mock(run=self.run_tool))):
            patch = mock.patch.object(mac_screen, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    @staticmethod
    def picture(width, height):
        import Quartz
        return Quartz.CGBitmapContextCreateImage(Quartz.CGBitmapContextCreate(
            None, width, height, 8, width * 4, Quartz.CGColorSpaceCreateDeviceRGB(), Quartz.kCGImageAlphaPremultipliedLast))

    def capture_kit(self):
        """ScreenCaptureKit with one display and the programs of self.windows."""
        import Quartz
        kit = mock.Mock()
        display = mock.Mock(**{"displayID.return_value": Quartz.CGMainDisplayID()})
        self.apps = {pid: mock.Mock(**{"processID.return_value": pid}) for pid in (self.OWN, self.OTHER, self.HELPER, 504)}
        self.content = mock.Mock(**{"displays.return_value": [display]})
        self.content.applications.side_effect = lambda: list(self.apps.values())
        kit.SCShareableContent.getShareableContentExcludingDesktopWindows_onScreenWindowsOnly_completionHandler_ = \
            lambda _desktop, _shown, done: done(self.content, None)
        self.filter = kit.SCContentFilter.alloc().initWithDisplay_excludingApplications_exceptingWindows_
        self.filter.return_value.pointPixelScale.return_value = 2
        self.options = kit.SCStreamConfiguration.alloc().init()
        self.take = kit.SCScreenshotManager.captureImageWithFilter_configuration_completionHandler_
        self.take.side_effect = lambda _filter, _options, done: done(self.image, None)
        return kit

    def test_the_desktop_is_captured_without_our_programs(self):
        self.assertEqual(self.mac.desktop_pixels(21, 10, 221, 110).shape, (100, 200, 3))
        _display, left_out, kept = self.filter.call_args.args
        self.assertEqual({app.processID() for app in left_out}, {self.OWN, self.HELPER, 504})
        self.assertEqual(kept, [])
        area = self.options.setSourceRect_.call_args.args[0]  # Whole points around the odd pixel.
        self.assertEqual((area.origin.x, area.origin.y, area.size.width, area.size.height), (10, 5, 101, 50))
        self.options.setWidth_.assert_called_once_with(202)
        self.options.setHeight_.assert_called_once_with(100)
        self.options.setShowsCursor_.assert_called_once_with(False)
        self.listed.assert_not_called()

    def assert_listed(self, windows):
        self.assertEqual(self.mac.desktop_pixels(0, 0, 200, 100).shape, (100, 200, 3))
        self.assertEqual(self.listed.call_args.args[1], windows)
        self.quartz.CGWindowListCreateImage.assert_not_called()

    def test_the_older_way_lists_every_window_but_ours(self):
        self.take.side_effect = lambda _filter, _options, done: done(None, "error")
        self.assert_listed([6, 8])

    def test_a_program_of_ours_that_cannot_be_left_out(self):
        del self.apps[504]
        self.assert_listed([6, 8])
        self.take.assert_not_called()

    def test_a_prompt_that_opens_during_the_capture(self):
        def opens(_filter, _options, done):
            self.windows.append({**self.windows[1], "kCGWindowNumber": 9, "kCGWindowOwnerPID": 505})
            done(self.image, None)
        self.take.side_effect = opens
        self.assert_listed([6, 8])

    def test_a_capture_that_never_answers(self):
        self.take.side_effect = None
        self.assert_listed([6, 8])

    def test_nothing_is_asked_of_macos_without_permission(self):
        with mock.patch.object(self.mac, "screen_access", lambda: False), self.assertRaisesRegex(ValueError, "System Settings"):
            self.mac.desktop_pixels(0, 0, 200, 100)
        self.content.displays.assert_not_called()
        self.listed.assert_not_called()

    def test_the_window_server_understands_the_list(self):
        import ctypes
        import Quartz
        describe = ctypes.CDLL("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics").CGWindowListCreateDescriptionFromArray
        describe.restype, describe.argtypes = ctypes.c_void_p, [ctypes.c_void_p]
        shown = [info["kCGWindowNumber"] for info in Quartz.CGWindowListCopyWindowInfo(Quartz.kCGWindowListOptionOnScreenOnly, 0)][:5]
        self.assertTrue(shown)
        found = self.mac.with_windows(lambda array: describe(array), shown)
        self.assertEqual([info["kCGWindowNumber"] for info in found], shown)

    def test_no_other_way_is_tried_when_both_fail(self):
        self.take.side_effect = lambda _filter, _options, done: done(None, "error")
        self.listed.return_value = None
        with self.assertRaisesRegex(ValueError, "without compAInion's own windows"):
            self.mac.desktop_pixels(0, 0, 200, 100)
        self.run_tool.assert_not_called()
        self.quartz.CGWindowListCreateImage.assert_not_called()

    def test_only_studio_can_be_captured_by_itself(self):
        self.assertEqual(self.mac.studio_windows(), [5])
        for number in (5, 6):
            self.assertEqual(self.mac.window_pixels(number, (0, 0, 200, 100)).shape, (100, 200, 3))
            self.assertEqual(self.quartz.CGWindowListCreateImage.call_args.args[1:3],
                             (self.quartz.kCGWindowListOptionIncludingWindow, number))
        self.quartz.CGWindowListCreateImage.reset_mock()
        for number in (1, 2, 3, 4, 7):
            with self.subTest(window=number), self.assertRaisesRegex(ValueError, "only Studio"):
                self.mac.window_pixels(number, (0, 0, 200, 100))
        self.quartz.CGWindowListCreateImage.assert_not_called()
        self.run_tool.assert_not_called()

    def test_the_tool_for_one_window_takes_only_that_window(self):
        self.quartz.CGWindowListCreateImage.return_value = None
        for number in (5, 6):
            with self.assertRaises(ValueError):  # The stand-in tool leaves no file.
                self.mac.window_pixels(number, (0, 0, 200, 100))
            command = self.run_tool.call_args.args[0]
            self.assertEqual(command[command.index("-l") + 1], str(number))
            self.assertNotIn("-R", command)


if __name__ == "__main__":
    unittest.main()
