#include "overlay_text.hpp"
#include "../desktop_overlay.hpp"
#include "system.hpp"

#import <AppKit/AppKit.h>
#import <CoreText/CoreText.h>

#include <algorithm>
#include <cmath>

namespace waifu::mac {
namespace {

CTFontDescriptorRef interFile() {
    static const CTFontDescriptorRef inter = [] () -> CTFontDescriptorRef {
        const auto path = executablePath().parent_path() / "assets" / "fonts" / "InterVariable.ttf";
        const NSURL* url = [NSURL fileURLWithPath:@(path.c_str())];
        const NSArray* found = CFBridgingRelease(CTFontManagerCreateFontDescriptorsFromURL((__bridge CFURLRef)url));
        return found.count ? (CTFontDescriptorRef)CFBridgingRetain(found[0]) : nullptr;
    }();
    return inter;
}

CTFontRef makeFont(int typeface, double size, bool medium) {
    if (typeface == ThoughtBubbleSettings::interTypeface && interFile()) {
        // Windows draws Inter as designed for 14 points at every size.
        NSDictionary* axes = @{@((unsigned)'wght') : @(medium ? 500 : 400), @((unsigned)'opsz') : @14};
        const CTFontDescriptorRef weighted = CTFontDescriptorCreateCopyWithAttributes(
            interFile(), (__bridge CFDictionaryRef) @{(id)kCTFontVariationAttribute : axes});
        const CTFontRef font = CTFontCreateWithFontDescriptor(weighted, size, nullptr);
        CFRelease(weighted);
        return font;
    }
    if (typeface == 1) return CTFontCreateWithName(CFSTR("Georgia"), size, nullptr);
    if (typeface == 2) return CTFontCreateWithName(CFSTR("Menlo-Regular"), size, nullptr);
    return (CTFontRef)CFBridgingRetain([NSFont systemFontOfSize:size weight:medium ? NSFontWeightMedium : NSFontWeightRegular]);
}

NSString* string(std::wstring_view text) {
    return [[NSString alloc] initWithBytes:text.data() length:text.size() * sizeof(wchar_t)
                                  encoding:NSUTF32LittleEndianStringEncoding] ?: @"";
}

NSAttributedString* attributed(std::wstring_view text, const void* font, BYTE shade = 255) {
    const id color = CFBridgingRelease(CGColorCreateGenericGray(shade / 255.0, 1));
    return [[NSAttributedString alloc] initWithString:string(text)
                                           attributes:@{(id)kCTFontAttributeName : (__bridge id)font,
                                                        (id)kCTForegroundColorAttributeName : color}];
}

id line(NSAttributedString* text) { return CFBridgingRelease(CTLineCreateWithAttributedString((CFAttributedStringRef)text)); }
double widthOf(id line) { return CTLineGetTypographicBounds((__bridge CTLineRef)line, nullptr, nullptr, nullptr); }

id shortened(id whole, double width, const void* font, bool always = false) {
    if (!always && widthOf(whole) <= width) return whole;
    const id dots = line(attributed(L"\u2026", font));
    const id cut = CFBridgingRelease(CTLineCreateTruncatedLine((__bridge CTLineRef)whole, width, kCTLineTruncationEnd,
                                                               (__bridge CTLineRef)dots));
    return cut ?: whole;
}

// Draws with y growing downwards into the bottom-up bitmap.
struct Canvas {
    CGContextRef context;
    double height;

    explicit Canvas(LayeredBitmap& bitmap) : height(static_cast<double>(bitmap.size.cy)) {
        const CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        context = CGBitmapContextCreate(bitmap.pixels, static_cast<std::size_t>(bitmap.size.cx),
                                        static_cast<std::size_t>(bitmap.size.cy), 8, static_cast<std::size_t>(bitmap.size.cx) * 4,
                                        space, static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedFirst) | kCGBitmapByteOrder32Little);
        CGColorSpaceRelease(space);
        if (!context) fail("Could not draw the overlay's text");
        CGContextSetAllowsFontSmoothing(context, false);
        CGContextSetShouldAntialias(context, true);
        // Core Graphics has its first row on top; here that is the bottom one.
        CGContextTranslateCTM(context, 0, height);
        CGContextScaleCTM(context, 1, -1);
        CGContextSetTextMatrix(context, CGAffineTransformIdentity);
    }
    ~Canvas() { CGContextRelease(context); }

    void draw(id line, double x, double baseline) const {
        CGContextSetTextPosition(context, x, height - baseline);
        CTLineDraw((__bridge CTLineRef)line, context);
    }
};

} // namespace

OverlayFont::OverlayFont(int typeface, float pixels, bool medium) : font_(makeFont(typeface, pixels, medium)) {
    const auto font = static_cast<CTFontRef>(font_);
    ascent_ = std::ceil(CTFontGetAscent(font));
    height_ = ascent_ + std::ceil(CTFontGetDescent(font));
}
OverlayFont::~OverlayFont() { CFRelease(font_); }

LONG OverlayFont::width(std::wstring_view text) const {
    @autoreleasepool {
        return text.empty() ? 0 : std::lround(widthOf(line(attributed(text, font_))));
    }
}

std::size_t OverlayFont::fit(std::wstring_view text, LONG width) const {
    @autoreleasepool {
        const NSAttributedString* whole = attributed(text, font_);
        const id setter = CFBridgingRelease(CTTypesetterCreateWithAttributedString((__bridge CFAttributedStringRef)whole));
        const auto units = CTTypesetterSuggestClusterBreak((__bridge CTTypesetterRef)setter, 0, static_cast<double>(width));
        // Characters beyond the first plane take two units of an NSString.
        std::size_t characters = 0;
        for (CFIndex unit = 0; unit < units && characters < text.size(); ++characters) unit += text[characters] > 0xFFFF ? 2 : 1;
        return characters;
    }
}

void OverlayFont::draw(LayeredBitmap& bitmap, std::wstring_view text, const RECT& area, bool centered, BYTE shade) const {
    if (text.empty()) return;
    @autoreleasepool {
        id text_ = line(attributed(text, font_, shade));
        double x = static_cast<double>(area.left);
        if (centered) {
            const auto room = static_cast<double>(area.right - area.left);
            text_ = shortened(text_, room, font_);
            x += std::max(0.0, std::floor((room - widthOf(text_)) / 2));
        }
        const double top = area.top + std::floor((area.bottom - area.top - height_) / 2);
        Canvas(bitmap).draw(text_, x, top + ascent_);
    }
}

void OverlayFont::drawWrapped(LayeredBitmap& bitmap, std::wstring_view text, const RECT& area) const {
    if (text.empty()) return;
    @autoreleasepool {
        const NSAttributedString* whole = attributed(text, font_);
        const id setter = CFBridgingRelease(CTTypesetterCreateWithAttributedString((__bridge CFAttributedStringRef)whole));
        const auto typesetter = (__bridge CTTypesetterRef)setter;
        const auto length = static_cast<CFIndex>(whole.length);
        const auto room = static_cast<double>(area.right - area.left);
        const Canvas canvas(bitmap);
        double top = static_cast<double>(area.top);
        for (CFIndex start = 0; start < length && top + height_ <= area.bottom; top += height_) {
            const auto count = std::max<CFIndex>(1, CTTypesetterSuggestLineBreak(typesetter, start, room));
            const bool last = top + 2 * height_ > area.bottom && start + count < length;
            id row = CFBridgingRelease(CTTypesetterCreateLine(typesetter, CFRangeMake(start, last ? length - start : count)));
            if (last) row = shortened(row, room, font_);
            canvas.draw(row, static_cast<double>(area.left), top + ascent_);
            start += count;
        }
    }
}

} // namespace waifu::mac
