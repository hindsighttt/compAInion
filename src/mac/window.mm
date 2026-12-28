#define GL_SILENCE_DEPRECATION
#include "window.hpp"

#include "files.hpp"

#import <Cocoa/Cocoa.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#define GLFW_EXPOSE_NATIVE_NSGL
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>

namespace {
bool reopened = false;
}

@interface WaifuReopen : NSObject
- (void)again:(id)sender;
- (void)event:(NSAppleEventDescriptor*)event reply:(NSAppleEventDescriptor*)reply;
@end
@implementation WaifuReopen
- (void)again:(id)sender { reopened = true; }
- (void)event:(NSAppleEventDescriptor*)event reply:(NSAppleEventDescriptor*)reply { reopened = true; }
@end

namespace waifu::mac {

void prepareApp(const std::filesystem::path& icon) {
    if (NSImage* image = [[NSImage alloc] initWithContentsOfFile:@(icon.c_str())]) NSApp.applicationIconImage = image;
    // Clicking the Dock icon asks this process. Opening the app again asks its launcher, which passes it on.
    static WaifuReopen* listener = [WaifuReopen new];
    [NSAppleEventManager.sharedAppleEventManager setEventHandler:listener andSelector:@selector(event:reply:)
                                                   forEventClass:kCoreEventClass andEventID:kAEReopenApplication];
    [NSDistributedNotificationCenter.defaultCenter addObserver:listener selector:@selector(again:) name:@"cc.compainion.app.reopen" object:nil
                                            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
}

void showInDock(bool shown) {
    const auto wanted = shown ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory;
    if (NSApp.activationPolicy != wanted) [NSApp setActivationPolicy:wanted];
}

void setPixelSize(GLFWwindow* window, int width, int height) {
    const double density = [glfwGetCocoaWindow(window) backingScaleFactor];
    glfwSetWindowSize(window, static_cast<int>(width / density), static_cast<int>(height / density));
}

bool takeReopened() { return std::exchange(reopened, false); }

namespace {
// Windows of normal apps, from any desktop: a hidden overlay or menu bar item sits on another layer.
template <class Each> void eachWindow(CGWindowListOption option, Each each) {
    NSArray* windows = CFBridgingRelease(CGWindowListCopyWindowInfo(option | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
    for (NSDictionary* window in windows)
        if ([window[(id)kCGWindowLayer] intValue] == 0 && [window[(id)kCGWindowAlpha] doubleValue] > 0) each(window);
}
} // namespace

std::vector<std::string> appsWithWindows() {
    std::vector<std::string> names;
    eachWindow(kCGWindowListOptionOnScreenOnly, [&](NSDictionary* window) {
        if ([window[(id)kCGWindowOwnerPID] intValue] == getpid()) return;
        // The name tools/mac_screen.py compares with.
        NSString* owner = window[(id)kCGWindowOwnerName];
        std::string name;
        for (const char* c = owner.UTF8String; c && *c; ++c) {
            if (static_cast<unsigned char>(*c) > 127) return; // Plain ASCII, as the allowlist file is.
            name += static_cast<char>(std::tolower(static_cast<unsigned char>(*c)));
        }
        if (!name.empty()) names.push_back(std::move(name));
    });
    return names;
}

std::vector<unsigned long> processesWithWindows() {
    std::vector<unsigned long> found;
    eachWindow(kCGWindowListOptionOnScreenOnly, [&](NSDictionary* window) { found.push_back([window[(id)kCGWindowOwnerPID] unsignedLongValue]); });
    return found;
}

namespace {
void show(GLFWwindow* context, GLFWwindow* place) {
    NSOpenGLContext* gl = glfwGetNSGLContext(context);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    [gl setView:[glfwGetCocoaWindow(place) contentView]];
#pragma clang diagnostic pop
    [gl update];
}
} // namespace

void lendWindow(GLFWwindow* window, GLFWwindow* spare) {
    show(window, spare);
    show(spare, window);
}
void returnWindow(GLFWwindow* window, GLFWwindow* spare) {
    show(spare, spare);
    show(window, window);
}
void showLent(GLFWwindow* spare) {
    NSOpenGLContext* gl = glfwGetNSGLContext(spare);
    [gl flushBuffer];
    [gl update]; // The window may have changed size, which GLFW only tells its own context.
}

bool clickWindow(const std::string& title, float x, float y) {
    for (NSWindow* window in NSApp.windows) {
        if (!window.visible || ![window.title isEqualToString:@(title.c_str())]) continue;
        const NSPoint point = NSMakePoint(x, window.frame.size.height - y);
        for (const auto type : {NSEventTypeLeftMouseDown, NSEventTypeLeftMouseUp})
            [window sendEvent:[NSEvent mouseEventWithType:type location:point modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime
                                             windowNumber:window.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]];
        return true;
    }
    return false;
}

} // namespace waifu::mac
