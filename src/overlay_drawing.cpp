// How she looks in Corner Peek and card mode, and her thought bubble. All of it is drawn pixel by pixel.

#include "overlay_drawing.hpp"
#ifdef __APPLE__
#include "wide_text.hpp"
#endif

#include <array>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>

namespace waifu {

#ifdef _WIN32
const wchar_t* thoughtTypeface(int selection) {
    constexpr const wchar_t* systemFaces[] = {L"Segoe UI", L"Georgia", L"Consolas"};
    if (selection != ThoughtBubbleSettings::interTypeface) {
        return systemFaces[std::clamp(selection, 0, static_cast<int>(std::size(systemFaces)) - 1)];
    }

    struct PrivateInter {
        std::filesystem::path path;
        bool loaded{};

        PrivateInter() {
            std::wstring module(32768, L'\0');
            const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
            if (!length || length == module.size()) return;
            module.resize(length);
            path = std::filesystem::path(module).parent_path() / "assets" / "fonts" / "InterVariable.ttf";
            loaded = AddFontResourceExW(path.c_str(), FR_PRIVATE, nullptr) > 0;
        }

        ~PrivateInter() {
            if (loaded) RemoveFontResourceExW(path.c_str(), FR_PRIVATE, nullptr);
        }
    };
    static const PrivateInter inter;
    return inter.loaded ? L"Inter" : systemFaces[0];
}
#endif

namespace {

// The falloff goes straight to pow, so the whole slider range, below one included, takes effect.
// The floor matches the slider minimum and keeps a stray tiny or negative value from collapsing the curve.
float falloffExponent(float falloff) {
    return std::max(falloff, 0.25f);
}

int scaled(int value, float scale) { return static_cast<int>(static_cast<float>(value) * scale); }

int thoughtWidth(const ThoughtBubbleSettings& settings, int surfaceWidth, float scale = 1.0f) {
    return std::min(surfaceWidth * settings.widthPercent / 100, surfaceWidth - 2 * scaled(thoughtShadow(settings), scale));
}

// The bubble body in bottom-up rows of the whole overlay, as the layered bitmap stores them.
struct ThoughtGeometry {
    int left;
    int bottom;
    int width;
    int body;
    int shadow;
};

std::optional<ThoughtGeometry> thoughtGeometry(int surfaceWidth, int surfaceHeight, int portraitSize,
                                               const ThoughtBubbleSettings& settings, float scale = 1.0f) {
    const int headroom = surfaceHeight - portraitSize;
    if (headroom <= 0 || !settings.enabled) return std::nullopt;
    const int shadow = scaled(thoughtShadow(settings), scale);
    const int width = thoughtWidth(settings, surfaceWidth, scale);
    const int body = scaled(thoughtBodyHeight(settings), scale);
    // Raising the bubble grows the headroom, so it stays at the top. Lowering it draws over the portrait. A
    // bubble left at or above its default spot is hidden when the screen is too short to fit it above her.
    if (width <= 0 || surfaceHeight < body + 2 * shadow || (settings.offsetY >= 0 && headroom < body + 2 * shadow))
        return std::nullopt;
    const int left = std::clamp((surfaceWidth - width) / 2 + scaled(settings.offsetX, scale), shadow, surfaceWidth - width - shadow);
    const int bottom = std::clamp(surfaceHeight - body - shadow + scaled(std::min(settings.offsetY, 0), scale),
                                  shadow, surfaceHeight - body - shadow);
    return ThoughtGeometry{left, bottom, width, body, shadow};
}

} // namespace

void DesktopOverlay::composeCornerBackground(Surface surface, const DesktopPresentation& presentation) {
    auto* pixel = static_cast<std::uint8_t*>(surface.pixels);
    // Both the OpenGL readback and the layered bitmap store the bottom row first.
    for (int y = 0; y < surface.height; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(std::max(1, surface.height - 1));
        const float vertical = 2.0f * v - 1.0f;
        const float bottomFade = presentation.portraitBottomFade > 0.0f
            ? smoothstep(0.0f, presentation.portraitBottomFade, v) : 1.0f;
        for (int x = 0; x < surface.width; ++x, pixel += 4) {
            const float horizontal = 2.0f * static_cast<float>(x) /
                                     static_cast<float>(std::max(1, surface.width - 1)) - 1.0f;
            const float radius = std::sqrt(horizontal * horizontal + vertical * vertical);
            if (radius >= 1.0f) {
                std::fill_n(pixel, 4, std::uint8_t{0});
                continue;
            }
            const float portrait = bottomFade * (1.0f - smoothstep(0.86f, 1.0f, radius));
            const float foregroundAlpha = pixel[3] * portrait;
            // Larger gradients fill the canvas without leaving a hard edge at its boundary.
            const float haloScale = presentation.gradientSize > 1.0f
                ? std::lerp(presentation.gradientSize, 1.0f, radius) : presentation.gradientSize;
            const float haloRadius = radius / haloScale;
            const float haloAlpha = (1.0f - std::pow(smoothstep(1.0f - presentation.feather, 1.0f, haloRadius),
                                                      falloffExponent(presentation.gradientAlphaFalloff))) *
                                    presentation.opacity * (255.0f - foregroundAlpha);
            const float blend = std::pow(smoothstep(0.0f, 1.0f, haloRadius),
                                         falloffExponent(presentation.gradientColorFalloff));
            pixel[3] = static_cast<std::uint8_t>(std::lround(foregroundAlpha + haloAlpha));
            for (int channel = 0; channel < 3; ++channel) {
                const float color = std::lerp(presentation.centerColor[2 - channel],
                                              presentation.edgeColor[2 - channel], blend);
                pixel[channel] = std::min(pixel[3], static_cast<std::uint8_t>(
                    std::lround(pixel[channel] * portrait + color * haloAlpha)));
            }
        }
    }
}

int DesktopOverlay::cardMargin(const CardSettings& card) { return cardMarginPixels(card); }

void DesktopOverlay::composeCard(Surface surface, const CardSettings& card) {
    const int margin = cardMarginPixels(card);
    // Distances are in the settings' pixels. Only the edges' softness follows the surface's own.
    const float scale = surface.pixelScale;
    const float width = static_cast<float>(surface.width) / scale;
    const float height = static_cast<float>(surface.height) / scale;
    const float halfWidth = width * 0.5f - margin;
    const float halfHeight = height * 0.5f - margin;
    auto* pixels = static_cast<OverlayPixel*>(surface.pixels);
    if (halfWidth < 2.0f || halfHeight < 2.0f) {
        std::fill_n(reinterpret_cast<std::uint8_t*>(pixels), static_cast<std::size_t>(surface.width) * surface.height * 4,
                    std::uint8_t{0});
        return;
    }
    const float radius = std::min({static_cast<float>(card.rounding), halfWidth, halfHeight});
    const float inset = static_cast<float>(card.padding);
    const float innerHalfWidth = std::max(halfWidth - inset, 1.0f);
    const float innerHalfHeight = std::max(halfHeight - inset, 1.0f);
    const float innerRadius = std::clamp(radius - inset, 0.0f, std::min(innerHalfWidth, innerHalfHeight));
    const auto roundedBox = [](float x, float y, float boxWidth, float boxHeight, float corner) {
        const float qx = std::abs(x) - boxWidth + corner;
        const float qy = std::abs(y) - boxHeight + corner;
        return std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - corner;
    };
    const auto toByte = [](float value) { return static_cast<std::uint8_t>(std::clamp(std::lround(value), 0L, 255L)); };
    constexpr float shadowReach = 10.0f;

    // Both the OpenGL readback and the layered bitmap store the bottom row first.
    for (int row = 0; row < surface.height; ++row) {
        const float y = (static_cast<float>(row) + 0.5f) / scale - height * 0.5f;
        for (int column = 0; column < surface.width; ++column) {
            const float x = (static_cast<float>(column) + 0.5f) / scale - width * 0.5f;
            auto& pixel = pixels[static_cast<std::size_t>(row) * surface.width + column];
            const float outer = roundedBox(x, y, halfWidth, halfHeight, radius);
            if (outer > shadowReach) {
                pixel = {};
                continue;
            }
            const OverlayPixel portrait = pixel; // The rendered figure: premultiplied, transparent around her.
            pixel = {};
            if (card.shadow) {
                const float spread = std::clamp(1.0f - (outer + 0.8f) / shadowReach, 0.0f, 1.0f);
                composite(pixel, 0, 0, 0, 0.38f * spread * spread);
            }
            if (card.graphite) {
                // The microphone overlay's shell: a pale graphite rim around a slightly lighter-at-the-bottom fill.
                composite(pixel, 64, 64, 64, 0.82f * coverage(outer, scale));
                const float tone = 10.0f + 11.0f * std::clamp(0.5f - y / (2.0f * halfHeight), 0.0f, 1.0f);
                composite(pixel, tone, tone, tone, 0.98f * coverage(outer + 0.8f, scale));
            } else {
                composite(pixel, card.border[0] * 255.0f, card.border[1] * 255.0f, card.border[2] * 255.0f,
                          coverage(outer, scale));
                composite(pixel, card.frame[0] * 255.0f, card.frame[1] * 255.0f, card.frame[2] * 255.0f,
                          coverage(outer + static_cast<float>(card.borderWidth), scale));
            }
            const float inner = roundedBox(x, y, innerHalfWidth, innerHalfHeight, innerRadius);
            const float mount = coverage(inner, scale);
            composite(pixel, card.backdrop[0] * 255.0f, card.backdrop[1] * 255.0f, card.backdrop[2] * 255.0f,
                      card.backdropOpacity * mount);
            // The figure over the backdrop, cut off by the inner frame like a picture in a mount.
            const float figure = portrait.a / 255.0f * mount;
            const float keep = 1.0f - figure;
            pixel.b = toByte(portrait.b * mount + pixel.b * keep);
            pixel.g = toByte(portrait.g * mount + pixel.g * keep);
            pixel.r = toByte(portrait.r * mount + pixel.r * keep);
            pixel.a = toByte(255.0f * figure + pixel.a * keep);
            if (card.innerOutline && card.padding > 0) {
                const float ring = coverage(std::abs(inner) - 0.5f, scale);
                if (card.graphite) composite(pixel, 78, 78, 78, 0.55f * ring);
                else composite(pixel, card.border[0] * 255.0f, card.border[1] * 255.0f, card.border[2] * 255.0f,
                               0.8f * ring);
            }
            if (card.opacity < 1.0f) {
                pixel.b = toByte(pixel.b * card.opacity);
                pixel.g = toByte(pixel.g * card.opacity);
                pixel.r = toByte(pixel.r * card.opacity);
                pixel.a = toByte(pixel.a * card.opacity);
            }
        }
    }
}

void DesktopOverlay::composeThoughtBubble(Surface surface, int portraitSize, const ThoughtBubbleSettings& settings,
                                         std::string_view thought) {
    const int headroom = surface.height - portraitSize;
    if (headroom <= 0) return;
    auto* rows = static_cast<std::uint8_t*>(surface.pixels) +
                 static_cast<std::size_t>(portraitSize) * surface.width * 4;
    std::fill_n(rows, static_cast<std::size_t>(headroom) * surface.width * 4, std::uint8_t{0});
    if (thought.empty()) return;
    const float scale = surface.pixelScale;
    const auto geometry = thoughtGeometry(surface.width, surface.height, portraitSize, settings, scale);
    if (!geometry) return;

    const auto [left, bottom, width, body, shadow] = *geometry;
    const bool activityDots = settings.microphoneStyle && settings.tail && static_cast<float>(width) >= (2 * settings.padding + 52) * scale;
    const int padding = scaled(settings.padding, scale);
    const int textInset = scaled(settings.padding + (activityDots ? 21 : 0), scale);
    if (width <= padding + textInset) return;
    // Like the card, in the settings' pixels.
    const float halfWidth = width * 0.5f / scale;
    const float halfHeight = body * 0.5f / scale;
    const float radius = std::min({settings.microphoneStyle ? halfHeight : static_cast<float>(settings.rounding),
                                   halfWidth, halfHeight});

    struct TextMask {
        LayeredBitmap bitmap;
        ThoughtBubbleSettings style;
        std::string text;
    };
    static thread_local TextMask mask;
    // Moving the bubble does not change its text, so dragging does not redraw the mask.
    auto maskStyle = settings;
    maskStyle.offsetX = maskStyle.offsetY = 0;
    if (mask.bitmap.size.cx != width || mask.bitmap.size.cy != body || mask.style != maskStyle || mask.text != thought) {
        mask.bitmap.resize(width, body);
        std::fill_n(static_cast<std::uint8_t*>(mask.bitmap.pixels), static_cast<std::size_t>(width) * body * 4,
                    std::uint8_t{0});
#ifdef __APPLE__
        const mac::OverlayFont font(settings.typeface, static_cast<float>(settings.textSize) * scale, false);
        font.draw(mask.bitmap, wide(thought), {textInset, 0, width - padding, body}, true);
#else
        const auto font = CreateFontW(-settings.textSize, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                     DEFAULT_PITCH, thoughtTypeface(settings.typeface));
        const auto previousFont = font ? SelectObject(mask.bitmap.dc, font) : nullptr;
        SetBkMode(mask.bitmap.dc, TRANSPARENT);
        SetTextColor(mask.bitmap.dc, RGB(255, 255, 255));
        RECT area{textInset, 0, width - settings.padding, body};
        DrawTextA(mask.bitmap.dc, thought.data(), static_cast<int>(thought.size()), &area,
                  DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        GdiFlush();
        if (previousFont) SelectObject(mask.bitmap.dc, previousFont);
        if (font) DeleteObject(font);
#endif
        mask.style = maskStyle;
        mask.text = thought;
    }

    const auto* textPixels = static_cast<const std::uint8_t*>(mask.bitmap.pixels);
    auto* pixels = static_cast<std::uint8_t*>(surface.pixels);
    // Premultiplied "over": the same as replacing the cleared headroom, and keeps the portrait under a lowered bubble.
    const auto blend = [](std::uint8_t* pixel, std::array<float, 4> source) {
        const float keep = 1.0f - source[3] / 255.0f;
        for (int c = 0; c < 4; ++c)
            pixel[c] = static_cast<std::uint8_t>(std::clamp(std::lround(source[c] + pixel[c] * keep), 0L, 255L));
    };
    // The custom style's thought dots hang up to 17 pixels below the body.
    const int firstRow = std::max(0, bottom - shadow - scaled(18, scale));
    const int lastRow = std::min(surface.height, bottom + body + shadow);
    for (int y = firstRow; y < lastRow; ++y) {
        for (int x = left - shadow; x < left + width + shadow; ++x) {
            const float dx = (x - left + 0.5f) / scale - halfWidth;
            const float dy = (y - bottom + 0.5f) / scale - halfHeight;
            const float qx = std::abs(dx) - halfWidth + radius;
            const float qy = std::abs(dy) - halfHeight + radius;
            float distance = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) +
                             std::min(std::max(qx, qy), 0.0f) - radius;
            if (!settings.microphoneStyle && settings.tail && y < bottom) {
                const float below = (y - bottom) / scale;
                distance = std::min({distance, std::hypot(dx + 4.0f, below + 6.0f) - 3.8f,
                                               std::hypot(dx + 8.0f, below + 14.0f) - 2.4f});
            }
            const float textAlpha = y >= bottom && y < bottom + body && x >= left && x < left + width
                ? textPixels[((y - bottom) * width + x - left) * 4] / 255.0f : 0.0f;
            auto* pixel = pixels + (static_cast<std::size_t>(y) * surface.width + x) * 4;
            if (settings.microphoneStyle) {
                OverlayPixel graphite;
                paintGraphiteShell(graphite, distance, dy, scale, settings.opacity);
                const float dotX = (x - left + 0.5f) / scale - std::max(settings.padding, 10) - 6.0f;
                if (activityDots && std::abs(dotX) < 6.0f && std::abs(dy) < 6.0f) {
                    constexpr float spacing = 3.6f;
                    const float dot = coverage(std::hypot(std::remainder(dotX, spacing), std::remainder(dy, spacing)) - 1.0f, scale);
                    composite(graphite, 220, 220, 220, dot * (1.0f - 0.09f * std::abs(dotX)));
                }
                composite(graphite, settings.text[0] * 255.0f, settings.text[1] * 255.0f,
                          settings.text[2] * 255.0f, textAlpha);
                blend(pixel, {static_cast<float>(graphite.b), static_cast<float>(graphite.g),
                              static_cast<float>(graphite.r), static_cast<float>(graphite.a)});
                continue;
            }
            const float outer = coverage(distance, scale) * settings.opacity;
            const float fill = coverage(distance + std::min(static_cast<float>(settings.borderWidth), halfHeight), scale) * settings.opacity;
            std::array<float, 4> source{};
            for (int c = 0; c < 3; ++c) {
                const int rgb = 2 - c;
                const float base = fill * settings.background[rgb] + (outer - fill) * settings.border[rgb];
                source[c] = static_cast<float>(std::lround(255.0f * std::lerp(base, settings.text[rgb], textAlpha)));
            }
            source[3] = static_cast<float>(std::lround(255.0f * std::lerp(outer, 1.0f, textAlpha)));
            blend(pixel, source);
        }
    }
}

std::optional<DesktopOverlay::BubbleBounds> DesktopOverlay::thoughtBubbleBounds(int width, int height, int portraitSize,
                                                                               const ThoughtBubbleSettings& settings) {
    const auto geometry = thoughtGeometry(width, height, portraitSize, settings);
    if (!geometry) return std::nullopt;
    return BubbleBounds{geometry->left, height - geometry->bottom - geometry->body, geometry->width, geometry->body};
}

void DesktopOverlay::clampThoughtOffset(ThoughtBubbleSettings& settings, int portraitSize) {
    const int shadow = thoughtShadow(settings);
    const int sideRoom = std::max(0, (portraitSize - thoughtWidth(settings, portraitSize)) / 2 - shadow);
    settings.offsetX = std::clamp(settings.offsetX, -std::min(sideRoom, ThoughtBubbleSettings::maxOffsetX),
                                  std::min(sideRoom, ThoughtBubbleSettings::maxOffsetX));
    // At the lowest spot the bubble's shadow touches the bottom of the overlay.
    const int lowest = std::max(0, portraitSize + thoughtBaseHeadroom(settings) - thoughtBodyHeight(settings) - 2 * shadow);
    settings.offsetY = std::clamp(settings.offsetY, -std::min(lowest, ThoughtBubbleSettings::maxLower),
                                  ThoughtBubbleSettings::maxRaise);
}

} // namespace waifu
