#include "mac/approval_testing.hpp"
#include "mac/screen.hpp"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include <sstream>

namespace waifu::mac::approval {

void act(const std::string& what) {
    std::istringstream words(what);
    std::string kind;
    words >> kind;
    NSWindow* prompt = nil;
    for (NSWindow* window in NSApp.windows)
        if (window.visible && [window.identifier isEqualToString:@"compAInionApproval"]) prompt = window;
    if (!prompt) return;
    const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    NSEvent* event = nil;
    if (kind == "picture") {
        std::string file;
        words >> file;
        NSView* view = prompt.contentView;
        NSBitmapImageRep* picture = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr pixelsWide:static_cast<NSInteger>(NSWidth(view.bounds)) pixelsHigh:static_cast<NSInteger>(NSHeight(view.bounds))
                                                                         bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
        [view.layer renderInContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:picture].CGContext];
        [[picture representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[NSString stringWithUTF8String:file.c_str()] atomically:YES];
        return;
    }
    if (kind == "down" || kind == "up") {
        double x = 0, y = 0;
        words >> x >> y;
        const NSPoint at{x / screenScale(), NSHeight(prompt.frame) - y / screenScale()};
        event = [NSEvent mouseEventWithType:kind == "down" ? NSEventTypeLeftMouseDown : NSEventTypeLeftMouseUp location:at modifierFlags:0
                                  timestamp:now windowNumber:prompt.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1];
    } else {
        int code = 13;
        std::string letters = "w";
        if (kind == "key") {
            letters.clear();
            words >> code >> letters;
        }
        NSString* text = [NSString stringWithUTF8String:letters.c_str()];
        event = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:kind == "close" ? NSEventModifierFlagCommand : 0
                                timestamp:now windowNumber:prompt.windowNumber context:nil characters:text charactersIgnoringModifiers:text
                                isARepeat:NO keyCode:static_cast<unsigned short>(code)];
        if (kind == "close") {
            [prompt.contentView performKeyEquivalent:event];
            return;
        }
    }
    [prompt sendEvent:event];
}

} // namespace waifu::mac::approval
