#pragma once

// The few Windows names the overlays are written with, made of what macOS has. That way both systems share one piece
// of code for how she behaves. Only for the overlays; everything here is in screen pixels (see screen.hpp).

#include "overlay_window.hpp"

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

struct GLFWwindow;
extern "C" void* glfwGetCocoaWindow(GLFWwindow* window);

namespace waifu {

using LONG = long;
using BYTE = std::uint8_t;
using UINT = unsigned;
using WPARAM = std::uintptr_t;
using ULONGLONG = unsigned long long;

struct POINT { LONG x, y; };
struct SIZE { LONG cx, cy; };
struct RECT { LONG left, top, right, bottom; };

// One of the overlays' windows, or any other one that is on screen.
struct HWND {
    mac::OverlayWindow* overlay = nullptr;
    std::uint32_t other = 0;
    void* studio = nullptr; // The NSWindow, when it is Studio's.
    explicit operator bool() const { return overlay || other || studio; }
    bool operator==(const HWND&) const = default;
};
using HMONITOR = std::uint32_t;
struct MONITORINFO {
    UINT cbSize;
    RECT rcMonitor, rcWork;
};

enum : UINT { MONITOR_DEFAULTTOPRIMARY = 1, MONITOR_DEFAULTTONEAREST = 2 };
enum : UINT {
    WM_SETCURSOR = 0x20, WM_MOUSEACTIVATE = 0x21, WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201, WM_LBUTTONUP = 0x202,
    WM_LBUTTONDBLCLK = 0x203, WM_RBUTTONDOWN = 0x204, WM_RBUTTONUP = 0x205, WM_MOUSEWHEEL = 0x20A,
    WM_CAPTURECHANGED = 0x215,
};
inline constexpr int SW_HIDE = 0;
inline constexpr int WHEEL_DELTA = 120;

[[nodiscard]] inline RECT rectangle(const mac::ScreenRect& r) { return {r.left, r.top, r.right, r.bottom}; }

[[nodiscard]] inline HWND glfwGetWin32Window(GLFWwindow* window) {
    return {nullptr, 0, window ? glfwGetCocoaWindow(window) : nullptr};
}
[[nodiscard]] inline HWND GetForegroundWindow() { return {nullptr, mac::frontWindow(), nullptr}; }

bool GetWindowRect(const HWND& window, RECT* area);
bool IsWindowVisible(const HWND& window);
[[nodiscard]] HMONITOR MonitorFromWindow(const HWND& window, UINT otherwise);

[[nodiscard]] inline HMONITOR MonitorFromPoint(POINT at, UINT) { return mac::screenAt(at.x, at.y).id; }
inline bool GetMonitorInfoW(HMONITOR monitor, MONITORINFO* info) {
    const auto screen = mac::screenById(monitor);
    if (screen) info->rcMonitor = rectangle(screen->bounds), info->rcWork = rectangle(screen->work);
    return screen.has_value();
}
// Every screen counts at the same scale. 96 is a normal one.
[[nodiscard]] inline UINT GetDpiForWindow(const HWND&) { return static_cast<UINT>(96 * mac::screenScale()); }

inline bool GetCursorPos(POINT* at) {
    const auto [x, y] = mac::cursor();
    *at = {x, y};
    return true;
}
[[nodiscard]] inline bool PtInRect(const RECT* area, POINT at) {
    return at.x >= area->left && at.x < area->right && at.y >= area->top && at.y < area->bottom;
}
inline void ShowWindow(const HWND& window, int) {
    if (window.overlay) window.overlay->hide();
}
inline void DestroyWindow(const HWND& window) { delete window.overlay; }
// A pressed button keeps the mouse with the window it was pressed in by itself.
inline void SetCapture(const HWND&) {}
inline void ReleaseCapture() {}

[[nodiscard]] inline ULONGLONG GetTickCount64() {
    return static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

[[noreturn]] inline void fail(const char* operation) { throw std::runtime_error(operation); }

// The pixels of an overlay, the bottom row first as OpenGL reads them back.
struct LayeredBitmap {
    void* pixels{};
    SIZE size{};

    void resize(LONG width, LONG height) {
        if (width == size.cx && height == size.cy) return;
        bytes.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4, 0);
        pixels = bytes.data();
        size = {width, height};
    }

    void present(const HWND& window, POINT position, BYTE opacity = 255) {
        window.overlay->present(pixels, static_cast<int>(size.cx), static_cast<int>(size.cy), position.x, position.y,
                                opacity / 255.0f);
    }

private:
    std::vector<BYTE> bytes;
};

// The message Windows would have sent. The wheel's is WM_MOUSEWHEEL, with its distance in wheelParameter.
[[nodiscard]] UINT windowsMessage(const mac::OverlayMouse& mouse);
[[nodiscard]] inline WPARAM wheelParameter(float notches) {
    return static_cast<WPARAM>(static_cast<std::uint16_t>(static_cast<std::int16_t>(notches * WHEEL_DELTA))) << 16;
}
[[nodiscard]] inline short GET_WHEEL_DELTA_WPARAM(WPARAM parameter) {
    return static_cast<std::int16_t>(static_cast<std::uint16_t>(parameter >> 16));
}

} // namespace waifu
