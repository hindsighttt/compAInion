#pragma once

// The overlays' text, drawn white on black into a bitmap that then says how much ink each pixel gets. Sizes and places
// follow what GDI does on Windows.

#include "overlay_names.hpp"

#include <string_view>

namespace waifu::mac {

class OverlayFont {
public:
    // typeface as in ThoughtBubbleSettings. pixels is the size of an em.
    OverlayFont(int typeface, float pixels, bool medium);
    ~OverlayFont();
    OverlayFont(const OverlayFont&) = delete;
    OverlayFont& operator=(const OverlayFont&) = delete;

    [[nodiscard]] LONG width(std::wstring_view text) const;
    [[nodiscard]] std::size_t fit(std::wstring_view text, LONG width) const; // How many characters fit.
    // One line in the vertical middle of area. Centered text that is too long ends in an ellipsis.
    void draw(LayeredBitmap& bitmap, std::wstring_view text, const RECT& area, bool centered, BYTE shade = 255) const;
    // As many lines as area is high. The last one ends in an ellipsis when there is more.
    void drawWrapped(LayeredBitmap& bitmap, std::wstring_view text, const RECT& area) const;

private:
    const void* font_; // A CTFont.
    double ascent_, height_;
};

} // namespace waifu::mac
