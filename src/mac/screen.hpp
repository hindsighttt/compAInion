#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

// Screen pixels on macOS. Windows counts physical pixels from the top left of the main screen, and so does all of
// compAInion's desktop code. Here a screen pixel is a point times one factor for every screen, so the coordinates of
// several screens stay in line. The origin is the top left of the main screen and y grows downwards.

namespace waifu::mac {

// 2 when any screen is a Retina one, and otherwise 1. Overlays draw at this scale; sizes chosen in the settings are
// points, so they look as large as on a normal Windows screen. It stays the same until compAInion closes.
[[nodiscard]] float screenScale();

// In screen pixels. bottom and right are just outside, as in Windows' RECT.
struct ScreenRect {
    long left = 0, top = 0, right = 0, bottom = 0;
};
struct Screen {
    std::uint32_t id = 0; // Never 0 for a screen that exists.
    ScreenRect bounds;
    ScreenRect work; // Without the menu bar and the Dock.
};
// The main screen comes first. For any thread: AppKit is only asked on the main one.
[[nodiscard]] std::vector<Screen> screens();
[[nodiscard]] std::optional<Screen> screenById(std::uint32_t id);
[[nodiscard]] Screen screenAt(long x, long y);            // The nearest one.
[[nodiscard]] Screen screenAt(const ScreenRect& area);    // The one that holds most of it, or the nearest one.

struct ScreenPoint {
    long x = 0, y = 0;
};
[[nodiscard]] ScreenPoint cursor();

// The window in front of the app the user is in. Nothing on the bare desktop. Needs no permission. For any thread.
[[nodiscard]] std::uint32_t frontWindow();
[[nodiscard]] std::optional<ScreenRect> windowBounds(std::uint32_t window);

} // namespace waifu::mac
