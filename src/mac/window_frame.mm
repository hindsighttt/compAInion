#include "window_frame.hpp"

#import <Cocoa/Cocoa.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#include <algorithm>

// The same bar as on Windows. macOS still sees a normal window with a title bar, so edge resizing, tiling and the
// rounded corners keep working, but the bar is transparent and its own buttons are hidden.

namespace waifu {

struct WindowFrame::Native {
    enum class Part { Studio, Border, Bar, Button };
    struct Hit {
        Part part = Part::Studio;
        Button button = Button::None;
    };

    static NSWindow* window(const WindowFrame& frame) { return (__bridge NSWindow*)frame.handle_; }

    // For a point in the window, as events give it.
    static Hit hitTest(const WindowFrame& frame, NSPoint point) {
        NSView* view = window(frame).contentView;
        const NSSize size = view.bounds.size;
        const double x = point.x, y = size.height - point.y;
        if (x < 0 || y < 0 || x >= size.width || y >= size.height) return {};
        // macOS resizes from this close to the edges.
        constexpr double border = 4;
        if (!window(frame).zoomed && (y < border || ((x < border || x >= size.width - border) && y < 2 * border))) return {Part::Border};
        const double density = window(frame).backingScaleFactor;
        const int px = static_cast<int>(x * density), py = static_cast<int>(y * density);
        const Layout& layout = frame.layout_;
        if (py >= layout.height || layout.covered) return {};
        const auto inside = [&](const Box& box) { return px >= box.left && px < box.right && py >= box.top && py < box.bottom; };
        constexpr Button buttons[]{Button::Minimize, Button::Maximize, Button::Close};
        for (std::size_t i = 0; i < layout.buttons.size(); ++i)
            if (inside(layout.buttons[i])) return {Part::Button, buttons[i]};
        return {std::ranges::any_of(layout.controls, inside) ? Part::Studio : Part::Bar};
    }

    // What a double-click on a title bar does is a choice in System Settings.
    static void doubleClick(NSWindow* window) {
        NSString* action = [NSUserDefaults.standardUserDefaults stringForKey:@"AppleActionOnDoubleClick"];
        if ([action isEqualToString:@"Minimize"]) [window miniaturize:nil];
        else if (![action isEqualToString:@"None"]) [window zoom:nil];
    }

    static void press(NSWindow* window, Button button) {
        if (button == Button::Minimize) [window miniaturize:nil];
        else if (button == Button::Maximize) [window zoom:nil];
        else if ([window.delegate respondsToSelector:@selector(windowShouldClose:)]) [window.delegate windowShouldClose:window]; // How GLFW hears of it.
    }

    // Returns whether the bar took the event, so Studio doesn't get it.
    static bool handle(WindowFrame& frame, NSEvent* event) {
        NSWindow* window = Native::window(frame);
        if (event.type == NSEventTypeLeftMouseDown) {
            frame.pressed_ = Button::None;
            const Hit hit = hitTest(frame, event.locationInWindow);
            if (hit.part == Part::Button) {
                frame.pressed_ = hit.button;
                [NSApp activateIgnoringOtherApps:YES];
                [window makeKeyAndOrderFront:nil];
                return true;
            }
            if (hit.part != Part::Bar) return false;
            if (event.clickCount == 2) doubleClick(window);
            else [window performWindowDragWithEvent:event];
            return true;
        }
        if (frame.pressed_ == Button::None) return false;
        if (event.type == NSEventTypeLeftMouseUp) {
            const Button before = std::exchange(frame.pressed_, Button::None);
            if (hitTest(frame, event.locationInWindow).button == before) press(window, before);
        }
        return true;
    }

    // macOS makes the buttons and the bar again now and then, such as after full screen.
    static void hideTitleBar(NSWindow* window) {
        for (const auto button : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) [window standardWindowButton:button].hidden = YES;
        // The empty bar lies over Studio's and would take its clicks.
        [window standardWindowButton:NSWindowCloseButton].superview.superview.hidden = YES;
    }
};

WindowFrame::WindowFrame(GLFWwindow* window) : handle_((__bridge void*)glfwGetCocoaWindow(window)) {
    NSWindow* native = Native::window(*this);
    const NSRect before = native.frame;
    native.titlebarAppearsTransparent = YES;
    native.titleVisibility = NSWindowTitleHidden;
    native.styleMask |= NSWindowStyleMaskFullSizeContentView;
    [native setFrame:before display:YES]; // Studio gets the bar's space.
    Native::hideTitleBar(native);
    id monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskLeftMouseDragged
                                                       handler:^NSEvent*(NSEvent* event) {
        return event.window == Native::window(*this) && Native::handle(*this, event) ? nil : event;
    }];
    previousProc_ = (void*)CFBridgingRetain(monitor);
}

WindowFrame::~WindowFrame() {
    if (previousProc_) [NSEvent removeMonitor:CFBridgingRelease(previousProc_)];
}

WindowFrame::Button WindowFrame::hovered() const {
    NSWindow* native = Native::window(*this);
    Native::hideTitleBar(native); // Asked every frame.
    const auto button = Native::hitTest(*this, native.mouseLocationOutsideOfEventStream).button;
    // Only the window server knows what lies over the button, so ask it last.
    if (button == Button::None || [NSWindow windowNumberAtPoint:NSEvent.mouseLocation belowWindowWithWindowNumber:0] != native.windowNumber) return Button::None;
    return button;
}

WindowFrame::Button WindowFrame::pressed() const {
    return pressed_ != Button::None && (NSEvent.pressedMouseButtons & 1) && hovered() == pressed_ ? pressed_ : Button::None;
}

bool WindowFrame::maximized() const { return Native::window(*this).zoomed; }
bool WindowFrame::focused() const { return Native::window(*this).keyWindow; }

} // namespace waifu
