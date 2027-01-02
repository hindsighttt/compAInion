#include "mac/approval_window.hpp"
#include "mac/screen.hpp"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <libproc.h>
#include <mutex>
#include <sys/proc.h>
#include <unistd.h>

namespace {

using namespace waifu::mac;
using namespace waifu::mac::approval;

CGFloat mainHeight() { return NSScreen.screens.count ? NSHeight(NSScreen.screens[0].frame) : 0; }

NSRect toPoints(const PixelRect& r) {
    const CGFloat s = screenScale();
    return NSMakeRect(r.left / s, mainHeight() - r.bottom / s, (r.right - r.left) / s, (r.bottom - r.top) / s);
}
PixelRect toPixels(NSRect r) {
    const CGFloat s = screenScale(), top = mainHeight();
    return {std::lround(NSMinX(r) * s), std::lround((top - NSMaxY(r)) * s), std::lround(NSMaxX(r) * s), std::lround((top - NSMinY(r)) * s)};
}

// The screen that shows most of it, or the nearest one.
NSScreen* screenOf(NSRect r) {
    NSScreen* best = nil;
    CGFloat most = 0, nearest = CGFLOAT_MAX;
    for (NSScreen* screen in NSScreen.screens) {
        const NSRect both = NSIntersectionRect(screen.frame, r);
        if (NSWidth(both) * NSHeight(both) > most) {
            most = NSWidth(both) * NSHeight(both);
            best = screen;
        }
    }
    if (best) return best;
    for (NSScreen* screen in NSScreen.screens) {
        const NSRect f = screen.frame;
        const CGFloat x = NSMidX(r), y = NSMidY(r);
        const CGFloat away = std::hypot(x - std::clamp(x, NSMinX(f), NSMaxX(f)), y - std::clamp(y, NSMinY(f), NSMaxY(f)));
        if (away < nearest) {
            nearest = away;
            best = screen;
        }
    }
    return best;
}

// Where the window in front is. Reading its place needs no permission, only its title would.
std::optional<NSRect> windowInFront() {
    const pid_t owner = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    if (owner <= 0) return std::nullopt;
    NSArray* windows = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
    for (NSDictionary* window in windows) {
        if ([window[(__bridge NSString*)kCGWindowOwnerPID] intValue] != owner || [window[(__bridge NSString*)kCGWindowLayer] intValue] != 0) continue;
        CGRect bounds{};
        if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)window[(__bridge NSString*)kCGWindowBounds], &bounds)) continue;
        return NSMakeRect(CGRectGetMinX(bounds), mainHeight() - CGRectGetMaxY(bounds), CGRectGetWidth(bounds), CGRectGetHeight(bounds));
    }
    return std::nullopt;
}

Key keyOf(NSEvent* event) {
    switch (event.keyCode) {
    case 53: return Key::Escape;
    case 48: return Key::Tab;
    case 36: case 76: return Key::Enter;
    case 49: return Key::Space;
    case 125: return Key::Down;
    case 126: return Key::Up;
    case 121: return Key::PageDown;
    case 116: return Key::PageUp;
    case 115: return Key::Home;
    case 119: return Key::End;
    default: break;
    }
    const bool command = (event.modifierFlags & (NSEventModifierFlagControl | NSEventModifierFlagCommand)) != 0;
    return command && [event.charactersIgnoringModifiers.lowercaseString isEqualToString:@"c"] ? Key::Copy : Key::None;
}

} // namespace

@interface CompanionApprovalPanel : NSPanel
@end
@implementation CompanionApprovalPanel
// A click on it brings the keyboard here, as on Windows. The app in front stays in front.
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return NO; }
- (NSRect)constrainFrameRect:(NSRect)frame toScreen:(NSScreen*)screen {
    (void)screen;
    return frame;
}
@end

@interface CompanionApprovalView : NSView
@property(nonatomic) std::function<void(const waifu::mac::approval::Event&)> happened;
@property(nonatomic) CGFloat titleBottom;
@property(nonatomic) long asker;
@end
@implementation CompanionApprovalView
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    (void)event;
    return YES;
}
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    for (NSTrackingArea* area in [self.trackingAreas copy]) [self removeTrackingArea:area];
    [self addTrackingArea:[[NSTrackingArea alloc] initWithRect:NSZeroRect
                                                       options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect
                                                         owner:self
                                                      userInfo:nil]];
}
- (NSPoint)fromTopLeft:(NSEvent*)event {
    const NSPoint at = [self convertPoint:event.locationInWindow fromView:nil];
    return NSMakePoint(at.x, NSHeight(self.bounds) - at.y);
}
- (void)pass:(Event::Kind)kind from:(NSEvent*)event {
    // The program that asks must not answer itself.
    if (kind == Event::Kind::Down || kind == Event::Kind::Up || kind == Event::Kind::Key) {
        if (const auto source = event.CGEvent) {
            const auto maker = static_cast<long>(CGEventGetIntegerValueField(source, kCGEventSourceUnixProcessID));
            if (maker != 0 && maker == self.asker) return;
        }
    }
    Event out;
    out.kind = kind;
    out.time = event.timestamp;
    if (kind != Event::Kind::Key) {
        const NSPoint at = [self fromTopLeft:event];
        const CGFloat s = screenScale();
        out.x = static_cast<float>(at.x * s);
        out.y = static_cast<float>(at.y * s);
        if (kind == Event::Kind::Wheel) {
            if (event.hasPreciseScrollingDeltas) out.pixels = static_cast<float>(event.scrollingDeltaY * s);
            else out.notches = static_cast<float>(event.scrollingDeltaY);
        }
    } else {
        out.key = keyOf(event);
        out.shift = (event.modifierFlags & NSEventModifierFlagShift) != 0;
        if (out.key == Key::None) return;
    }
    if (self.happened) self.happened(out);
}
- (void)mouseMoved:(NSEvent*)event { [self pass:Event::Kind::Move from:event]; }
- (void)mouseEntered:(NSEvent*)event { [self pass:Event::Kind::Move from:event]; }
- (void)mouseDragged:(NSEvent*)event { [self pass:Event::Kind::Move from:event]; }
- (void)mouseExited:(NSEvent*)event { [self pass:Event::Kind::Leave from:event]; }
- (void)mouseDown:(NSEvent*)event {
    if ([self fromTopLeft:event].y < self.titleBottom) { // The title is the handle to move it by.
        [self.window performWindowDragWithEvent:event];
        return;
    }
    [self pass:Event::Kind::Down from:event];
}
- (void)mouseUp:(NSEvent*)event { [self pass:Event::Kind::Up from:event]; }
- (void)scrollWheel:(NSEvent*)event { [self pass:Event::Kind::Wheel from:event]; }
- (void)keyDown:(NSEvent*)event { [self pass:Event::Kind::Key from:event]; }
- (BOOL)performKeyEquivalent:(NSEvent*)event {
    if (!(event.modifierFlags & NSEventModifierFlagCommand)) return NO;
    if ([event.charactersIgnoringModifiers.lowercaseString isEqualToString:@"w"]) { // Closes it, as Alt+F4 does.
        Event out;
        out.kind = Event::Kind::Close;
        out.time = event.timestamp;
        if (self.happened) self.happened(out);
        return YES;
    }
    if (keyOf(event) != Key::Copy) return NO;
    [self pass:Event::Kind::Key from:event];
    return YES;
}
@end

namespace waifu::mac::approval {

struct Window::State {
    CompanionApprovalPanel* panel = nil;
    NSPanel* back = nil;
    CompanionApprovalView* view = nil;
    CALayer *front = nil, *under = nil; // Core Animation takes new pictures from any thread, also while the main one is busy.
    std::function<void(const Event&)> happened;
    std::mutex mutex;
    bool closed = false;

    // On the main thread.
    void create() {
        if (panel) return;
        const auto prepare = [](NSPanel* window) {
            window.opaque = NO;
            window.backgroundColor = NSColor.clearColor;
            window.hasShadow = NO;
            window.hidesOnDeactivate = NO;
            window.releasedWhenClosed = NO;
            window.animationBehavior = NSWindowAnimationBehaviorNone;
            window.level = NSPopUpMenuWindowLevel;
            window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
                                        NSWindowCollectionBehaviorStationary;
        };
        constexpr auto style = NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel;
        back = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 10, 10) styleMask:style backing:NSBackingStoreBuffered defer:NO];
        prepare(back);
        back.ignoresMouseEvents = YES;
        NSView* shade = [NSView new];
        shade.layer = under;
        shade.wantsLayer = YES;
        back.contentView = shade;
        panel = [[CompanionApprovalPanel alloc] initWithContentRect:NSMakeRect(0, 0, 10, 10) styleMask:style backing:NSBackingStoreBuffered defer:NO];
        prepare(panel);
        panel.identifier = @"compAInionApproval";
        view = [CompanionApprovalView new];
        view.layer = front;
        view.wantsLayer = YES;
        auto* self = this; // The view is emptied before this is destroyed.
        view.happened = [self](const Event& event) { if (self->happened) self->happened(event); };
        panel.contentView = view;
        [panel makeFirstResponder:view];
    }
    void destroy() {
        view.happened = nullptr;
        if (back && panel) [panel removeChildWindow:back];
        [panel orderOut:nil];
        [back orderOut:nil];
        panel = nil;
        back = nil;
        view = nil;
    }
};

namespace {

// Runs work on the main thread and waits for it. Work that starts after a stop finds state->closed and does nothing.
bool onMain(std::stop_token stop, void (^work)(void)) {
    if (NSThread.isMainThread) {
        work();
        return true;
    }
    struct Wait {
        std::mutex mutex;
        std::condition_variable_any ready;
        bool done = false, given = false;
    };
    const auto wait = std::make_shared<Wait>();
    dispatch_async(dispatch_get_main_queue(), ^{
        {
            const std::lock_guard lock(wait->mutex);
            if (wait->given) return;
        }
        work();
        const std::lock_guard lock(wait->mutex);
        wait->done = true;
        wait->ready.notify_all();
    });
    std::unique_lock lock(wait->mutex);
    wait->ready.wait(lock, stop, [&] { return wait->done; });
    // A stop comes from the main thread, which waits for this one then. So work isn't running now.
    if (!wait->done) wait->given = true;
    return wait->done;
}

void setPicture(CALayer* layer, const Bitmap& bitmap, float opacity) {
    const auto row = static_cast<std::size_t>(bitmap.size.cx) * 4, rows = static_cast<std::size_t>(bitmap.size.cy);
    NSMutableData* data = [NSMutableData dataWithLength:row * rows];
    for (std::size_t y = 0; y < rows; ++y) // The top row first.
        std::copy_n(bitmap.memory.data() + (rows - 1 - y) * row, row, static_cast<std::uint8_t*>(data.mutableBytes) + y * row);
    const auto space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    const auto source = CGDataProviderCreateWithCFData((__bridge CFDataRef)data);
    const auto image = CGImageCreate(static_cast<std::size_t>(bitmap.size.cx), rows, 8, 32, row, space,
                                     static_cast<std::uint32_t>(kCGImageAlphaPremultipliedFirst) | static_cast<std::uint32_t>(kCGBitmapByteOrder32Little),
                                     source, nullptr, false, kCGRenderingIntentDefault);
    [CATransaction begin];
    CATransaction.disableActions = YES;
    layer.contents = (__bridge id)image;
    layer.opacity = opacity;
    [CATransaction commit];
    [CATransaction flush];
    CGImageRelease(image);
    CGDataProviderRelease(source);
    CGColorSpaceRelease(space);
}

} // namespace

Window::Window(std::function<void(const Event&)> happened) : state_(std::make_shared<State>()) {
    state_->happened = std::move(happened);
    for (CALayer* __strong* layer : {&state_->front, &state_->under}) {
        *layer = [CALayer layer];
        (*layer).contentsGravity = kCAGravityResize;
        (*layer).opacity = 0;
    }
}

Window::~Window() {
    const auto state = state_;
    if (NSThread.isMainThread) {
        state->closed = true;
        state->destroy();
        return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
        state->closed = true;
        state->destroy();
    });
}

std::optional<Surroundings> Window::look(std::stop_token stop, void* studio, std::optional<PixelRect> her) {
    const auto state = state_;
    const auto result = std::make_shared<Surroundings>();
    if (!onMain(stop, ^{
            if (state->closed) return;
            state->create();
            NSWindow* window = (__bridge NSWindow*)studio;
            result->scale = screenScale();
            result->still = NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
            NSScreen* screen = nil;
            if (her) {
                screen = screenOf(toPoints(*her));
            } else {
                const auto inFront = windowInFront();
                screen = inFront ? screenOf(*inFront) : window.screen;
                if (window && NSApp.active && window.visible && !window.miniaturized && (window.keyWindow || window.mainWindow))
                    result->studio = toPixels(window.frame), screen = window.screen ?: screen;
            }
            if (!screen) screen = NSScreen.screens.firstObject;
            result->work = toPixels(screen.visibleFrame);
        })) return std::nullopt;
    return *result;
}

std::optional<double> Window::show(std::stop_token stop, const Frame& place) {
    const Frame frame = place; // A block would only keep the reference.
    const auto state = state_;
    const auto when = std::make_shared<double>(0.0);
    if (!onMain(stop, ^{
            if (state->closed) return;
            state->create();
            state->view.titleBottom = frame.titleBottom / screenScale();
            state->view.asker = frame.asker;
            [state->panel setFrame:toPoints(frame.prompt) display:NO];
            [state->back setFrame:toPoints(frame.shadow) display:NO];
            state->panel.title = [NSString stringWithUTF8String:frame.title.c_str()] ?: @"compAInion"; // What a screen reader says.
            // Its child, so it always lies under it and moves with it.
            if (state->back.parentWindow != state->panel) [state->panel addChildWindow:state->back ordered:NSWindowBelow];
            [state->panel orderFrontRegardless];
            if (!NSApp.active) [NSApp requestUserAttention:NSInformationalRequest];
            *when = NSProcessInfo.processInfo.systemUptime;
        })) return std::nullopt;
    return *when;
}

void Window::drawPrompt(const Bitmap& bitmap, float opacity) { setPicture(state_->front, bitmap, opacity); }
void Window::drawShadow(const Bitmap& bitmap, float opacity) { setPicture(state_->under, bitmap, opacity); }

void Window::hide() {
    const auto state = state_;
    [CATransaction begin]; // At once, also while the main thread is busy.
    CATransaction.disableActions = YES;
    state->front.opacity = state->under.opacity = 0;
    [CATransaction commit];
    [CATransaction flush];
    dispatch_async(dispatch_get_main_queue(), ^{
        if (state->closed || !state->panel) return;
        [state->panel removeChildWindow:state->back];
        [state->back orderOut:nil];
        [state->panel orderOut:nil];
    });
}

void Window::pointer(bool hand) {
    dispatch_async(dispatch_get_main_queue(), ^{ [(hand ? NSCursor.pointingHandCursor : NSCursor.arrowCursor) set]; });
}

void Window::copy(const std::string& text) {
    dispatch_async(dispatch_get_main_queue(), ^{
        [NSPasteboard.generalPasteboard clearContents];
        [NSPasteboard.generalPasteboard setString:[NSString stringWithUTF8String:text.c_str()] ?: @"" forType:NSPasteboardTypeString];
    });
}

bool running(long process) {
    if (process <= 0 || process > INT32_MAX) return false;
    const auto id = static_cast<pid_t>(process);
    if (kill(id, 0) != 0 && errno != EPERM) return false;
    // One that ended but whose parent hasn't noticed yet still takes signals.
    proc_bsdinfo info{};
    errno = 0;
    if (proc_pidinfo(id, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) <= 0) return errno != ESRCH;
    return info.pbi_status != SZOMB;
}

} // namespace waifu::mac::approval
