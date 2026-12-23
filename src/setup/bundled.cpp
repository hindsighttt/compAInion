// The fonts inside the setup program, and what it leaves out of Studio's drawing kit.

#include "bundled.hpp"

#include "ui/kit.hpp"

#include <cstring>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace setup {

std::vector<char> bundledFile(const char* name) {
    // As numbered in setup.rc.
    static constexpr const char* names[]{"Geist-Regular.ttf", "Geist-Regular-Ext.ttf", "Geist-Medium.ttf", "Geist-Medium-Ext.ttf", "Geist-SemiBold.ttf",
                                         "Geist-SemiBold-Ext.ttf", "InstrumentSerif-Italic.ttf", "Icons.ttf", "kerning.bin"};
    for (int i = 0; i < static_cast<int>(std::size(names)); ++i) {
        if (std::strcmp(names[i], name) != 0) continue;
        const HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(100 + i), RT_RCDATA);
        const auto* bytes = found ? static_cast<const char*>(LockResource(LoadResource(nullptr, found))) : nullptr;
        return bytes ? std::vector<char>(bytes, bytes + SizeofResource(nullptr, found)) : std::vector<char>{};
    }
    return {};
}

} // namespace setup

namespace ui { // Setup shows no pictures and fades nothing as a whole, so it needs no OpenGL.
unsigned pictureTexture(const std::filesystem::path&, float) { return 0; }
unsigned gradientTexture(const std::array<Color, 3>&, float) { return 0; }
void wholeReset() {}
void wholeBegin(const ImDrawList*, const ImDrawCmd*) {}
void wholeEnd(const ImDrawList*, const ImDrawCmd*) {}
} // namespace ui
