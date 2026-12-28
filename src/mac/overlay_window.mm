#include "overlay_window.hpp"

#import <AppKit/AppKit.h>
#import <IOSurface/IOSurface.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <mutex>

using waifu::mac::OverlayCursor;
using waifu::mac::OverlayMouse;
using waifu::mac::OverlayWindow;

@interface CompainionOverlayPanel : NSPanel
@end
@implementation CompainionOverlayPanel
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
// She may stand partly outside the screen.
- (NSRect)constrainFrameRect:(NSRect)frame toScreen:(NSScreen*)screen { return frame; }
@end

@interface CompainionOverlayView : NSView {
@public
    std::weak_ptr<OverlayWindow::Impl> owner;
}
@end

namespace waifu::mac {
namespace {

// Runs now on the main thread, and otherwise soon. Never waits, so a thread can end while the main one waits for it.
void onMain(dispatch_block_t work) {
    if (NSThread.isMainThread) work();
    else dispatch_async(dispatch_get_main_queue(), work);
}

struct Release {
    void operator()(IOSurfaceRef surface) const { CFRelease(surface); }
};
using Surface = std::unique_ptr<std::remove_pointer_t<IOSurfaceRef>, Release>;

Surface makeSurface(int width, int height) {
    NSDictionary* description = @{
        (id)kIOSurfaceWidth : @(width), (id)kIOSurfaceHeight : @(height), (id)kIOSurfaceBytesPerElement : @4,
        (id)kIOSurfacePixelFormat : @((unsigned)'BGRA')};
    Surface surface(IOSurfaceCreate((CFDictionaryRef)description));
    if (!surface) throw std::runtime_error("Could not allocate the overlay's picture");
    // Colors mean on every screen what they do on a normal one.
    const CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (const CFPropertyListRef properties = CGColorSpaceCopyPropertyList(space)) {
        IOSurfaceSetValue(surface.get(), kIOSurfaceColorSpace, properties);
        CFRelease(properties);
    }
    CGColorSpaceRelease(space);
    return surface;
}

// macOS only lets the app in front choose the cursor. Without this she still works, with the plain arrow.
void allowBackgroundCursor() {
    static const bool done = [] {
        const auto connection = reinterpret_cast<int (*)()>(dlsym(RTLD_DEFAULT, "CGSMainConnectionID"));
        const auto set = reinterpret_cast<CGError (*)(int, int, CFStringRef, CFTypeRef)>(
            dlsym(RTLD_DEFAULT, "CGSSetConnectionProperty"));
        if (connection && set) set(connection(), connection(), CFSTR("SetsCursorInBackground"), kCFBooleanTrue);
        return true;
    }();
    (void)done;
}

NSCursor* cursorFor(OverlayCursor cursor) {
    switch (cursor) {
    case OverlayCursor::Arrow: return NSCursor.arrowCursor;
    case OverlayCursor::Hand: return NSCursor.pointingHandCursor;
    case OverlayCursor::ResizeHorizontal: return NSCursor.resizeLeftRightCursor;
    case OverlayCursor::ResizeVertical: return NSCursor.resizeUpDownCursor;
    case OverlayCursor::ResizeFalling:
    case OverlayCursor::ResizeRising:
        if (@available(macOS 15.0, *)) {
            return [NSCursor frameResizeCursorFromPosition:cursor == OverlayCursor::ResizeFalling
                                                               ? NSCursorFrameResizePositionTopLeft
                                                               : NSCursorFrameResizePositionTopRight
                                              inDirections:NSCursorFrameResizeDirectionsAll];
        }
        return NSCursor.crosshairCursor;
    }
    return NSCursor.arrowCursor;
}

} // namespace

struct OverlayWindow::Impl : std::enable_shared_from_this<OverlayWindow::Impl> {
    std::string title;
    Mouse mouse;
    bool overFullScreen;

    // The drawing thread's.
    CALayer* layer;
    std::array<Surface, 4> surfaces;
    std::size_t front = 0;
    int width = 0, height = 0;

    // Shared.
    std::atomic<bool> shown{false};
    mutable std::mutex mutex; // Of area and hits.
    ScreenRect area;
    IOSurfaceRef hits{}; // One of surfaces.

    // The main thread's.
    CompainionOverlayPanel* window;
    CompainionOverlayView* view;
    id moveMonitor;
    bool through = false, held = false, inside = false, closed = false;

    Impl(std::string name, Mouse handler, bool everywhere)
        : title(std::move(name)), mouse(std::move(handler)), overFullScreen(everywhere) {
        layer = [CALayer layer];
        layer.contentsGravity = kCAGravityResize;
        layer.opaque = NO;
        const NSNull* none = NSNull.null;
        layer.actions = @{@"contents" : none, @"opacity" : none, @"bounds" : none, @"position" : none,
                          @"onOrderIn" : none, @"onOrderOut" : none, @"contentsScale" : none};
    }

    void create() {
        if (window || closed) return;
        window = [[CompainionOverlayPanel alloc]
            initWithContentRect:NSMakeRect(0, 0, 1, 1)
                      styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                        backing:NSBackingStoreBuffered
                          defer:NO];
        window.title = @(title.c_str());
        window.releasedWhenClosed = NO;
        window.opaque = NO;
        window.backgroundColor = NSColor.clearColor;
        window.hasShadow = NO;
        window.hidesOnDeactivate = NO;
        window.level = NSStatusWindowLevel;
        window.animationBehavior = NSWindowAnimationBehaviorNone;
        window.excludedFromWindowsMenu = YES;
        window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorStationary |
                                    NSWindowCollectionBehaviorIgnoresCycle |
                                    (overFullScreen ? NSWindowCollectionBehaviorFullScreenAuxiliary : 0);
        window.ignoresMouseEvents = YES;
        view = [[CompainionOverlayView alloc] initWithFrame:NSMakeRect(0, 0, 1, 1)];
        view->owner = weak_from_this();
        view.layer = layer;
        view.wantsLayer = YES;
        window.contentView = view;
        if (!mouse) return;
        allowBackgroundCursor();
        [view addTrackingArea:[[NSTrackingArea alloc]
                                  initWithRect:NSZeroRect
                                       options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
                                               NSTrackingCursorUpdate | NSTrackingActiveAlways | NSTrackingInVisibleRect
                                         owner:view
                                      userInfo:nil]];
        // While clicks pass through, the mouse is another app's. Seeing it move there needs no permission.
        const std::weak_ptr<Impl> weak = weak_from_this();
        moveMonitor = [NSEvent addGlobalMonitorForEventsMatchingMask:NSEventMaskMouseMoved
                                                             handler:^(NSEvent*) {
                                                                 if (const auto self = weak.lock()) self->updateThrough();
                                                             }];
    }

    void close() {
        closed = true;
        mouse = nullptr;
        if (moveMonitor) [NSEvent removeMonitor:moveMonitor];
        moveMonitor = nil;
        [window orderOut:nil];
        [window close];
        window = nil;
        view = nil;
    }

    bool solidAt(ScreenPoint at) const {
        const std::lock_guard lock(mutex);
        if (!hits || at.x < area.left || at.x >= area.right || at.y < area.top || at.y >= area.bottom) return false;
        const auto x = static_cast<std::size_t>(at.x - area.left), y = static_cast<std::size_t>(at.y - area.top);
        if (x >= IOSurfaceGetWidth(hits) || y >= IOSurfaceGetHeight(hits)) return false;
        IOSurfaceLock(hits, kIOSurfaceLockReadOnly, nullptr);
        const auto* bytes = static_cast<const std::uint8_t*>(IOSurfaceGetBaseAddress(hits));
        const bool solid = bytes[y * IOSurfaceGetBytesPerRow(hits) + x * 4 + 3] != 0;
        IOSurfaceUnlock(hits, kIOSurfaceLockReadOnly, nullptr);
        return solid;
    }

    // Windows lets clicks on fully transparent pixels through by itself. Here the whole window does or does not take
    // the mouse, so that follows the pixel under it.
    void updateThrough() {
        if (!window || !mouse || held) return;
        const bool ignore = through || !shown || !solidAt(cursor());
        if (window.ignoresMouseEvents == ignore) return;
        window.ignoresMouseEvents = ignore;
        if (ignore) leave();
    }

    void leave() {
        if (!std::exchange(inside, false)) return;
        if (mouse) mouse({OverlayMouse::Kind::Leave});
        [NSCursor.arrowCursor set];
    }

    void place() {
        ScreenRect at;
        {
            const std::lock_guard lock(mutex);
            at = area;
        }
        const double scale = screenScale(), top = CGDisplayBounds(CGMainDisplayID()).size.height;
        const NSRect frame = NSMakeRect(at.left / scale, top - at.bottom / scale, (at.right - at.left) / scale,
                                        (at.bottom - at.top) / scale);
        if (!NSEqualRects(window.frame, frame)) [window setFrame:frame display:NO];
    }

    void send(OverlayMouse::Kind kind, NSEvent* event, float notches = 0) {
        // A copy: what it does may close the window.
        const auto handler = mouse;
        if (!handler) return;
        const NSPoint at = [view convertPoint:event.locationInWindow fromView:nil];
        const float scale = screenScale();
        const float x = static_cast<float>(at.x) * scale, y = static_cast<float>(view.bounds.size.height - at.y) * scale;
        handler({kind, x, y, notches});
        if (kind == OverlayMouse::Kind::Wheel || kind == OverlayMouse::Kind::Leave) return;
        if (view && !handler({OverlayMouse::Kind::Cursor, x, y})) [NSCursor.pointingHandCursor set];
    }
};

OverlayWindow::OverlayWindow(const std::string& title, Mouse mouse, bool overFullScreen)
    : impl_(std::make_shared<Impl>(title, std::move(mouse), overFullScreen)) {
    const auto self = impl_;
    onMain(^{ self->create(); });
}

OverlayWindow::~OverlayWindow() {
    const auto self = impl_;
    self->shown = false;
    onMain(^{ self->close(); });
}

void OverlayWindow::present(const void* pixels, int width, int height, long x, long y, float opacity, bool topDown) {
    @autoreleasepool {
        auto& self = *impl_;
        if (width <= 0 || height <= 0) return;
        const bool resized = width != self.width || height != self.height;
        // Not one that is still on screen: that would tear.
        std::size_t next = self.front;
        for (std::size_t i = 1; i < self.surfaces.size(); ++i) {
            next = (self.front + i) % self.surfaces.size();
            if (resized || !self.surfaces[next] || !IOSurfaceIsInUse(self.surfaces[next].get())) break;
        }
        auto surface = std::move(self.surfaces[next]);
        if (!surface || resized || IOSurfaceGetWidth(surface.get()) != static_cast<std::size_t>(width) ||
            IOSurfaceGetHeight(surface.get()) != static_cast<std::size_t>(height)) surface = makeSurface(width, height);
        IOSurfaceLock(surface.get(), 0, nullptr);
        auto* to = static_cast<std::uint8_t*>(IOSurfaceGetBaseAddress(surface.get()));
        const auto* from = static_cast<const std::uint8_t*>(pixels);
        const std::size_t row = static_cast<std::size_t>(width) * 4, stride = IOSurfaceGetBytesPerRow(surface.get());
        for (int line = 0; line < height; ++line)
            std::memcpy(to + stride * line, from + row * (topDown ? line : height - 1 - line), row);
        IOSurfaceUnlock(surface.get(), 0, nullptr);

        const ScreenRect area{x, y, x + width, y + height};
        bool moved;
        {
            const std::lock_guard lock(self.mutex);
            moved = area.left != self.area.left || area.top != self.area.top || area.right != self.area.right ||
                    area.bottom != self.area.bottom;
            self.area = area;
            self.surfaces[next] = std::move(surface);
            self.hits = self.surfaces[next].get();
        }
        self.front = next;
        self.width = width;
        self.height = height;
        const bool appears = !self.shown.exchange(true);
        const bool main = NSThread.isMainThread;
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        self.layer.contents = (__bridge id)self.hits;
        self.layer.opacity = std::clamp(opacity, 0.0f, 1.0f);
        const auto keep = impl_;
        const auto settle = ^{
            if (!keep->window) return;
            if (moved) keep->place();
            if (appears && keep->shown) [keep->window orderFrontRegardless];
            keep->updateThrough();
        };
        if (main) settle();
        [CATransaction commit];
        if (!main) {
            [CATransaction flush]; // This thread has no run loop that would do it.
            if (moved || appears) onMain(settle);
        }
    }
}

void OverlayWindow::move(long x, long y) {
    const auto self = impl_;
    {
        const std::lock_guard lock(self->mutex);
        auto& area = self->area;
        area = {x, y, x + area.right - area.left, y + area.bottom - area.top};
    }
    onMain(^{ if (self->window) self->place(); });
}

void OverlayWindow::raise() {
    const auto self = impl_;
    onMain(^{ if (self->shown) [self->window orderFrontRegardless]; });
}

void OverlayWindow::hide() {
    if (!impl_->shown.exchange(false)) return;
    const auto self = impl_;
    onMain(^{
        if (self->shown) return; // Shown again since.
        [self->window orderOut:nil];
        self->held = false;
        self->leave();
        self->updateThrough();
    });
}

bool OverlayWindow::visible() const { return impl_->shown; }

ScreenRect OverlayWindow::bounds() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->area;
}

void OverlayWindow::setMouseThrough(bool through) {
    const auto self = impl_;
    onMain(^{
        self->through = through;
        self->updateThrough();
    });
}

void OverlayWindow::setCursor(OverlayCursor cursor) {
    onMain(^{ [cursorFor(cursor) set]; });
}

void stayAwake() {
    static const id activity = [NSProcessInfo.processInfo
        beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
                          reason:@"She is on the desktop"];
    (void)activity;
}

} // namespace waifu::mac

@implementation CompainionOverlayView
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }
- (BOOL)shouldDelayWindowOrderingForEvent:(NSEvent*)event { return YES; }
- (void)press:(OverlayMouse::Kind)kind event:(NSEvent*)event {
    const auto self_ = owner.lock();
    if (!self_) return;
    [NSApp preventWindowOrdering];
    self_->held = true; // The drag stays hers wherever it goes.
    self_->inside = true;
    self_->send(kind, event);
}
- (void)release:(OverlayMouse::Kind)kind event:(NSEvent*)event {
    const auto self_ = owner.lock();
    if (!self_) return;
    self_->held = NSEvent.pressedMouseButtons != 0;
    self_->send(kind, event);
    self_->updateThrough();
}
- (void)moved:(NSEvent*)event {
    const auto self_ = owner.lock();
    if (!self_) return;
    self_->updateThrough();
    if (self_->window.ignoresMouseEvents) return;
    self_->inside = true;
    self_->send(OverlayMouse::Kind::Move, event);
}
- (void)mouseDown:(NSEvent*)event {
    // Control-click is a right click on a Mac.
    if (event.modifierFlags & NSEventModifierFlagControl) return [self press:OverlayMouse::Kind::RightDown event:event];
    const bool twice = event.clickCount > 0 && event.clickCount % 2 == 0;
    [self press:twice ? OverlayMouse::Kind::LeftDouble : OverlayMouse::Kind::LeftDown event:event];
}
- (void)mouseUp:(NSEvent*)event {
    if (event.modifierFlags & NSEventModifierFlagControl) [self release:OverlayMouse::Kind::RightUp event:event];
    [self release:OverlayMouse::Kind::LeftUp event:event];
    // The control key may have come up first.
    if (!(NSEvent.pressedMouseButtons & 2)) [self release:OverlayMouse::Kind::RightUp event:event];
}
- (void)rightMouseDown:(NSEvent*)event { [self press:OverlayMouse::Kind::RightDown event:event]; }
- (void)rightMouseUp:(NSEvent*)event { [self release:OverlayMouse::Kind::RightUp event:event]; }
- (void)mouseMoved:(NSEvent*)event { [self moved:event]; }
- (void)mouseDragged:(NSEvent*)event { [self moved:event]; }
- (void)rightMouseDragged:(NSEvent*)event { [self moved:event]; }
- (void)mouseEntered:(NSEvent*)event { [self moved:event]; }
- (void)cursorUpdate:(NSEvent*)event { [self moved:event]; }
- (void)mouseExited:(NSEvent*)event {
    if (const auto self_ = owner.lock(); self_ && !self_->held) self_->leave();
}
- (void)scrollWheel:(NSEvent*)event {
    const auto self_ = owner.lock();
    // Without the glide after the fingers let go, which would keep resizing her.
    if (!self_ || event.momentumPhase != NSEventPhaseNone || event.scrollingDeltaY == 0) return;
    // A wheel sends one event a notch, with a distance that depends on its speed. A trackpad sends points.
    double notches = event.hasPreciseScrollingDeltas ? event.scrollingDeltaY / 40.0
                                                     : std::copysign(1.0, event.scrollingDeltaY);
    if (event.isDirectionInvertedFromDevice) notches = -notches; // Away from the user is larger, as on Windows.
    self_->send(OverlayMouse::Kind::Wheel, event, static_cast<float>(notches));
}
@end
