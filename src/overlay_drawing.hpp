#pragma once

// What the overlays that draw their own pixels share: a layered window's bitmap, the graphite look and its font.

#include "desktop_overlay.hpp"

#ifdef __APPLE__
#include "mac/overlay_names.hpp"
#include "mac/overlay_text.hpp"
#else
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace waifu {

#ifdef _WIN32
// The microphone meter never takes the mouse.
inline constexpr DWORD overlayStyles = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                                       WS_EX_NOACTIVATE | WS_EX_TOPMOST;
// WDA_EXCLUDEFROMCAPTURE (Windows 10 2004 and later): the window disappears from screenshots and
// recordings while staying visible on screen.
inline constexpr DWORD excludeFromCapture = 0x00000011;

[[noreturn]] inline void fail(const char* operation) {
    throw std::runtime_error(std::string(operation) + " (Windows error " + std::to_string(GetLastError()) + ")");
}
#endif

// How many of the overlays' pixels a pixel in the settings is. A Mac's screen may have two for each.
inline float pixelScale() {
#ifdef __APPLE__
    return mac::screenScale();
#else
    return 1.0f;
#endif
}

inline float smoothstep(float start, float end, float value) {
    const float t = std::clamp((value - start) / (end - start), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

struct OverlayPixel {
    std::uint8_t b{}, g{}, r{}, a{};
};
static_assert(sizeof(OverlayPixel) == 4);

inline float coverage(float distance, float scale = 1.0f) {
    return std::clamp(0.5f - distance * scale, 0.0f, 1.0f);
}

inline void composite(OverlayPixel& pixel, float red, float green, float blue, float alpha) {
    const float keep = 1.0f - alpha;
    pixel.r = static_cast<std::uint8_t>(red * alpha + pixel.r * keep);
    pixel.g = static_cast<std::uint8_t>(green * alpha + pixel.g * keep);
    pixel.b = static_cast<std::uint8_t>(blue * alpha + pixel.b * keep);
    pixel.a = static_cast<std::uint8_t>(255.0f * alpha + pixel.a * keep);
}

inline void paintGraphiteShell(OverlayPixel& pixel, float distance, float vertical, float scale, float opacity = 1.0f) {
    const float shadow = std::clamp(1.0f - (distance + 0.8f) / 4.0f, 0.0f, 1.0f);
    composite(pixel, 0, 0, 0, opacity * 0.24f * shadow * shadow);
    composite(pixel, 64, 64, 64, opacity * 0.82f * coverage(distance, scale));
    const float graphite = 10.0f + 11.0f * std::clamp(0.5f + vertical / 30.0f, 0.0f, 1.0f);
    composite(pixel, graphite, graphite, graphite, opacity * 0.98f * coverage(distance + 0.8f, scale));
}

inline constexpr int graphiteShadow = 4;

#ifdef _WIN32
// The typeface chosen for the thought bubble. Falls back to Windows' own when Inter can't be loaded.
const wchar_t* thoughtTypeface(int selection);
#endif

inline int thoughtBodyHeight(const ThoughtBubbleSettings& settings) {
    return settings.textSize + 4 + 2 * settings.padding;
}

inline int thoughtShadow(const ThoughtBubbleSettings& settings) {
    return settings.microphoneStyle ? graphiteShadow : 0;
}

// Headroom for the bubble at its default spot, before raising it.
inline int thoughtBaseHeadroom(const ThoughtBubbleSettings& settings) {
    return thoughtBodyHeight(settings) + settings.gap +
           (settings.microphoneStyle ? 2 * graphiteShadow : (settings.tail ? 18 : 0));
}

inline int thoughtHeadroom(const ThoughtBubbleSettings& settings) {
    return settings.enabled ? thoughtBaseHeadroom(settings) + std::max(settings.offsetY, 0) : 0;
}

inline int cardMarginPixels(const CardSettings& card) { return card.shadow ? 10 : 2; }

#ifdef _WIN32
struct LayeredBitmap {
    HDC dc{};
    HGDIOBJ original{};
    HBITMAP bitmap{};
    void* pixels{};
    SIZE size{};

    ~LayeredBitmap() {
        if (!dc) return;
        if (original) SelectObject(dc, original);
        if (bitmap) DeleteObject(bitmap);
        DeleteDC(dc);
    }

    void resize(LONG width, LONG height) {
        if (width == size.cx && height == size.cy) return;
        if (!dc) {
            dc = CreateCompatibleDC(nullptr);
            if (!dc) fail("Could not create the overlay device context");
        }
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        // OpenGL readback uses the same bottom-row-first order as a positive-height DIB.
        info.bmiHeader.biHeight = height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* replacementPixels{};
        const auto replacement = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &replacementPixels, nullptr, 0);
        if (!replacement) fail("Could not allocate the overlay bitmap");
        const auto previous = SelectObject(dc, replacement);
        if (!previous || previous == HGDI_ERROR) {
            DeleteObject(replacement);
            fail("Could not select the overlay bitmap");
        }
        if (bitmap) DeleteObject(bitmap);
        else original = previous;
        bitmap = replacement;
        pixels = replacementPixels;
        size = {width, height};
    }

    void present(HWND window, POINT position, BYTE opacity = 255) {
        POINT source{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, opacity, AC_SRC_ALPHA};
        if (!UpdateLayeredWindow(window, nullptr, &position, &size, dc, &source, 0, &blend, ULW_ALPHA)) {
            fail("Could not present the overlay");
        }
        if (!IsWindowVisible(window)) ShowWindow(window, SW_SHOWNOACTIVATE);
    }
};
#endif

} // namespace waifu
