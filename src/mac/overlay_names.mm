#include "overlay_names.hpp"

#import <AppKit/AppKit.h>

namespace waifu {
namespace {

std::uint32_t numberOf(const HWND& window) {
    if (!window.studio) return window.other;
    const auto number = ((__bridge NSWindow*)window.studio).windowNumber;
    return number > 0 ? static_cast<std::uint32_t>(number) : 0;
}

} // namespace

bool GetWindowRect(const HWND& window, RECT* area) {
    if (window.overlay) {
        *area = rectangle(window.overlay->bounds());
        return true;
    }
    const auto bounds = mac::windowBounds(numberOf(window));
    if (bounds) *area = rectangle(*bounds);
    return bounds.has_value();
}

bool IsWindowVisible(const HWND& window) {
    if (window.overlay) return window.overlay->visible();
    return window.studio && ((__bridge NSWindow*)window.studio).visible;
}

HMONITOR MonitorFromWindow(const HWND& window, UINT) {
    RECT area{};
    if (!GetWindowRect(window, &area) || area.right <= area.left) return mac::screens().front().id;
    return mac::screenAt(mac::ScreenRect{area.left, area.top, area.right, area.bottom}).id;
}

UINT windowsMessage(const mac::OverlayMouse& mouse) {
    using Kind = mac::OverlayMouse::Kind;
    switch (mouse.kind) {
    case Kind::LeftDown: return WM_LBUTTONDOWN;
    case Kind::LeftDouble: return WM_LBUTTONDBLCLK;
    case Kind::LeftUp: return WM_LBUTTONUP;
    case Kind::RightDown: return WM_RBUTTONDOWN;
    case Kind::RightUp: return WM_RBUTTONUP;
    case Kind::Move: return WM_MOUSEMOVE;
    case Kind::Wheel: return WM_MOUSEWHEEL;
    case Kind::Cursor: return WM_SETCURSOR;
    case Kind::Leave: return 0x2A3; // WM_MOUSELEAVE
    }
    return 0;
}

} // namespace waifu
