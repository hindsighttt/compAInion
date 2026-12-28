#pragma once

// A borderless window that floats over other apps and never takes the keyboard from them: what a layered window is on
// Windows. No Objective-C here, so any file can use it.
//
// It has no way to hide from screenshots: once an NSWindow's sharingType is None, macOS never lets it be captured again,
// not even by the user. Her own screenshots leave compAInion's windows out themselves (tools/mac_screen.py).

#include "screen.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace waifu::mac {

struct OverlayMouse {
    enum class Kind { LeftDown, LeftDouble, LeftUp, RightDown, RightUp, Move, Leave, Wheel, Cursor };
    Kind kind;
    float x = 0, y = 0;  // Screen pixels from the window's top left.
    float notches = 0;   // Of the wheel, away from the user. A trackpad gives parts of one.
};

enum class OverlayCursor { Arrow, Hand, ResizeHorizontal, ResizeVertical, ResizeFalling, ResizeRising };

class OverlayWindow {
public:
    // Called on the main thread. For Kind::Cursor it returns whether it chose a cursor; other answers are ignored.
    using Mouse = std::function<bool(const OverlayMouse&)>;

    // Without a mouse function every click goes to what is underneath. Otherwise the transparent pixels let it through.
    // overFullScreen: also over apps in a full-screen space.
    // For any thread; the window itself is made on the main one.
    explicit OverlayWindow(const std::string& title, Mouse mouse = {}, bool overFullScreen = true);
    ~OverlayWindow(); // On the main thread when there is a mouse function.
    OverlayWindow(const OverlayWindow&) = delete;
    OverlayWindow& operator=(const OverlayWindow&) = delete;

    // Shows premultiplied BGRA pixels, the bottom row first unless topDown. x and y are the window's top left in screen
    // pixels. The pixels may be changed as soon as it returns. For any thread, but one at a time.
    void present(const void* pixels, int width, int height, long x, long y, float opacity = 1.0f, bool topDown = false);
    void move(long x, long y);
    void raise(); // In front of the others that float.
    void hide();
    [[nodiscard]] bool visible() const;
    [[nodiscard]] ScreenRect bounds() const;
    void setMouseThrough(bool through); // Every click goes through for now.
    void setCursor(OverlayCursor cursor);

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

// Keeps macOS from slowing the app down while none of its windows can be seen.
void stayAwake();

} // namespace waifu::mac
