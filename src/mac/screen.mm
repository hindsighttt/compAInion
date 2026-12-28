#include "screen.hpp"

#import <AppKit/AppKit.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unistd.h>

namespace waifu::mac {
namespace {

std::mutex mutex;
std::vector<Screen> known;

ScreenRect pixels(double left, double top, double width, double height) {
    const double scale = screenScale();
    return {std::lround(left * scale), std::lround(top * scale), std::lround((left + width) * scale),
            std::lround((top + height) * scale)};
}

long gap(long value, long low, long high) { return value < low ? low - value : value >= high ? value - high + 1 : 0; }

} // namespace

float screenScale() {
    static const float scale = [] {
        CGFloat largest = 1;
        for (NSScreen* screen in NSScreen.screens) largest = std::max(largest, screen.backingScaleFactor);
        return static_cast<float>(std::lround(largest));
    }();
    return scale;
}

std::vector<Screen> screens() {
    const std::lock_guard lock(mutex);
    if (known.empty() || NSThread.isMainThread) {
        std::vector<Screen> found;
        // AppKit counts from the bottom of the first screen.
        const double top = NSScreen.screens.firstObject.frame.size.height;
        for (NSScreen* screen in NSScreen.screens) {
            const NSRect all = screen.frame, work = screen.visibleFrame;
            found.push_back({[screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue],
                             pixels(all.origin.x, top - NSMaxY(all), all.size.width, all.size.height),
                             pixels(work.origin.x, top - NSMaxY(work), work.size.width, work.size.height)});
        }
        // None for a moment while screens change or the lid is closed.
        if (!found.empty()) known = std::move(found);
        else if (known.empty()) known.push_back({1, {0, 0, 1920, 1080}, {0, 0, 1920, 1080}});
    }
    return known;
}

std::optional<Screen> screenById(std::uint32_t id) {
    for (const auto& screen : screens())
        if (screen.id == id) return screen;
    return std::nullopt;
}

Screen screenAt(long x, long y) {
    const auto all = screens();
    return *std::ranges::min_element(all, {}, [&](const Screen& screen) {
        const auto& b = screen.bounds;
        return std::hypot(static_cast<double>(gap(x, b.left, b.right)), static_cast<double>(gap(y, b.top, b.bottom)));
    });
}

Screen screenAt(const ScreenRect& area) {
    const auto all = screens();
    const auto shared = [&](const Screen& screen) {
        const auto& b = screen.bounds;
        return static_cast<double>(std::max(0L, std::min(area.right, b.right) - std::max(area.left, b.left))) *
               static_cast<double>(std::max(0L, std::min(area.bottom, b.bottom) - std::max(area.top, b.top)));
    };
    const auto best = std::ranges::max_element(all, {}, shared);
    return shared(*best) > 0 ? *best : screenAt((area.left + area.right) / 2, (area.top + area.bottom) / 2);
}

ScreenPoint cursor() {
    const CGEventRef event = CGEventCreate(nullptr);
    if (!event) return {};
    const CGPoint at = CGEventGetLocation(event);
    CFRelease(event);
    const double scale = screenScale();
    return {std::lround(at.x * scale), std::lround(at.y * scale)};
}

std::uint32_t frontWindow() {
    @autoreleasepool {
        const pid_t app = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
        if (!app) return 0;
        const NSArray* windows = CFBridgingRelease(CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
        for (NSDictionary* window in windows)
            if ([window[(id)kCGWindowOwnerPID] intValue] == app && [window[(id)kCGWindowLayer] intValue] == 0)
                return [window[(id)kCGWindowNumber] unsignedIntValue];
        return 0;
    }
}

std::optional<ScreenRect> windowBounds(std::uint32_t window) {
    if (!window) return std::nullopt;
    @autoreleasepool {
        const NSArray* windows = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, window));
        CGRect bounds;
        if (!windows.count || !CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)windows[0][(id)kCGWindowBounds], &bounds))
            return std::nullopt;
        return pixels(bounds.origin.x, bounds.origin.y, bounds.size.width, bounds.size.height);
    }
}

} // namespace waifu::mac
