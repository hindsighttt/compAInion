import unittest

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


if __name__ == "__main__":
    unittest.main()
