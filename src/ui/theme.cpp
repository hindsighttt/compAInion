#include "theme.hpp"

#include "widgets.hpp"

#include <cstdint>

namespace ui {

ThemeSettings themePreset(int index) {
    ThemeSettings t;
    const auto set = [](std::array<float, 3>& to, std::uint32_t hex) {
        to = {((hex >> 16) & 255) / 255.0f, ((hex >> 8) & 255) / 255.0f, (hex & 255) / 255.0f};
    };
    if (index == 1) { // Obsidian
        t.preset = 1;
        set(t.background, 0x070708);
        set(t.surface, 0x111114);
        set(t.panel, 0x15151a);
        set(t.control, 0x1f1f24);
        set(t.border, 0x25252c);
        set(t.accent, 0x3ba89c);
        set(t.text, 0xe8e8ed);
        set(t.textDim, 0x8e8e98);
        return t;
    }
    t.preset = 0;
    set(t.background, 0x000000);
    set(t.surface, 0x141314);
    set(t.panel, 0x1d1b1d);
    set(t.control, 0x2d2b2d);
    set(t.border, 0x282628);
    set(t.accent, 0xff7aa8);
    set(t.text, 0xfaf8f9);
    set(t.textDim, 0xa7a0a4);
    return t;
}

void applyTheme(const ThemeSettings& t) {
    derivePalette(toColor(t.accent), toColor(t.background), toColor(t.surface), toColor(t.panel),
                      toColor(t.text), toColor(t.textDim));
    if (t.preset == 0) return; // The design mixes its controls and lines from the text color.
    theme.controlRest = toColor(t.control);
    theme.controlHover = lerp(toColor(t.control), toColor(t.text), 0.08f);
    theme.line = toColor(t.border);
}

} // namespace ui
