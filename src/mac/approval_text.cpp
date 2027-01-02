#include "mac/approval_text.hpp"

#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace waifu::mac::approval {
namespace {

// Owns one reference to a Core Foundation object.
template <class T>
class Ref {
public:
    Ref() = default;
    explicit Ref(T object) : object_(object) {}
    ~Ref() { if (object_) CFRelease(object_); }
    Ref(Ref&& other) noexcept : object_(std::exchange(other.object_, nullptr)) {}
    Ref& operator=(Ref&& other) noexcept {
        std::swap(object_, other.object_);
        return *this;
    }
    [[nodiscard]] T get() const { return object_; }
    explicit operator bool() const { return object_ != nullptr; }

private:
    T object_{};
};

std::shared_ptr<const void> load(const std::filesystem::path& file) {
    std::error_code ignored;
    if (!std::filesystem::is_regular_file(file, ignored)) return {};
    const auto& name = file.native();
    const Ref url(CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(name.data()), static_cast<CFIndex>(name.size()), false));
    const Ref found(url ? CTFontManagerCreateFontDescriptorsFromURL(url.get()) : nullptr);
    if (!found || CFArrayGetCount(found.get()) == 0) return {};
    return {CFRetain(CFArrayGetValueAtIndex(found.get(), 0)), [](const void* object) { CFRelease(object); }};
}

CGColorSpaceRef colors() {
    static const auto space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    return space;
}

void addBox(CGContextRef context, const Rect& box, float radius) {
    const float w = std::max(box.w, 0.0f), h = std::max(box.h, 0.0f), r = std::clamp(radius, 0.0f, std::min(w, h) * 0.5f);
    CGContextBeginPath(context);
    if (r > 0) {
        const auto path = CGPathCreateWithRoundedRect(CGRectMake(box.x, box.y, w, h), r, r, nullptr);
        CGContextAddPath(context, path);
        CGPathRelease(path);
    } else CGContextAddRect(context, CGRectMake(box.x, box.y, w, h));
}

} // namespace

struct FontData {
    Ref<CTFontRef> font;
    float size = 0.0f, line = 0.0f, baseline = 0.0f;
};

struct TextData {
    std::vector<Ref<CTLineRef>> lines; // Empty lines have none.
    std::vector<std::size_t> wideAt;   // For every UTF-16 unit, the character it belongs to.
    float line = 0.0f, baseline = 0.0f, width = 0.0f;
};

float heightOf(const TextData* layout) { return std::ceil(static_cast<float>(layout->lines.size()) * layout->line); }
float widthOf(const TextData* layout) { return std::ceil(layout->width); }

Fonts::Fonts(const std::filesystem::path& folder)
    : regular_(load(folder / "Geist-Regular.ttf")), medium_(load(folder / "Geist-Medium.ttf")), icons_(load(folder / "Icons.ttf")) {}

Font Fonts::font(Face face, float size, float line) const {
    auto data = std::make_shared<FontData>();
    data->size = size;
    const auto& own = face == Face::Regular ? regular_ : face == Face::Medium ? medium_ : icons_;
    if (face == Face::Mono) {
        // Menlo is wider than Consolas. At this size as many letters fit on a line, and they are as tall.
        data->font = Ref(CTFontCreateWithName(CFSTR("Menlo-Regular"), size * 0.913f, nullptr));
    } else if (own) {
        data->font = Ref(CTFontCreateWithFontDescriptor(static_cast<CTFontDescriptorRef>(own.get()), size, nullptr));
    } else {
        data->font = Ref(CTFontCreateUIFontForLanguage(face == Face::Medium ? kCTFontUIFontEmphasizedSystem : kCTFontUIFontSystem, size, nullptr));
    }
    if (!data->font) throw std::runtime_error("Could not use a font");
    // Centers the letters in the line, as browsers do.
    const auto ascent = static_cast<float>(CTFontGetAscent(data->font.get())), descent = static_cast<float>(CTFontGetDescent(data->font.get()));
    data->line = line;
    data->baseline = std::floor(line * 0.5f + (ascent - descent) * 0.5f);
    return {std::move(data), line};
}

TextLayout Fonts::layout(const Font& font, std::wstring_view text, float width, float tracking) const {
    auto out = std::make_shared<TextData>();
    out->line = font.data->line;
    out->baseline = font.data->baseline;
    std::vector<UniChar> units;
    units.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<std::uint32_t>(text[i]);
        if (c >= 0x10000) {
            units.push_back(static_cast<UniChar>(0xD800 + ((c - 0x10000) >> 10)));
            units.push_back(static_cast<UniChar>(0xDC00 + ((c - 0x10000) & 0x3FF)));
            out->wideAt.insert(out->wideAt.end(), 2, i);
        } else {
            units.push_back(static_cast<UniChar>(c));
            out->wideAt.push_back(i);
        }
    }
    const auto count = static_cast<CFIndex>(units.size());

    const CGFloat tab = 4 * font.data->size;
    const Ref noStops(CFArrayCreate(nullptr, nullptr, 0, &kCFTypeArrayCallBacks));
    const CFArrayRef stops = noStops.get();
    const CTParagraphStyleSetting settings[]{{kCTParagraphStyleSpecifierDefaultTabInterval, sizeof(tab), &tab},
                                             {kCTParagraphStyleSpecifierTabStops, sizeof(stops), &stops}};
    const Ref paragraph(CTParagraphStyleCreate(settings, 2));
    const CGFloat spacing = tracking;
    const Ref space(CFNumberCreate(nullptr, kCFNumberCGFloatType, &spacing));
    const void* names[]{kCTFontAttributeName, kCTParagraphStyleAttributeName, kCTForegroundColorFromContextAttributeName, kCTTrackingAttributeName};
    const void* values[]{font.data->font.get(), paragraph.get(), kCFBooleanTrue, space.get()};
    const Ref attributes(CFDictionaryCreate(nullptr, names, values, tracking == 0.0f ? 3 : 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    const Ref string(CFStringCreateWithCharacters(nullptr, units.data(), count));
    const Ref attributed(string ? CFAttributedStringCreate(nullptr, string.get(), attributes.get()) : nullptr);
    const Ref setter(attributed ? CTTypesetterCreateWithAttributedString(attributed.get()) : nullptr);
    if (!setter) throw std::runtime_error("Could not lay out the text");

    for (CFIndex start = 0; start <= count;) { // One paragraph at a time. A line break at the end starts one more line.
        const auto end = static_cast<CFIndex>(std::find(units.begin() + start, units.end(), UniChar{'\n'}) - units.begin());
        if (start == end) out->lines.emplace_back();
        for (CFIndex at = start; at < end;) {
            const CFIndex length = std::clamp(CTTypesetterSuggestLineBreak(setter.get(), at, std::max(width, 1.0f)), CFIndex{1}, end - at);
            Ref line(CTTypesetterCreateLine(setter.get(), CFRangeMake(at, length)));
            if (!line) throw std::runtime_error("Could not lay out the text");
            out->width = std::max(out->width, static_cast<float>(CTLineGetTypographicBounds(line.get(), nullptr, nullptr, nullptr)));
            out->lines.push_back(std::move(line));
            at += length;
        }
        start = end + 1;
    }
    return TextLayout(std::move(out));
}

void Bitmap::resize(long width, long height) {
    if (width == size.cx && height == size.cy) return;
    memory.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4, 0);
    pixels = memory.data();
    size = {width, height};
}

Painter::Painter(Bitmap& bitmap, float scale, bool clear) {
    const auto width = static_cast<std::size_t>(bitmap.size.cx), height = static_cast<std::size_t>(bitmap.size.cy);
    if (clear) std::ranges::fill(bitmap.memory, std::uint8_t{0});
    context_ = CGBitmapContextCreate(bitmap.pixels, width, height, 8, width * 4, colors(),
                                     static_cast<std::uint32_t>(kCGImageAlphaPremultipliedFirst) | static_cast<std::uint32_t>(kCGBitmapByteOrder32Little));
    if (!context_) throw std::runtime_error("Could not draw the prompt");
    // Core Graphics counts up from the last row, which is the top one here. So y already grows downwards, and only
    // the letters have to be turned over.
    CGContextScaleCTM(context_, scale, scale);
    CGContextSetTextMatrix(context_, CGAffineTransformMakeScale(1, -1));
    CGContextSetAllowsFontSmoothing(context_, false);
    CGContextSetShouldSmoothFonts(context_, false);
    CGContextSetShouldSubpixelPositionFonts(context_, true);
}
Painter::~Painter() { CGContextRelease(context_); }

void Painter::fill(const Rect& box, float radius, const Color& c) {
    addBox(context_, box, radius);
    CGContextSetRGBFillColor(context_, c[0], c[1], c[2], c[3]);
    CGContextFillPath(context_);
}
void Painter::outline(const Rect& box, float radius, float width, const Color& c) {
    addBox(context_, box, radius);
    CGContextSetRGBStrokeColor(context_, c[0], c[1], c[2], c[3]);
    CGContextSetLineWidth(context_, width);
    CGContextStrokePath(context_);
}
void Painter::fade(const Rect& box, const Color& c) {
    const CGFloat parts[]{c[0], c[1], c[2], 0, c[0], c[1], c[2], c[3], c[0], c[1], c[2], c[3]};
    const CGFloat places[]{0, 0.7, 1};
    const auto gradient = CGGradientCreateWithColorComponents(colors(), parts, places, 3);
    CGContextSaveGState(context_);
    CGContextClipToRect(context_, CGRectMake(box.x, box.y, box.w, box.h));
    CGContextDrawLinearGradient(context_, gradient, {box.x, box.y}, {box.x, box.y + box.h}, 0);
    CGContextRestoreGState(context_);
    CGGradientRelease(gradient);
}
void Painter::words(const TextData* layout, float x, float y, const Color& c, std::size_t dimUntil, const Color& dim) {
    CGContextSetRGBFillColor(context_, c[0], c[1], c[2], c[3]);
    const auto turned = CGAffineTransformMakeScale(1, -1);
    for (std::size_t i = 0; i < layout->lines.size(); ++i) {
        const auto line = layout->lines[i].get();
        if (!line) continue;
        const float baseline = y + layout->line * static_cast<float>(i) + layout->baseline;
        CGContextSetTextMatrix(context_, turned);
        CGContextSetTextPosition(context_, x, baseline);
        if (!dimUntil) {
            CTLineDraw(line, context_);
            continue;
        }
        const auto runs = CTLineGetGlyphRuns(line);
        for (CFIndex r = 0; r < CFArrayGetCount(runs); ++r) {
            const auto run = static_cast<CTRunRef>(CFArrayGetValueAtIndex(runs, r));
            const auto count = CTRunGetGlyphCount(run);
            std::vector<CFIndex> at(static_cast<std::size_t>(count));
            CTRunGetStringIndices(run, {0, count}, at.data());
            const auto dimmed = [&](CFIndex glyph) { return layout->wideAt[static_cast<std::size_t>(at[static_cast<std::size_t>(glyph)])] < dimUntil; };
            for (CFIndex from = 0; from < count;) {
                auto to = from + 1;
                while (to < count && dimmed(to) == dimmed(from)) ++to;
                const auto& ink = dimmed(from) ? dim : c;
                CGContextSetRGBFillColor(context_, ink[0], ink[1], ink[2], ink[3]);
                CGContextSetTextMatrix(context_, turned);
                CGContextSetTextPosition(context_, x, baseline);
                CTRunDraw(run, context_, {from, to - from});
                from = to;
            }
        }
    }
}
void Painter::clip(const Rect& box, float radius) {
    CGContextSaveGState(context_);
    addBox(context_, box, radius);
    CGContextClip(context_);
}
void Painter::enlarge(float size, float x, float y) {
    CGContextSaveGState(context_);
    CGContextTranslateCTM(context_, x, y);
    CGContextScaleCTM(context_, size, size);
    CGContextTranslateCTM(context_, -x, -y);
}
void Painter::restore() { CGContextRestoreGState(context_); }

std::wstring wide(std::string_view text) {
    std::wstring out;
    for (std::size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i++]);
        const int more = first < 0x80 ? 0 : first >> 5 == 6 ? 1 : first >> 4 == 14 ? 2 : first >> 3 == 30 ? 3 : -1;
        std::uint32_t c = more == 0 ? first : more < 0 ? 0xFFFD : first & (0x3Fu >> more);
        for (int left = more; left > 0; --left) {
            if (i >= text.size() || (static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) {
                c = 0xFFFD;
                break;
            }
            c = c << 6 | (static_cast<unsigned char>(text[i++]) & 0x3F);
        }
        if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 0xFFFD;
        out += static_cast<wchar_t>(c);
    }
    return out;
}
std::string narrow(std::wstring_view text) {
    std::string out;
    for (const auto wideCharacter : text) {
        const auto c = static_cast<std::uint32_t>(wideCharacter);
        const auto add = [&](std::uint32_t byte) { out += static_cast<char>(byte); };
        if (c < 0x80) add(c);
        else if (c < 0x800) add(0xC0 | c >> 6), add(0x80 | (c & 0x3F));
        else if (c < 0x10000) add(0xE0 | c >> 12), add(0x80 | (c >> 6 & 0x3F)), add(0x80 | (c & 0x3F));
        else add(0xF0 | c >> 18), add(0x80 | (c >> 12 & 0x3F)), add(0x80 | (c >> 6 & 0x3F)), add(0x80 | (c & 0x3F));
    }
    return out;
}

} // namespace waifu::mac::approval
