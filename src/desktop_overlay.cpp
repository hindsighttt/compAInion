#include "desktop_overlay.hpp"
#include "microphone_meter.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <timeapi.h>
#include <windowsx.h>

#define GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_NATIVE_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

namespace waifu {
namespace {

constexpr wchar_t windowClass[] = L"WaifuAI.DesktopOverlay";
constexpr UINT trayMessage = WM_APP + 1;
constexpr int peekHotkeyId = 1;
constexpr int dictationHotkeyId = 2;
constexpr int altMaskKey = 0xE8; // A virtual key Windows leaves unassigned.
constexpr UINT_PTR menuTimerId = 1;
// The microphone meter never takes the mouse.
constexpr DWORD overlayStyles = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                                WS_EX_NOACTIVATE | WS_EX_TOPMOST;
// Cissia's window takes the mouse only on her visible pixels: per-pixel alpha hit testing passes clicks
// on the transparent area through to whatever is underneath. It never takes keyboard focus.
constexpr DWORD avatarStyles = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
// WDA_EXCLUDEFROMCAPTURE (Windows 10 2004 and later): the window disappears from screenshots and
// recordings while staying visible on screen.
constexpr DWORD excludeFromCapture = 0x00000011;
constexpr float minimumScale = 0.35f;
constexpr float maximumScale = 2.5f;

[[noreturn]] void fail(const char* operation) {
    throw std::runtime_error(std::string(operation) + " (Windows error " + std::to_string(GetLastError()) + ")");
}

bool down(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }

HKL foregroundKeyboardLayout() {
    return GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
}

int virtualKey(int key, HKL layout) {
    if (key >= GLFW_KEY_KP_0 && key <= GLFW_KEY_KP_9) return VK_NUMPAD0 + key - GLFW_KEY_KP_0;
    if (key >= GLFW_KEY_F1 && key <= GLFW_KEY_F24) return VK_F1 + key - GLFW_KEY_F1;
    switch (key) {
    case GLFW_KEY_KP_DECIMAL: return VK_DECIMAL;
    case GLFW_KEY_KP_DIVIDE: return VK_DIVIDE;
    case GLFW_KEY_KP_MULTIPLY: return VK_MULTIPLY;
    case GLFW_KEY_KP_SUBTRACT: return VK_SUBTRACT;
    case GLFW_KEY_KP_ADD: return VK_ADD;
    case GLFW_KEY_PAUSE: return VK_PAUSE;
    case GLFW_KEY_PRINT_SCREEN: return VK_SNAPSHOT;
    default:
        const int scan = glfwGetKeyScancode(key);
        if (scan < 0) return 0;
        const auto windowsScan = (scan & 0x100) ? 0xE000 | (scan & 0xFF) : scan;
        return static_cast<int>(MapVirtualKeyExW(windowsScan, MAPVK_VSC_TO_VK_EX, layout));
    }
}

// Lone modifiers and keys this layout lacks are left alone. A null window posts WM_HOTKEY to the thread.
bool registerShortcut(HWND window, int id, Shortcut shortcut, HKL layout) {
    const auto [key, modifiers] = shortcut;
    if (modifierForKey(key)) return false;
    const int vk = virtualKey(key, layout);
    if (!vk) return false;
    UINT flags = MOD_NOREPEAT;
    if (modifiers & GLFW_MOD_CONTROL) flags |= MOD_CONTROL;
    if (modifiers & GLFW_MOD_SHIFT) flags |= MOD_SHIFT;
    if (modifiers & GLFW_MOD_ALT) flags |= MOD_ALT;
    return RegisterHotKey(window, id, flags, static_cast<UINT>(vk)) != FALSE;
}

std::wstring wideShortcutName(Shortcut shortcut) {
    const auto name = shortcutName(shortcut);
    const int size = MultiByteToWideChar(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), nullptr, 0);
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), result.data(), size);
    return result;
}

float smoothstep(float start, float end, float value) {
    const float t = std::clamp((value - start) / (end - start), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// The falloff goes straight to pow, so the whole slider range, below one included, takes effect.
// The floor matches the slider minimum and keeps a stray tiny or negative value from collapsing the curve.
float falloffExponent(float falloff) {
    return std::max(falloff, 0.25f);
}

struct OverlayPixel {
    std::uint8_t b{}, g{}, r{}, a{};
};
static_assert(sizeof(OverlayPixel) == 4);

float coverage(float distance, float scale = 1.0f) {
    return std::clamp(0.5f - distance * scale, 0.0f, 1.0f);
}

void composite(OverlayPixel& pixel, float red, float green, float blue, float alpha) {
    const float keep = 1.0f - alpha;
    pixel.r = static_cast<std::uint8_t>(red * alpha + pixel.r * keep);
    pixel.g = static_cast<std::uint8_t>(green * alpha + pixel.g * keep);
    pixel.b = static_cast<std::uint8_t>(blue * alpha + pixel.b * keep);
    pixel.a = static_cast<std::uint8_t>(255.0f * alpha + pixel.a * keep);
}

void paintGraphiteShell(OverlayPixel& pixel, float distance, float vertical, float scale, float opacity = 1.0f) {
    const float shadow = std::clamp(1.0f - (distance + 0.8f) / 4.0f, 0.0f, 1.0f);
    composite(pixel, 0, 0, 0, opacity * 0.24f * shadow * shadow);
    composite(pixel, 64, 64, 64, opacity * 0.82f * coverage(distance, scale));
    const float graphite = 10.0f + 11.0f * std::clamp(0.5f + vertical / 30.0f, 0.0f, 1.0f);
    composite(pixel, graphite, graphite, graphite, opacity * 0.98f * coverage(distance + 0.8f, scale));
}

constexpr int graphiteShadow = 4;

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

int thoughtBodyHeight(const ThoughtBubbleSettings& settings) {
    return settings.textSize + 4 + 2 * settings.padding;
}

int thoughtShadow(const ThoughtBubbleSettings& settings) {
    return settings.microphoneStyle ? graphiteShadow : 0;
}

// Headroom for the bubble at its default spot, before raising it.
int thoughtBaseHeadroom(const ThoughtBubbleSettings& settings) {
    return thoughtBodyHeight(settings) + settings.gap +
           (settings.microphoneStyle ? 2 * graphiteShadow : (settings.tail ? 18 : 0));
}

int thoughtHeadroom(const ThoughtBubbleSettings& settings) {
    return settings.enabled ? thoughtBaseHeadroom(settings) + std::max(settings.offsetY, 0) : 0;
}

int thoughtWidth(const ThoughtBubbleSettings& settings, int surfaceWidth) {
    return std::min(surfaceWidth * settings.widthPercent / 100, surfaceWidth - 2 * thoughtShadow(settings));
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
                                               const ThoughtBubbleSettings& settings) {
    const int headroom = surfaceHeight - portraitSize;
    if (headroom <= 0 || !settings.enabled) return std::nullopt;
    const int shadow = thoughtShadow(settings);
    const int width = thoughtWidth(settings, surfaceWidth);
    const int body = thoughtBodyHeight(settings);
    // Raising the bubble grows the headroom, so it stays at the top. Lowering it draws over the portrait. A
    // bubble left at or above its default spot is hidden when the screen is too short to fit it above her.
    if (width <= 0 || surfaceHeight < body + 2 * shadow || (settings.offsetY >= 0 && headroom < body + 2 * shadow))
        return std::nullopt;
    const int left = std::clamp((surfaceWidth - width) / 2 + settings.offsetX, shadow, surfaceWidth - width - shadow);
    const int bottom = std::clamp(surfaceHeight - body - shadow + std::min(settings.offsetY, 0),
                                  shadow, surfaceHeight - body - shadow);
    return ThoughtGeometry{left, bottom, width, body, shadow};
}

int cardMarginPixels(const CardSettings& card) { return card.shadow ? 10 : 2; }

DesktopOverlay::CornerLayout cornerLayout(const RECT& work, const DesktopPresentation& presentation) {
    constexpr int inset = 10;
    const int width = work.right - work.left;
    const int height = work.bottom - work.top;
    if (presentation.card.enabled) {
        // The card has no headroom: its surface is the card plus room for the shadow, parked in the chosen corner.
        constexpr int cardInset = 12;
        const int size = std::max(1, std::min(presentation.card.size + 2 * cardMarginPixels(presentation.card),
                                              std::min(width, height) - 2 * cardInset));
        return {width, height,
                presentation.corner % 2 == 1 ? width - size - cardInset : cardInset,
                presentation.corner >= 2 ? height - size - cardInset : cardInset, size, 0};
    }
    const int headroom = std::min(thoughtHeadroom(presentation.thoughtBubble), std::max(0, height - inset * 2 - 1));
    const int size = std::max(1, std::min({presentation.size, width - inset * 2, height - inset * 2 - headroom}));
    return {width, height,
            presentation.corner % 2 == 1 ? width - size - inset : inset,
            presentation.corner >= 2 ? height - size - inset : inset + headroom, size, headroom};
}

std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    const int length = static_cast<int>(text.size());
    std::wstring result(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), length, result.data(), static_cast<int>(result.size()));
    return result;
}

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

bool readAppearance(std::istream& in, CornerPeekSettings& value) {
    if (!(in >> value.size >> value.opacity >> value.feather) ||
        !std::isfinite(value.opacity) || !std::isfinite(value.feather)) return false;
    for (auto* color : {&value.centerColor, &value.edgeColor}) {
        for (auto& channel : *color) {
            if (!(in >> channel) || !std::isfinite(channel)) return false;
            channel = std::clamp(channel, 0.0f, 1.0f);
        }
    }
    value.corner = std::clamp(value.corner, 0, 3);
    value.size = std::clamp(value.size, 260, 640);
    value.opacity = std::clamp(value.opacity, 0.0f, 1.0f);
    value.feather = std::clamp(value.feather, 0.2f, 1.0f);
    return true;
}

bool readShortcut(std::istream& in, Shortcut& binding) {
    Shortcut candidate;
    if (!(in >> candidate.key >> candidate.modifiers) || !validShortcut(candidate)) return false;
    binding = candidate;
    return true;
}

void readPeekOptions(std::istream& in, CornerPeekSettings& value) {
    int activation{}, listen{};
    if (in >> activation && activation >= static_cast<int>(PeekActivation::ToggleShortcut) &&
        activation <= static_cast<int>(PeekActivation::HoldShortcut))
        value.activation = static_cast<PeekActivation>(activation);
    if (in >> listen) value.listenWithPeek = listen == 1;
    const auto readFloat = [&](float& field, float low, float high) {
        float setting{};
        if (in >> setting && std::isfinite(setting)) field = std::clamp(setting, low, high);
    };
    readFloat(value.gradientSize, 0.25f, 1.65f);
    readFloat(value.portraitZoom, 0.60f, 1.65f);
    readFloat(value.portraitHeight, -0.32f, 0.32f);
    readFloat(value.portraitBottomFade, 0.0f, 0.50f);
    auto& bubble = value.thoughtBubble;
    int enabled{}, tail{};
    if (!(in >> enabled >> tail)) return;
    bubble.enabled = enabled == 1;
    bubble.tail = tail == 1;
    const auto readInt = [&](int& field, int low, int high) {
        int setting{};
        if (in >> setting) field = std::clamp(setting, low, high);
    };
    readInt(bubble.widthPercent, 45, 100);
    readInt(bubble.textSize, 12, 32);
    readInt(bubble.padding, 4, 24);
    readInt(bubble.rounding, 0, 40);
    readInt(bubble.gap, 0, 45);
    readInt(bubble.borderWidth, 0, 5);
    readInt(bubble.typeface, 0, ThoughtBubbleSettings::interTypeface);
    readFloat(bubble.opacity, 0.15f, 1.0f);
    for (auto* color : {&bubble.background, &bubble.text, &bubble.border})
        for (auto& channel : *color) readFloat(channel, 0.0f, 1.0f);
    int microphoneStyle{};
    if (!(in >> microphoneStyle)) return;
    bubble.microphoneStyle = microphoneStyle == 1;
    readInt(bubble.offsetX, -ThoughtBubbleSettings::maxOffsetX, ThoughtBubbleSettings::maxOffsetX);
    readInt(bubble.offsetY, -ThoughtBubbleSettings::maxLower, ThoughtBubbleSettings::maxRaise);
    // Appended after the bubble spot so older files simply stop early and keep the defaults.
    readFloat(value.gradientAlphaFalloff, 0.25f, 4.0f);
    readFloat(value.gradientColorFalloff, 0.25f, 4.0f);
    // Card mode comes last, so files from before it simply stop here and keep the defaults.
    auto& card = value.card;
    int cardEnabled{}, cardPeek{};
    if (!(in >> cardEnabled >> cardPeek)) return;
    card.enabled = cardEnabled == 1;
    card.peek = cardPeek == 1;
    readInt(card.size, CardSettings::minSize, CardSettings::maxSize);
    readInt(card.rounding, 0, 120);
    readInt(card.padding, 0, 24);
    int graphite{}, shadow{}, outline{};
    if (!(in >> graphite >> shadow >> outline)) return;
    card.graphite = graphite == 1;
    card.shadow = shadow == 1;
    card.innerOutline = outline == 1;
    readInt(card.borderWidth, 0, 5);
    readFloat(card.opacity, 0.15f, 1.0f);
    readFloat(card.backdropOpacity, 0.0f, 1.0f);
    for (auto* color : {&card.frame, &card.border, &card.backdrop})
        for (auto& channel : *color) readFloat(channel, 0.0f, 1.0f);
}

void writeAppearance(std::ostream& out, const CornerPeekSettings& value) {
    out << value.size << '\n' << value.opacity << ' ' << value.feather << '\n';
    for (const auto& color : {value.centerColor, value.edgeColor})
        out << color[0] << ' ' << color[1] << ' ' << color[2] << '\n';
}

void writeShortcut(std::ostream& out, Shortcut binding) {
    out << binding.key << ' ' << binding.modifiers << '\n';
}

void writePeekOptions(std::ostream& out, const CornerPeekSettings& value) {
    out << static_cast<int>(value.activation) << ' ' << value.listenWithPeek << '\n'
        << value.gradientSize << ' ' << value.portraitZoom << ' ' << value.portraitHeight << ' '
        << value.portraitBottomFade << '\n';
    const auto& bubble = value.thoughtBubble;
    out << bubble.enabled << ' ' << bubble.tail << ' ' << bubble.widthPercent << ' ' << bubble.textSize
        << ' ' << bubble.padding << ' ' << bubble.rounding << ' ' << bubble.gap << ' ' << bubble.borderWidth
        << ' ' << bubble.typeface << ' ' << bubble.opacity << '\n';
    for (const auto& color : {bubble.background, bubble.text, bubble.border})
        out << color[0] << ' ' << color[1] << ' ' << color[2] << '\n';
    out << bubble.microphoneStyle << '\n' << bubble.offsetX << ' ' << bubble.offsetY << '\n'
        << value.gradientAlphaFalloff << ' ' << value.gradientColorFalloff << '\n';
    const auto& card = value.card;
    out << card.enabled << ' ' << card.peek << ' ' << card.size << ' ' << card.rounding << ' ' << card.padding << ' '
        << card.graphite << ' ' << card.shadow << ' ' << card.innerOutline << ' ' << card.borderWidth << ' '
        << card.opacity << ' ' << card.backdropOpacity << '\n';
    for (const auto& color : {card.frame, card.border, card.backdrop})
        out << color[0] << ' ' << color[1] << ' ' << color[2] << '\n';
}

void writeDesktopFile(const std::filesystem::path& path, const auto& write) {
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
    auto temporary = path;
    temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetCurrentThreadId());
    try {
        std::ofstream out(temporary);
        out.imbue(std::locale::classic());
        out << std::setprecision(std::numeric_limits<float>::max_digits10);
        write(out);
        out.close();
        if (!out) throw std::runtime_error("Could not save desktop settings");
        if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
            fail("Could not replace the desktop settings file");
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}

} // namespace

DesktopPresentation DesktopPresentation::load(const std::filesystem::path& path) {
    std::ifstream in(path);
    in.imbue(std::locale::classic());
    DesktopPresentation value;
    std::string version;
    int functionKey{};
    if (!(in >> version >> value.cornerPeek >> value.corner) ||
        (version != "desktop-v1" && version != "desktop-v2")) return {};
    if (version == "desktop-v1" && !(in >> functionKey)) return {};
    if (!readAppearance(in, value)) return {};
    if (version == "desktop-v1") {
        value.peek.key = GLFW_KEY_F1 + std::clamp(functionKey, 6, 12) - 1;
    } else {
        readShortcut(in, value.peek);
        readShortcut(in, value.openStudio);
        for (auto& binding : value.studio) readShortcut(in, binding);
        readPeekOptions(in, value);
    }
    if (value.card.enabled) value.cornerPeek = false; // One portrait style at a time.
    return value;
}

void DesktopPresentation::save(const std::filesystem::path& path) const {
    writeDesktopFile(path, [&](auto& out) {
        out << "desktop-v2 " << cornerPeek << ' ' << corner << ' ';
        writeAppearance(out, *this);
        writeShortcut(out, peek);
        writeShortcut(out, openStudio);
        for (const auto& binding : studio) writeShortcut(out, binding);
        writePeekOptions(out, *this);
    });
}

std::optional<CornerPeekSettings> CornerPeekSettings::load(const std::filesystem::path& path) {
    std::ifstream in(path);
    in.imbue(std::locale::classic());
    CornerPeekSettings value;
    std::string version;
    if (!(in >> version >> value.cornerPeek >> value.corner) || version != "corner-peek-v1" ||
        !readAppearance(in, value) || !readShortcut(in, value.peek)) return std::nullopt;
    readPeekOptions(in, value);
    if (value.card.enabled) value.cornerPeek = false;
    return value;
}

void CornerPeekSettings::save(const std::filesystem::path& path) const {
    writeDesktopFile(path, [&](auto& out) {
        out << "corner-peek-v1 " << cornerPeek << ' ' << corner << ' ';
        writeAppearance(out, *this);
        writeShortcut(out, peek);
        writePeekOptions(out, *this);
    });
}

struct DesktopOverlay::Impl {
    HWND window{};
    HMONITOR monitor{};
    LayeredBitmap bitmap;
    POINT position{};
    int portraitSize{};
    bool openStudioDown{};
    bool trayShown{}; // showTray was called. Explorer may still be without the icon until it restarts.
    Shortcut tooltipShortcut;
    bool dictationAvailable{};
    std::function<void()> menuWork;
    bool menuOpen{};
    bool active{};
    bool fineTimer{};
    DesktopPresentation presentation;
    bool peekEngaged{};
    bool peekToggled{};
    bool peekShortcutDown{};
    bool peekHotkeyRegistered{};
    HKL peekHotkeyLayout{};
    float peekVisibility{};
    // Where she stands (bottom center of the window, in screen pixels) and how big she is. Set by dragging
    // and scrolling; kept until compAInion closes or a double-click resets them.
    POINT anchor{};
    bool anchored{};
    float scale = 1.0f;
    // Mouse interaction in progress.
    bool moving{}, rotating{};
    // Whether anchor and scale belong to the card or to the free-standing figure, which keep separate spots.
    bool anchoredForCard{};
    // Resizing the card by its edges and corners: which sides are held (bit set of cardZone) and where its body
    // was when the drag began.
    bool resizing{};
    int resizeZone{};
    RECT grabBody{};
    POINT grabCursor{}, grabAnchor{}, lastCursor{};
    ViewInput view;
    ULONGLONG lastRaise{};

    // Other always-on-top apps go in front of her whenever they are used. Once a second, move her back to
    // the front of that group without taking focus, unless a fullscreen app (a game or video) owns her monitor.
    void stayInFront() {
        const auto now = GetTickCount64();
        if (now - lastRaise < 1000) return;
        lastRaise = now;
        if (fullscreenAppInFront()) return;
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
    }

    bool fullscreenAppInFront() const {
        const auto front = GetForegroundWindow();
        if (!front || front == window) return false;
        wchar_t name[32]{};
        GetClassNameW(front, name, 32);
        if (!lstrcmpW(name, L"Progman") || !lstrcmpW(name, L"WorkerW")) return false; // The desktop itself.
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info)) return false;
        RECT bounds{};
        if (!GetWindowRect(front, &bounds)) return false;
        return bounds.left <= info.rcMonitor.left && bounds.top <= info.rcMonitor.top &&
               bounds.right >= info.rcMonitor.right && bounds.bottom >= info.rcMonitor.bottom;
    }
    Action action = Action::None;
    UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    ~Impl() {
        close();
        if (trayShown) {
            auto icon = trayIcon();
            Shell_NotifyIconW(NIM_DELETE, &icon);
        }
        if (window) DestroyWindow(window);
    }

    void createWindow() {
        if (window) return;
        const auto instance = GetModuleHandleW(nullptr);
        WNDCLASSW description{};
        description.hInstance = instance;
        description.lpfnWndProc = windowProc;
        description.lpszClassName = windowClass;
        description.style = CS_DBLCLKS;
        description.hCursor = LoadCursorW(nullptr, IDC_HAND);
        if (!RegisterClassW(&description) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            fail("Could not register the Live overlay window class");
        }
        window = CreateWindowExW(avatarStyles, windowClass, L"compAInion Live",
                                 WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, this);
        if (!window) fail("Could not create the Live overlay");
    }

    NOTIFYICONDATAW trayIcon() const {
        NOTIFYICONDATAW icon{};
        icon.cbSize = sizeof(icon);
        icon.hWnd = window;
        icon.uID = 1;
        return icon;
    }

    void showTray(const DesktopPresentation& options) {
        createWindow();
        presentation.openStudio = options.openStudio;
        if (trayShown && tooltipShortcut == options.openStudio) return;
        trayShown = true;
        updateTray();
    }

    // Adds the icon, or changes the one that is already there.
    void updateTray() {
        auto icon = trayIcon();
        icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        icon.uCallbackMessage = trayMessage;
        // Not LR_SHARED: that would hand back the larger copy GLFW already loaded for the window.
        static const auto logo = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), L"GLFW_ICON", IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
        icon.hIcon = logo ? logo : LoadIconW(nullptr, IDI_APPLICATION);
        const auto tip = L"compAInion (" + wideShortcutName(presentation.openStudio) + L" opens Studio)";
        lstrcpynW(icon.szTip, tip.c_str(), static_cast<int>(std::size(icon.szTip)));
        tooltipShortcut = presentation.openStudio;
        // An add can also fail because the icon exists, for instance after a timeout that still added it.
        if (Shell_NotifyIconW(NIM_ADD, &icon) || Shell_NotifyIconW(NIM_MODIFY, &icon)) {
            icon.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &icon);
        }
    }

    void unregisterPeekHotkey() {
        if (peekHotkeyRegistered) UnregisterHotKey(window, peekHotkeyId);
        peekHotkeyRegistered = false;
        peekHotkeyLayout = nullptr;
    }

    void updatePeekHotkey(HKL layout) {
        if (peekHotkeyLayout == layout) return;
        unregisterPeekHotkey();
        peekHotkeyLayout = layout;
        // Keep plain typing and standalone modifiers available to the focused app.
        if ((presentation.peek.modifiers & (GLFW_MOD_CONTROL | GLFW_MOD_ALT)) == 0) return;
        peekHotkeyRegistered = registerShortcut(window, peekHotkeyId, presentation.peek, layout);
    }

    void pollPeekShortcut() {
        if (!presentation.peekMode() || presentation.activation != PeekActivation::ToggleShortcut) return;
        updatePeekHotkey(foregroundKeyboardLayout());
        const bool held = DesktopOverlay::globalShortcutDown(presentation.peek);
        const bool wasHeld = std::exchange(peekShortcutDown, held);
        if (!peekHotkeyRegistered && held && !wasHeld) peekToggled = !peekToggled;
    }

    void open(GLFWwindow* studio, const DesktopPresentation& options) {
        createWindow();
        unregisterPeekHotkey();
        presentation = options;
        // Corner Peek and Card Mode never run together; they share one peek shortcut.
        if (presentation.card.enabled) presentation.cornerPeek = false;
        peekEngaged = peekToggled = false;
        peekShortcutDown = presentation.peekMode() && DesktopOverlay::globalShortcutDown(presentation.peek);
        if (presentation.peekMode() && presentation.activation == PeekActivation::ToggleShortcut)
            updatePeekHotkey(foregroundKeyboardLayout());
        if (anchoredForCard != presentation.card.enabled) {
            anchoredForCard = presentation.card.enabled;
            anchored = false;
            scale = 1.0f;
        }
        peekVisibility = 0.0f;
        const auto styles = GetWindowLongPtrW(window, GWL_EXSTYLE);
        SetWindowLongPtrW(window, GWL_EXSTYLE, presentation.cornerPeek ? styles | WS_EX_TRANSPARENT
                                                                      : styles & ~WS_EX_TRANSPARENT);
        if (IsWindowVisible(glfwGetWin32Window(studio))) {
            monitor = MonitorFromWindow(glfwGetWin32Window(studio), MONITOR_DEFAULTTONEAREST);
        } else {
            POINT cursor{};
            GetCursorPos(&cursor);
            monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
        }
        action = Action::None;
        openStudioDown = DesktopOverlay::globalShortcutDown(presentation.openStudio);
        if (trayShown) updateTray();
        // Live paces frames with timed waits; 1 ms timer resolution lets them land on time instead of
        // in 15.6 ms steps. Released again in close().
        if (!active && timeBeginPeriod(1) == TIMERR_NOERROR) fineTimer = true;
        active = true;
    }

    void close() {
        if (!window) return;
        active = false;
        unregisterPeekHotkey();
        if (fineTimer) {
            timeEndPeriod(1);
            fineTimer = false;
        }
        ShowWindow(window, SW_HIDE);
    }

    // Fades the peeking portrait in or out. Automatic visibility follows the reply only; listening still follows
    // the actual shortcut. Returns false (and hides the window) once it is fully faded out.
    bool stepPeekVisibility(float elapsed, bool replying) {
        const bool showPortrait = peekEngaged || replying;
        const float delta = std::clamp(elapsed, 0.0f, 0.05f);
        peekVisibility = std::clamp(peekVisibility + delta * (showPortrait ? 6.5f : -5.0f), 0.0f, 1.0f);
        if (peekVisibility == 0.0f) {
            if (IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
            return false;
        }
        return true;
    }

    // The card: where she was last dragged, or the chosen corner the first time. Always on top, or faded in and
    // out like the corner peek.
    Surface cardSurface(const MONITORINFO& info, float elapsed, bool replying) {
        const auto& area = info.rcWork;
        const auto& card = presentation.card;
        const LONG margin = cardMarginPixels(card);
        const LONG limit = std::max(100L, std::min(area.right - area.left, area.bottom - area.top));
        const LONG body = std::clamp(static_cast<LONG>(std::lround(card.size * scale)), 80L,
                                     std::max(80L, limit - 2 * margin));
        const LONG side = body + 2 * margin;
        if (!anchored) {
            constexpr LONG inset = 12;
            anchor = {presentation.corner % 2 == 1 ? area.right - inset - side / 2 : area.left + inset + side / 2,
                      presentation.corner >= 2 ? area.bottom - inset : area.top + inset + side};
            anchored = true;
        }
        bitmap.resize(side, side); // keepReachable fits her to the card's current size.
        keepReachable();
        position = {anchor.x - side / 2, anchor.y - side};
        if (card.peek) {
            switch (presentation.activation) {
            case PeekActivation::HoldAndHover: {
                const RECT hoverArea{position.x, position.y, position.x + side, position.y + side};
                POINT cursor{};
                peekEngaged = DesktopOverlay::globalShortcutDown(presentation.peek) &&
                              GetCursorPos(&cursor) && PtInRect(&hoverArea, cursor);
                break;
            }
            case PeekActivation::HoldShortcut:
                peekEngaged = DesktopOverlay::globalShortcutDown(presentation.peek);
                break;
            case PeekActivation::ToggleShortcut:
                peekEngaged = peekToggled;
                break;
            }
            // Dragging or turning her keeps the card up so it does not vanish under the pointer.
            if (moving || rotating || resizing) peekEngaged = true;
            if (!stepPeekVisibility(elapsed, replying)) return {};
        }
        portraitSize = static_cast<int>(side);
        return {portraitSize, portraitSize, bitmap.pixels};
    }

    Surface peekSurface(const MONITORINFO& info, float elapsed, bool replying) {
        const auto& work = info.rcWork;
        const auto& display = info.rcMonitor;
        const bool right = presentation.corner % 2 == 1;
        const bool bottom = presentation.corner >= 2;
        const auto layout = cornerLayout(work, presentation);
        const LONG size = layout.size;
        position = {work.left + layout.x, work.top + layout.y - layout.headroom};
        switch (presentation.activation) {
        case PeekActivation::HoldAndHover: {
            const LONG reach = peekEngaged ? size : std::min(size, 48L);
            const RECT hoverArea{right ? position.x + size - reach : display.left,
                                 bottom ? position.y + layout.headroom + size - reach : display.top,
                                 right ? display.right : position.x + reach,
                                 bottom ? display.bottom : position.y + reach + (peekEngaged ? layout.headroom : 0)};
            POINT cursor{};
            peekEngaged = DesktopOverlay::globalShortcutDown(presentation.peek) &&
                          GetCursorPos(&cursor) && PtInRect(&hoverArea, cursor);
            break;
        }
        case PeekActivation::HoldShortcut:
            peekEngaged = DesktopOverlay::globalShortcutDown(presentation.peek);
            break;
        case PeekActivation::ToggleShortcut:
            peekEngaged = peekToggled;
            break;
        }
        if (!stepPeekVisibility(elapsed, replying)) return {};
        portraitSize = size;
        // The GL readback fills the square at the bottom of the same bottom-up bitmap.
        bitmap.resize(size, size + layout.headroom);
        return {portraitSize, portraitSize, bitmap.pixels};
    }

    Surface surface(float elapsed, bool replying) {
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) {
            monitor = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
            if (!GetMonitorInfoW(monitor, &info)) fail("Could not find the Live overlay monitor");
        }
        if (presentation.card.enabled) return cardSurface(info, elapsed, replying);
        if (presentation.cornerPeek) return peekSurface(info, elapsed, replying);
        const auto& area = info.rcWork;
        const auto baseHeight = std::max(10L, std::min({(area.bottom - area.top) * 3 / 5,
                                                       (area.right - area.left) * 5 / 4, 900L}));
        if (!anchored) {
            // Default spot: bottom-right corner of the work area, standing on the taskbar edge.
            anchor = {area.right - baseHeight * 4 / 5 / 2 - 12, area.bottom - 12};
            anchored = true;
        }
        const auto tallest = std::max(10L, area.bottom - area.top);
        const auto height = std::clamp(static_cast<LONG>(std::lround(baseHeight * scale)), 10L, tallest);
        const auto width = height * 4 / 5;
        position = {anchor.x - width / 2, anchor.y - height};
        bitmap.resize(width, height);
        return {bitmap.size.cx, bitmap.size.cy, bitmap.pixels};
    }

    // Keep at least part of her on a monitor so she can always be grabbed again.
    void keepReachable() {
        const auto nearest = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(nearest, &info)) return;
        const auto& area = info.rcWork;
        if (presentation.card.enabled && bitmap.size.cx > 0) {
            // The card stays fully on the screen it is on.
            const LONG halfWidth = bitmap.size.cx / 2;
            anchor.x = std::clamp(anchor.x, area.left + halfWidth, std::max(area.left + halfWidth, area.right - halfWidth));
            anchor.y = std::clamp(anchor.y, area.top + bitmap.size.cy, std::max(area.top + bitmap.size.cy, area.bottom));
        } else {
            anchor.x = std::clamp(anchor.x, area.left + 40, area.right - 40);
            anchor.y = std::clamp(anchor.y, area.top + 80, area.bottom + bitmap.size.cy / 2);
        }
        monitor = nearest;
    }

    void moveWindowNow() {
        // Move immediately instead of waiting for the next 30 fps frame, so dragging feels attached.
        position = {anchor.x - bitmap.size.cx / 2, anchor.y - bitmap.size.cy};
        SetWindowPos(window, nullptr, position.x, position.y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }

    static constexpr int zoneLeft = 1, zoneRight = 2, zoneTop = 4, zoneBottom = 8;

    // The card's body (without its shadow margin) in screen pixels, where she was last drawn.
    RECT cardBody() const {
        const LONG margin = cardMarginPixels(presentation.card);
        return {position.x + margin, position.y + margin, position.x + bitmap.size.cx - margin,
                position.y + bitmap.size.cy - margin};
    }

    // Which edges of the card the pointer is on, for resizing it like a window. Zero in the middle.
    int cardZone(POINT cursor) const {
        if (!presentation.card.enabled || bitmap.size.cx <= 0) return 0;
        const auto body = cardBody();
        constexpr LONG grip = 9, outside = 4;
        if (cursor.x < body.left - outside || cursor.x > body.right + outside || cursor.y < body.top - outside ||
            cursor.y > body.bottom + outside) return 0;
        int zone = 0;
        if (cursor.x <= body.left + grip) zone |= zoneLeft;
        else if (cursor.x >= body.right - grip) zone |= zoneRight;
        if (cursor.y <= body.top + grip) zone |= zoneTop;
        else if (cursor.y >= body.bottom - grip) zone |= zoneBottom;
        return zone;
    }

    // The card stays square. The side being dragged sets its size and the opposite side stays where it was.
    void resizeCard(POINT cursor) {
        const auto& card = presentation.card;
        const LONG wantedWidth = (resizeZone & zoneLeft) ? grabBody.right - cursor.x
                               : (resizeZone & zoneRight) ? cursor.x - grabBody.left : 0;
        const LONG wantedHeight = (resizeZone & zoneTop) ? grabBody.bottom - cursor.y
                                : (resizeZone & zoneBottom) ? cursor.y - grabBody.top : 0;
        const float minimum = 80.0f / static_cast<float>(card.size);
        const float maximum = std::max(maximumScale, 1600.0f / static_cast<float>(card.size));
        scale = std::clamp(static_cast<float>(std::max(wantedWidth, wantedHeight)) / static_cast<float>(card.size),
                           minimum, maximum);
        const LONG body = std::max(80L, static_cast<LONG>(std::lround(card.size * scale)));
        const LONG margin = cardMarginPixels(card);
        const LONG centerX = (grabBody.left + grabBody.right) / 2, centerY = (grabBody.top + grabBody.bottom) / 2;
        const LONG left = (resizeZone & zoneLeft) ? grabBody.right - body
                        : (resizeZone & zoneRight) ? grabBody.left : centerX - body / 2;
        const LONG top = (resizeZone & zoneTop) ? grabBody.bottom - body
                       : (resizeZone & zoneBottom) ? grabBody.top : centerY - body / 2;
        anchor = {left + body / 2, top + body + margin};
        keepReachable();
        moveWindowNow();
    }

    bool handleMouse(UINT message, WPARAM wparam) {
        POINT cursor{};
        GetCursorPos(&cursor);
        switch (message) {
        case WM_MOUSEACTIVATE:
            return true; // Answered with MA_NOACTIVATE below: never steal focus from the user's app.
        case WM_SETCURSOR: {
            const int zone = resizing ? resizeZone : cardZone(cursor);
            if (!zone) return false;
            const bool diagonal = (zone & (zoneLeft | zoneRight)) && (zone & (zoneTop | zoneBottom));
            const bool sameSlant = ((zone & zoneLeft) != 0) == ((zone & zoneTop) != 0);
            const auto* shape = diagonal ? (sameSlant ? IDC_SIZENWSE : IDC_SIZENESW)
                                         : (zone & (zoneLeft | zoneRight)) ? IDC_SIZEWE : IDC_SIZENS;
            SetCursor(LoadCursorW(nullptr, shape));
            return true;
        }
        case WM_LBUTTONDOWN:
            if (const int zone = cardZone(cursor)) {
                resizing = true;
                resizeZone = zone;
                grabBody = cardBody();
                SetCapture(window);
                return true;
            }
            moving = true;
            grabCursor = cursor;
            grabAnchor = anchor;
            SetCapture(window);
            return true;
        case WM_RBUTTONDOWN:
            rotating = true;
            lastCursor = cursor;
            SetCapture(window);
            return true;
        case WM_MOUSEMOVE:
            if (resizing) {
                resizeCard(cursor);
            } else if (moving) {
                anchor = {grabAnchor.x + cursor.x - grabCursor.x, grabAnchor.y + cursor.y - grabCursor.y};
                keepReachable();
                moveWindowNow();
            } else if (rotating) {
                view.rotateX += static_cast<float>(cursor.x - lastCursor.x);
                view.rotateY += static_cast<float>(cursor.y - lastCursor.y);
                lastCursor = cursor;
            }
            return true;
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
            if (message == WM_LBUTTONUP) moving = resizing = false;
            else rotating = false;
            if (!moving && !rotating && !resizing) ReleaseCapture();
            return true;
        case WM_CAPTURECHANGED:
            moving = rotating = resizing = false;
            return true;
        case WM_MOUSEWHEEL: {
            // One notch scales by 10%, around her feet so she stays standing in place.
            const float notches = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / WHEEL_DELTA;
            scale = std::clamp(scale * std::pow(1.1f, notches), minimumScale, maximumScale);
            return true;
        }
        case WM_LBUTTONDBLCLK:
            anchored = false;
            scale = 1.0f;
            view.reset = true;
            return true;
        default:
            return false;
        }
    }

    void showTrayMenu(POINT cursor) {
        if (menuOpen) return; // The open menu's own loop delivers further clicks on the icon.
        if (menuWork) menuWork();
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        const auto openLabel = L"Open Studio\t" + wideShortcutName(presentation.openStudio);
        AppendMenuW(menu, MF_STRING, 1, openLabel.c_str());
        AppendMenuW(menu, dictationAvailable ? MF_STRING : MF_STRING | MF_GRAYED, 3, L"Copy last dictation");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 2, L"Exit compAInion");
        SetForegroundWindow(window);
        menuOpen = true;
        SetTimer(window, menuTimerId, 20, nullptr);
        switch (TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                               cursor.x, cursor.y, 0, window, nullptr)) {
        case 1: action = Action::OpenStudio; break;
        case 2: action = Action::Exit; break;
        case 3: action = Action::CopyDictation; break;
        }
        KillTimer(window, menuTimerId);
        menuOpen = false;
        DestroyMenu(menu);
        PostMessageW(window, WM_NULL, 0, 0);
    }

    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self) {
            // The tray icon is there in Studio too, so these do not depend on Live.
            if (message == self->taskbarCreated) {
                if (self->trayShown) self->updateTray();
                return 0;
            }
            if (message == WM_CLOSE) { // The default would destroy the window the icon belongs to.
                self->action = Action::Exit;
                return 0;
            }
            if (message == WM_TIMER && wparam == menuTimerId) {
                if (self->menuOpen && self->menuWork) self->menuWork();
                return 0;
            }
            if (message == trayMessage) {
                const auto event = LOWORD(lparam);
                if (event == NIN_SELECT || event == NIN_KEYSELECT || event == WM_LBUTTONDBLCLK) {
                    self->action = Action::OpenStudio;
                } else if (event == WM_CONTEXTMENU || event == WM_RBUTTONUP) {
                    POINT point{GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam)};
                    if (event == WM_RBUTTONUP || (point.x == -1 && point.y == -1)) GetCursorPos(&point);
                    self->showTrayMenu(point);
                }
                return 0;
            }
        }
        if (self && self->active) {
            if (message == WM_HOTKEY && wparam == peekHotkeyId && self->peekHotkeyRegistered) {
                self->peekToggled = !self->peekToggled;
                return 0;
            }
            if (!self->presentation.cornerPeek && self->handleMouse(message, wparam)) {
                if (message == WM_SETCURSOR) return TRUE;
                return message == WM_MOUSEACTIVATE ? MA_NOACTIVATE : 0;
            }
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }
};

DesktopOverlay::DesktopOverlay() : impl_(std::make_unique<Impl>()) {}
DesktopOverlay::~DesktopOverlay() = default;
void DesktopOverlay::open(GLFWwindow* studioWindow, const DesktopPresentation& presentation) {
    impl_->open(studioWindow, presentation);
}
void DesktopOverlay::close() { impl_->close(); }
void DesktopOverlay::showTray(const DesktopPresentation& presentation) { impl_->showTray(presentation); }
void DesktopOverlay::setDictationAvailable(bool available) { impl_->dictationAvailable = available; }
void DesktopOverlay::whileMenuOpen(std::function<void()> work) { impl_->menuWork = std::move(work); }
DesktopOverlay::Action DesktopOverlay::takeAction() {
    // Outside Live only the tray asks for things: the Peek and Return to Studio shortcuts are not watched.
    if (!impl_->active) return std::exchange(impl_->action, Action::None);
    impl_->pollPeekShortcut();
    const auto action = std::exchange(impl_->action, Action::None);
    const bool down = globalShortcutDown(impl_->presentation.openStudio);
    const bool wasDown = std::exchange(impl_->openStudioDown, down);
    const bool pressed = down && !wasDown;
    return action == Action::None && pressed ? Action::OpenStudio : action;
}
DesktopOverlay::ViewInput DesktopOverlay::takeViewInput() { return std::exchange(impl_->view, ViewInput{}); }

std::optional<DesktopOverlay::Placement> DesktopOverlay::placement() const {
    if (!impl_->anchored) return std::nullopt;
    return Placement{impl_->anchor.x, impl_->anchor.y, impl_->scale};
}

void DesktopOverlay::setCaptureHidden(GLFWwindow* studioWindow, bool hidden) {
    const DWORD affinity = hidden ? excludeFromCapture : WDA_NONE;
    if (impl_->window) SetWindowDisplayAffinity(impl_->window, affinity);
    if (studioWindow) SetWindowDisplayAffinity(glfwGetWin32Window(studioWindow), affinity);
}

void DesktopOverlay::restorePlacement(Placement placement) {
    if (!std::isfinite(placement.scale)) return;
    impl_->anchor = {static_cast<LONG>(placement.x), static_cast<LONG>(placement.y)};
    impl_->scale = std::clamp(placement.scale, minimumScale, maximumScale);
    impl_->anchored = true;
    // A saved spot on a monitor that is no longer connected moves onto the nearest one.
    impl_->keepReachable();
}
DesktopOverlay::Surface DesktopOverlay::surface(float elapsed, bool replying) {
    return impl_->surface(elapsed, replying);
}
std::optional<bool> DesktopOverlay::cornerListening() const {
    const auto& presentation = impl_->presentation;
    if (!impl_->active || !presentation.peekMode() || !presentation.listenWithPeek) return std::nullopt;
    if (presentation.activation == PeekActivation::ToggleShortcut) return impl_->peekToggled;
    if (presentation.activation == PeekActivation::HoldShortcut) return globalShortcutDown(presentation.peek);
    return impl_->peekEngaged;
}

void DesktopOverlay::present(std::string_view thought) {
    if (impl_->presentation.cornerPeek && impl_->bitmap.size.cy > impl_->portraitSize) {
        composeThoughtBubble({impl_->bitmap.size.cx, impl_->bitmap.size.cy, impl_->bitmap.pixels},
                             impl_->portraitSize, impl_->presentation.thoughtBubble, thought);
    }
    const auto opacity = impl_->presentation.peekMode() ? smoothstep(0.0f, 1.0f, impl_->peekVisibility) : 1.0f;
    impl_->bitmap.present(impl_->window, impl_->position, static_cast<BYTE>(std::lround(255.0f * opacity)));
    impl_->stayInFront();
}

DesktopOverlay::CornerLayout DesktopOverlay::previewLayout(GLFWwindow* studioWindow,
                                                            const DesktopPresentation& presentation) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(MonitorFromWindow(glfwGetWin32Window(studioWindow), MONITOR_DEFAULTTONEAREST), &info)) {
        return cornerLayout(info.rcWork, presentation);
    }
    return cornerLayout({0, 0, 1920, 1080}, presentation);
}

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
    const float width = static_cast<float>(surface.width);
    const float height = static_cast<float>(surface.height);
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
        const float y = static_cast<float>(row) + 0.5f - height * 0.5f;
        for (int column = 0; column < surface.width; ++column) {
            const float x = static_cast<float>(column) + 0.5f - width * 0.5f;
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
                composite(pixel, 64, 64, 64, 0.82f * coverage(outer));
                const float tone = 10.0f + 11.0f * std::clamp(0.5f - y / (2.0f * halfHeight), 0.0f, 1.0f);
                composite(pixel, tone, tone, tone, 0.98f * coverage(outer + 0.8f));
            } else {
                composite(pixel, card.border[0] * 255.0f, card.border[1] * 255.0f, card.border[2] * 255.0f,
                          coverage(outer));
                composite(pixel, card.frame[0] * 255.0f, card.frame[1] * 255.0f, card.frame[2] * 255.0f,
                          coverage(outer + static_cast<float>(card.borderWidth)));
            }
            const float inner = roundedBox(x, y, innerHalfWidth, innerHalfHeight, innerRadius);
            const float mount = coverage(inner);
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
                const float ring = coverage(std::abs(inner) - 0.5f);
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
    const auto geometry = thoughtGeometry(surface.width, surface.height, portraitSize, settings);
    if (!geometry) return;

    const auto [left, bottom, width, body, shadow] = *geometry;
    const bool activityDots = settings.microphoneStyle && settings.tail && width >= 2 * settings.padding + 52;
    const int textInset = settings.padding + (activityDots ? 21 : 0);
    if (width <= settings.padding + textInset) return;
    const float halfWidth = width * 0.5f;
    const float halfHeight = body * 0.5f;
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
    if (mask.bitmap.size.cx != width || mask.style != maskStyle || mask.text != thought) {
        mask.bitmap.resize(width, body);
        std::fill_n(static_cast<std::uint8_t*>(mask.bitmap.pixels), static_cast<std::size_t>(width) * body * 4,
                    std::uint8_t{0});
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
    const int firstRow = std::max(0, bottom - shadow - 18);
    const int lastRow = std::min(surface.height, bottom + body + shadow);
    for (int y = firstRow; y < lastRow; ++y) {
        for (int x = left - shadow; x < left + width + shadow; ++x) {
            const float dx = x - left + 0.5f - halfWidth;
            const float dy = y - bottom + 0.5f - halfHeight;
            const float qx = std::abs(dx) - halfWidth + radius;
            const float qy = std::abs(dy) - halfHeight + radius;
            float distance = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) +
                             std::min(std::max(qx, qy), 0.0f) - radius;
            if (!settings.microphoneStyle && settings.tail && y < bottom) {
                distance = std::min({distance, std::hypot(dx + 4.0f, y - bottom + 6.0f) - 3.8f,
                                               std::hypot(dx + 8.0f, y - bottom + 14.0f) - 2.4f});
            }
            const float textAlpha = y >= bottom && y < bottom + body && x >= left && x < left + width
                ? textPixels[((y - bottom) * width + x - left) * 4] / 255.0f : 0.0f;
            auto* pixel = pixels + (static_cast<std::size_t>(y) * surface.width + x) * 4;
            if (settings.microphoneStyle) {
                OverlayPixel graphite;
                paintGraphiteShell(graphite, distance, dy, 1.0f, settings.opacity);
                const float dotX = x - left + 0.5f - std::max(settings.padding, 10) - 6.0f;
                if (activityDots && std::abs(dotX) < 6.0f && std::abs(dy) < 6.0f) {
                    constexpr float spacing = 3.6f;
                    const float dot = coverage(std::hypot(std::remainder(dotX, spacing), std::remainder(dy, spacing)) - 1.0f);
                    composite(graphite, 220, 220, 220, dot * (1.0f - 0.09f * std::abs(dotX)));
                }
                composite(graphite, settings.text[0] * 255.0f, settings.text[1] * 255.0f,
                          settings.text[2] * 255.0f, textAlpha);
                blend(pixel, {static_cast<float>(graphite.b), static_cast<float>(graphite.g),
                              static_cast<float>(graphite.r), static_cast<float>(graphite.a)});
                continue;
            }
            const float outer = coverage(distance) * settings.opacity;
            const float fill = coverage(distance + std::min(static_cast<float>(settings.borderWidth), halfHeight)) * settings.opacity;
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

bool DesktopOverlay::globalShortcutDown(Shortcut shortcut) {
    const auto layout = foregroundKeyboardLayout();
    return shortcutDown(shortcut, [layout](int key) {
        const int vk = virtualKey(key, layout);
        return vk != 0 && down(vk);
    });
}

bool DesktopOverlay::otherKeyDown(Shortcut shortcut) {
    const int own = virtualKey(shortcut.key, foregroundKeyboardLayout());
    for (int vk = VK_LBUTTON; vk < 0xFF; ++vk) {
        // The either-side codes repeat the left and right ones below. Some input method keys never report release.
        if (vk == own || (vk >= VK_SHIFT && vk <= VK_MENU) || (vk >= 0xF0 && vk <= 0xF5) || vk == VK_PACKET ||
            vk == altMaskKey) continue;
        if (vk >= VK_LSHIFT && vk <= VK_RMENU) {
            constexpr int modifiers[]{GLFW_MOD_SHIFT, GLFW_MOD_CONTROL, GLFW_MOD_ALT};
            if (shortcut.modifiers & modifiers[(vk - VK_LSHIFT) / 2]) continue;
        }
        if (down(vk)) return true;
    }
    return false;
}

void DesktopOverlay::maskAltRelease() {
    INPUT keys[2]{};
    for (auto& key : keys) {
        key.type = INPUT_KEYBOARD;
        key.ki.wVk = altMaskKey;
    }
    keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, keys, sizeof(INPUT)); // Dropped for an administrator window, where nothing can be pasted anyway.
}

ReservedHotkey::~ReservedHotkey() { update({}); }

void ReservedHotkey::update(Shortcut shortcut) {
    // Follows the layout of the app in front, like the Peek shortcut.
    const HKL layout = shortcut.key == GLFW_KEY_UNKNOWN ? nullptr : foregroundKeyboardLayout();
    if (shortcut == shortcut_ && layout == layout_) return;
    if (std::exchange(registered_, false)) UnregisterHotKey(nullptr, dictationHotkeyId);
    shortcut_ = shortcut;
    layout_ = layout;
    if (shortcut.key != GLFW_KEY_UNKNOWN) registered_ = registerShortcut(nullptr, dictationHotkeyId, shortcut, layout);
}

// Draws on its own thread, in step with the display, so rendering the character does not make the wave stutter.
struct MicrophoneOverlay::Impl {
    using Clock = std::chrono::steady_clock;
    static constexpr int columns = MicrophoneMeter::columns;
    static constexpr float width = 166.0f, height = 42.0f;

    std::filesystem::path levelFile;

    // Shared with the thread that calls update.
    std::mutex mutex;
    std::condition_variable_any wake;
    bool enabled = false;
    HWND studio{};
    std::exception_ptr error;

    // The drawing thread's own.
    HWND window{};
    HMONITOR monitor{};
    LayeredBitmap bitmap;
    std::vector<OverlayPixel> shell;
    MicrophoneMeter meter;
    std::uint64_t lastSample{};
    Clock::time_point lastLevelAt{}, nextRead{};
    float dpiScale = 1.0f;
    float opacity = 0.0f;
    bool capturing = false;

    std::jthread thread; // Last, so it stops before anything it uses is gone.

    explicit Impl(std::filesystem::path file) : levelFile(std::move(file)) {
        thread = std::jthread([this](std::stop_token stop) {
            try {
                run(stop);
            } catch (...) {
                const std::lock_guard lock(mutex);
                error = std::current_exception();
            }
            if (window) DestroyWindow(window); // Only the thread that made a window can destroy it.
        });
    }

    void resize() {
        const LONG columnsWide = std::lround(width * dpiScale), rows = std::lround(height * dpiScale);
        if (bitmap.size.cx == columnsWide && bitmap.size.cy == rows) return;
        bitmap.resize(columnsWide, rows);
        shell.assign(static_cast<std::size_t>(columnsWide) * rows, {});
        for (LONG y = 0; y < rows; ++y) {
            const float dy = (static_cast<float>(y) + 0.5f) / dpiScale - height * 0.5f - 1.0f;
            for (LONG x = 0; x < columnsWide; ++x) {
                const float px = (static_cast<float>(x) + 0.5f) / dpiScale;
                const float dx = std::max(0.0f, std::abs(px - width * 0.5f) - 62.0f);
                paintGraphiteShell(shell[y * columnsWide + x], std::hypot(dx, dy) - 16.0f, dy, dpiScale);
            }
        }
    }

    void paint() {
        auto* pixels = static_cast<OverlayPixel*>(bitmap.pixels);
        std::copy(shell.begin(), shell.end(), pixels);
        const float scale = dpiScale;
        constexpr float spacing = 4.0f, rowSpacing = 3.6f;
        constexpr float first = (width - spacing * (columns - 1)) * 0.5f;
        for (int column = 0; column < columns; ++column) {
            const float progress = std::min(1.0f, static_cast<float>(std::min(column, columns - 1 - column)) / 7.0f);
            const float edge = progress * progress * (3.0f - 2.0f * progress);
            if (edge == 0.0f) continue;
            const float reach = 0.16f + 3.18f * meter.level(column) * edge;
            const float centerX = first + spacing * column;
            for (int row = -3; row <= 3; ++row) {
                const float centerY = height * 0.5f + 1.0f + rowSpacing * row;
                const float light = std::clamp(reach - static_cast<float>(std::abs(row)), 0.0f, 1.0f);
                const float shade = 152.0f + 96.0f * light;
                const float alpha = edge * (0.17f + 0.83f * light);
                const float radius = 0.87f + 0.44f * light;
                const float extent = radius + 0.5f / scale;
                const LONG left = std::max(0L, static_cast<LONG>((centerX - extent) * scale));
                const LONG right = std::min(bitmap.size.cx - 1, static_cast<LONG>((centerX + extent) * scale));
                const LONG low = std::max(0L, static_cast<LONG>((centerY - extent) * scale));
                const LONG high = std::min(bitmap.size.cy - 1, static_cast<LONG>((centerY + extent) * scale));
                for (LONG y = low; y <= high; ++y) {
                    for (LONG x = left; x <= right; ++x) {
                        const float distance = std::hypot((static_cast<float>(x) + 0.5f) / scale - centerX,
                                                          (static_cast<float>(y) + 0.5f) / scale - centerY);
                        composite(pixels[y * bitmap.size.cx + x], shade, shade, shade,
                                  alpha * coverage(distance - radius, scale));
                    }
                }
            }
        }
    }

    // Sharing deletion lets the voice process replace the file while it is being read.
    void readLevel(Clock::time_point now) {
        if (now < nextRead) return;
        nextRead = now + std::chrono::milliseconds(10);
        const auto file = CreateFileW(levelFile.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        char text[64]{};
        DWORD length{};
        const bool read = ReadFile(file, text, sizeof(text), &length, nullptr) != FALSE;
        CloseHandle(file);
        if (!read) return;
        std::istringstream input(std::string(text, length));
        std::uint64_t sequence{};
        float sample{};
        if (!(input >> sequence >> sample) || sequence == lastSample || !std::isfinite(sample)) return;
        lastSample = sequence;
        lastLevelAt = now;
        capturing = sample >= 0.0f;
        if (capturing) meter.add(sample);
    }

    void run(std::stop_token stop) {
        auto previous = Clock::now();
        while (!stop.stop_requested()) {
            bool wanted{};
            HWND studioWindow{};
            {
                std::unique_lock lock(mutex);
                // Nothing on screen: sleep until turned on, then look for sound at a relaxed pace.
                if (opacity == 0.0f) {
                    if (!wake.wait(lock, stop, [&] { return enabled; })) break;
                    wake.wait_for(lock, stop, std::chrono::milliseconds(20), [] { return false; });
                    if (stop.stop_requested()) break;
                }
                wanted = enabled;
                studioWindow = studio;
            }
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
            const auto now = Clock::now();
            const float elapsed = std::min(std::chrono::duration<float>(now - previous).count(), 0.1f);
            previous = now;
            if (!frame(now, elapsed, wanted, studioWindow)) continue;
            // Wait for the desktop's next frame. If that does not wait, sleep so this never spins.
            if (FAILED(DwmFlush()) || Clock::now() - now < std::chrono::milliseconds(2)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }
        }
    }

    // Returns whether the overlay is on screen.
    bool frame(Clock::time_point now, float elapsed, bool wanted, HWND studioWindow) {
        if (wanted) readLevel(now);
        const bool visible = wanted && capturing && now - lastLevelAt < std::chrono::milliseconds(280);
        if (visible && opacity == 0.0f) {
            auto target = GetForegroundWindow();
            if (!target) target = studioWindow;
            monitor = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
            dpiScale = std::clamp(static_cast<float>(GetDpiForWindow(target)) / 96.0f, 1.0f, 3.0f);
            meter.clear();
            elapsed = 1.0f / 60.0f;
        }
        opacity = std::clamp(opacity + elapsed * (visible ? 11.4f : -7.8f), 0.0f, 1.0f);
        if (opacity == 0.0f) {
            if (window && IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
            return false;
        }
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) {
            monitor = MonitorFromWindow(studioWindow, MONITOR_DEFAULTTOPRIMARY);
            if (!GetMonitorInfoW(monitor, &info)) return true;
        }
        if (!window) {
            window = CreateWindowExW(overlayStyles, L"STATIC", L"compAInion Microphone", WS_POPUP,
                                     0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!window) fail("Could not create the microphone overlay");
        }
        if (!visible) meter.silence();
        meter.advance(elapsed);
        resize();
        paint();
        const auto& area = info.rcWork;
        const POINT position{area.left + (area.right - area.left - bitmap.size.cx) / 2,
                             area.bottom - bitmap.size.cy - std::lround(20.0f * dpiScale)};
        bitmap.present(window, position, static_cast<BYTE>(std::lround(opacity * 255.0f)));
        return true;
    }

    void update(bool enable, HWND studioWindow) {
        const std::lock_guard lock(mutex);
        if (error) std::rethrow_exception(std::exchange(error, nullptr));
        studio = studioWindow;
        if (std::exchange(enabled, enable) != enable) wake.notify_all();
    }
};

MicrophoneOverlay::MicrophoneOverlay(std::filesystem::path file) : impl_(std::make_unique<Impl>(std::move(file))) {}
MicrophoneOverlay::~MicrophoneOverlay() = default;
void MicrophoneOverlay::update(bool enabled, GLFWwindow* studioWindow) {
    impl_->update(enabled, glfwGetWin32Window(studioWindow));
}

struct TranscriptOverlay::Impl {
    static constexpr float width = 480.0f, paddingX = 20.0f, paddingY = 11.0f, lineHeight = 22.0f, fontSize = 16.0f;
    static constexpr float margin = 4.0f; // Room for the shadow around the box.
    static constexpr double finalSeconds = 1.5;
    static constexpr double noticeSeconds = 4.0;
    // The voice process refreshes a preview about once a second. Without news for this long it is gone or stuck.
    static constexpr double staleSeconds = 12.0;
    // New words appear one after another, but never lag this far behind the recognizer.
    static constexpr double wordSeconds = 0.07, revealSeconds = 0.42;
    static constexpr double fadeSeconds = 0.28; // How long each new word takes to fade in.

    std::filesystem::path textFile;
    HWND window{};
    HMONITOR monitor{};
    LayeredBitmap bitmap, mask;
    std::uint64_t lastSequence{};
    std::wstring target, painted;
    std::size_t shown = 0; // Characters of target on screen.
    std::vector<double> wordShownAt; // When each word on screen appeared. A corrected word keeps its time.
    double lastFrame{}, updatedAt{}, nextWord{}, revealBy{};
    float dpiScale = 1.0f, opacity = 0.0f;
    int lines = 1;
    bool active = false, final = false, notice = false, captureHidden = false, repaint = true, fading = false;

    explicit Impl(std::filesystem::path file) : textFile(std::move(file)) {
        // Text left over from a session that was cut off must not appear.
        std::ifstream input(textFile);
        input >> lastSequence;
    }

    ~Impl() {
        if (window) DestroyWindow(window);
    }

    // The end of the word that starts at or contains position.
    std::size_t wordEnd(std::size_t position) const {
        const auto start = target.find_first_not_of(L' ', position);
        if (start == std::wstring::npos) return target.size();
        return std::min(target.find(L' ', start), target.size());
    }

    void read(double now) {
        std::ifstream input(textFile, std::ios::binary);
        std::uint64_t sequence{};
        std::string kind, text;
        if (!(input >> sequence >> kind) || sequence == lastSequence) return;
        std::getline(input, text);
        // Every whole file ends its text line. Without that it is half written; read it again.
        if (!std::getline(input, text) || input.eof()) return;
        lastSequence = sequence;
        if (!text.empty() && text.back() == '\r') text.pop_back();
        if (kind != "live" && kind != "final" && kind != "notice") {
            // A final text and a message fade out by their own clocks.
            if (!final && !notice) active = false;
            return;
        }
        auto next = wide(text);
        if (next.empty()) return;
        if (!active || final || notice || kind == "notice") shown = 0, lines = 1, wordShownAt.clear();
        active = true;
        final = kind == "final";
        notice = kind == "notice";
        updatedAt = now;
        if (next == target && shown) return;
        const bool waiting = shown < target.size();
        target = std::move(next);
        // Corrections replace the words already on screen at once, without cutting a word in half.
        if (shown) shown = shown >= target.size() ? target.size() : wordEnd(shown - 1);
        if (!waiting) revealBy = now + revealSeconds;
    }

    void reveal(double now) {
        if (shown >= target.size() || now < nextWord) return;
        nextWord = now + wordSeconds;
        std::size_t words = 0;
        for (auto at = shown; at < target.size(); at = wordEnd(at)) ++words;
        const double steps = std::max(1.0, std::ceil((revealBy - now) / wordSeconds));
        for (auto count = static_cast<std::size_t>(std::ceil(static_cast<double>(words) / steps)); count && shown < target.size(); --count)
            shown = wordEnd(shown);
    }

    // Draws the last lines of text, wrapped from the start so lines never re-flow while words are added.
    void paint(const std::wstring& text, double now = 0.0) {
        // Every word fades in from the moment it appeared. Words without a time are solid.
        struct Word {
            std::size_t start, end;
            float strength;
        };
        std::vector<Word> words;
        fading = false;
        for (auto start = text.find_first_not_of(L' '); start != std::wstring::npos;) {
            const auto end = std::min(text.find(L' ', start), text.size());
            const auto index = words.size();
            const double age = index < wordShownAt.size() ? (now - wordShownAt[index]) / fadeSeconds : 1.0;
            fading |= age < 1.0;
            words.push_back({start, end, smoothstep(0.0f, 1.0f, static_cast<float>(age))});
            start = text.find_first_not_of(L' ', end);
        }
        const int inner = std::lround((width - 2 * paddingX) * dpiScale);
        const int line = std::lround(lineHeight * dpiScale);
        mask.resize(inner, line * maxLines);
        std::fill_n(static_cast<std::uint8_t*>(mask.pixels), static_cast<std::size_t>(inner) * line * maxLines * 4, std::uint8_t{0});
        const auto font = CreateFontW(-std::lround(fontSize * dpiScale), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                      DEFAULT_PITCH, thoughtTypeface(ThoughtBubbleSettings::interTypeface));
        const auto previousFont = font ? SelectObject(mask.dc, font) : nullptr;
        std::vector<std::wstring_view> wrapped;
        for (std::wstring_view rest = text; !rest.empty();) {
            int fit = 0;
            SIZE extent{};
            const int candidate = static_cast<int>(std::min<std::size_t>(rest.size(), 400));
            GetTextExtentExPointW(mask.dc, rest.data(), candidate, inner, &fit, nullptr, &extent);
            auto end = static_cast<std::size_t>(std::max(fit, 1));
            if (end < rest.size() && rest[end] != L' ') {
                if (const auto space = rest.rfind(L' ', end); space != std::wstring_view::npos && space > 0) end = space;
            }
            wrapped.push_back(rest.substr(0, end));
            rest.remove_prefix(std::min(rest.find_first_not_of(L' ', end), rest.size()));
        }
        if (wrapped.size() > maxLines) wrapped.erase(wrapped.begin(), wrapped.end() - maxLines);
        // The box grows with the text but does not shrink when a correction is shorter.
        lines = std::max(lines, static_cast<int>(wrapped.size()));
        SetBkMode(mask.dc, TRANSPARENT);
        // Left-aligned, so the words already on screen stay where they are when one is added.
        auto word = words.begin();
        for (std::size_t i = 0; i < wrapped.size(); ++i) {
            const auto lineStart = static_cast<std::size_t>(wrapped[i].data() - text.data());
            const auto lineEnd = lineStart + wrapped[i].size();
            while (word != words.end() && word->end <= lineStart) ++word;
            for (; word != words.end() && word->start < lineEnd; ++word) {
                // A word wider than the box continues on the next line.
                const auto start = std::max(word->start, lineStart), end = std::min(word->end, lineEnd);
                SIZE before{};
                GetTextExtentPoint32W(mask.dc, wrapped[i].data(), static_cast<int>(start - lineStart), &before);
                const auto shade = static_cast<BYTE>(std::lround(255.0f * word->strength));
                SetTextColor(mask.dc, RGB(shade, shade, shade));
                RECT area{before.cx, static_cast<LONG>(i) * line, inner, static_cast<LONG>(i + 1) * line};
                DrawTextW(mask.dc, text.data() + start, static_cast<int>(end - start), &area,
                          DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_LEFT | DT_NOCLIP);
                if (word->end > lineEnd) break;
            }
        }
        GdiFlush();
        if (previousFont) SelectObject(mask.dc, previousFont);
        if (font) DeleteObject(font);

        const float height = lines * lineHeight + 2 * paddingY;
        bitmap.resize(std::lround((width + 2 * margin) * dpiScale), std::lround((height + 2 * margin) * dpiScale));
        auto* pixels = static_cast<OverlayPixel*>(bitmap.pixels);
        const auto* glyphs = static_cast<const OverlayPixel*>(mask.pixels);
        const float radius = 16.0f;
        const int left = static_cast<int>(bitmap.size.cx - inner) / 2;
        const int top = std::lround((margin + paddingY) * dpiScale);
        for (LONG y = 0; y < bitmap.size.cy; ++y) {
            const float dy = (static_cast<float>(y) + 0.5f - bitmap.size.cy * 0.5f) / dpiScale;
            const int maskRow = mask.size.cy - 1 - (static_cast<int>(bitmap.size.cy - 1 - y) - top);
            for (LONG x = 0; x < bitmap.size.cx; ++x) {
                auto& pixel = pixels[y * bitmap.size.cx + x];
                pixel = {};
                const float dx = (static_cast<float>(x) + 0.5f - bitmap.size.cx * 0.5f) / dpiScale;
                const float qx = std::abs(dx) - width * 0.5f + radius, qy = std::abs(dy) - height * 0.5f + radius;
                const float distance = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) +
                                       std::min(std::max(qx, qy), 0.0f) - radius;
                paintGraphiteShell(pixel, distance, dy * 42.0f / height, dpiScale);
                const int maskColumn = static_cast<int>(x) - left;
                if (maskRow < 0 || maskRow >= mask.size.cy || maskColumn < 0 || maskColumn >= inner) continue;
                if (const auto glyph = glyphs[maskRow * inner + maskColumn].g)
                    composite(pixel, 240, 240, 240, glyph / 255.0f);
            }
        }
    }

    // Gives the words that just appeared their start time.
    void timeWords(double now) {
        std::size_t count = 0;
        for (std::size_t at = 0; at < shown; at = wordEnd(at)) ++count;
        wordShownAt.resize(count, now);
    }

    bool advance(double now, bool enabled) {
        read(now); // Also while turned off, so old words do not appear when it is turned on.
        const double seconds = notice ? noticeSeconds : final ? finalSeconds : staleSeconds;
        if ((!enabled && !notice) || (active && now - updatedAt > seconds)) active = false;
        return active;
    }

    void update(double now, bool enabled, bool aboveMeter, GLFWwindow* studio) {
        const double elapsed = now - lastFrame;
        if (elapsed < 1.0 / 60.0) return;
        lastFrame = now;
        advance(now, enabled);
        if (active && opacity == 0.0f) {
            auto foreground = GetForegroundWindow();
            if (!foreground) foreground = glfwGetWin32Window(studio);
            monitor = MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST);
            dpiScale = std::clamp(static_cast<float>(GetDpiForWindow(foreground)) / 96.0f, 1.0f, 3.0f);
            repaint = true;
        }
        opacity = std::clamp(opacity + static_cast<float>(std::min(elapsed, 0.05)) * (active ? 7.0f : -3.6f), 0.0f, 1.0f);
        if (opacity == 0.0f) {
            if (window && IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
            return;
        }
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) {
            monitor = MonitorFromWindow(glfwGetWin32Window(studio), MONITOR_DEFAULTTOPRIMARY);
            if (!GetMonitorInfoW(monitor, &info)) return;
        }
        if (!window) {
            window = CreateWindowExW(overlayStyles, L"STATIC", L"compAInion Transcript", WS_POPUP,
                                     0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!window) fail("Could not create the transcript overlay");
            setCaptureHidden(captureHidden);
        }
        reveal(now);
        timeWords(now);
        if (auto text = target.substr(0, shown); repaint || fading || text != painted) {
            paint(text, now);
            painted = std::move(text);
            repaint = false;
        }
        const auto& area = info.rcWork;
        // The microphone overlay is 42 high and sits 20 above the edge.
        const POINT position{area.left + (area.right - area.left - bitmap.size.cx) / 2,
                             area.bottom - bitmap.size.cy - std::lround((aboveMeter ? 66.0f : 20.0f) * dpiScale)};
        bitmap.present(window, position, static_cast<BYTE>(std::lround(opacity * 255.0f)));
    }

    void setCaptureHidden(bool hidden) {
        captureHidden = hidden;
        if (window) SetWindowDisplayAffinity(window, hidden ? excludeFromCapture : WDA_NONE);
    }
};

TranscriptOverlay::TranscriptOverlay(std::filesystem::path file) : impl_(std::make_unique<Impl>(std::move(file))) {}
TranscriptOverlay::~TranscriptOverlay() = default;
void TranscriptOverlay::update(double now, bool enabled, bool aboveMeter, GLFWwindow* studioWindow) {
    impl_->update(now, enabled, aboveMeter, studioWindow);
}
bool TranscriptOverlay::advance(double now, bool enabled) { return impl_->advance(now, enabled); }
bool TranscriptOverlay::showing() const { return impl_->opacity > 0.0f; }
void TranscriptOverlay::setCaptureHidden(bool hidden) { impl_->setCaptureHidden(hidden); }
TranscriptOverlay::Picture TranscriptOverlay::draw(std::string_view text, float scale) {
    Impl overlay{std::filesystem::path{}};
    overlay.dpiScale = scale;
    overlay.paint(wide(text));
    const auto& bitmap = overlay.bitmap;
    const auto* bytes = static_cast<const std::uint8_t*>(bitmap.pixels);
    return {bitmap.size.cx, bitmap.size.cy, overlay.lines,
            {bytes, bytes + static_cast<std::size_t>(bitmap.size.cx) * bitmap.size.cy * 4}};
}

struct QuestionOverlay::Impl {
    static constexpr float width = 400.0f, height = 102.0f, margin = 4.0f, padding = 18.0f;
    static constexpr float buttonWidth = 76.0f, buttonHeight = 30.0f, buttonGap = 8.0f, fontSize = 15.0f;
    static constexpr double waitSeconds = 15.0;
    // A click meant for the app underneath must not answer a question that just appeared.
    static constexpr double settleSeconds = 0.5;
    static constexpr wchar_t windowClass[] = L"compAInionQuestion";

    HWND window{};
    HMONITOR monitor{};
    LayeredBitmap bitmap, mask;
    std::wstring question;
    double lastFrame{}, shownFor{};
    float dpiScale = 1.0f, opacity = 0.0f;
    int hovered = -1, pressed = -1; // 0 = No, 1 = Yes.
    bool captureHidden = false, repaint = true;
    Answer answer = Answer::None;

    ~Impl() {
        if (window) DestroyWindow(window);
    }

    // In pixels from the top left of the window.
    RECT button(int index) const {
        const float right = margin + width - padding - (index == 1 ? 0.0f : buttonWidth + buttonGap);
        const float bottom = margin + height - padding + 4.0f;
        return {std::lround((right - buttonWidth) * dpiScale), std::lround((bottom - buttonHeight) * dpiScale),
                std::lround(right * dpiScale), std::lround(bottom * dpiScale)};
    }

    int buttonAt(LPARAM position) const {
        const POINT point{static_cast<short>(LOWORD(position)), static_cast<short>(HIWORD(position))};
        for (int index = 0; index < 2; ++index) {
            const auto area = button(index);
            if (PtInRect(&area, point)) return index;
        }
        return -1;
    }

    static LRESULT CALLBACK message(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!self) return DefWindowProcW(window, message, wparam, lparam);
        const auto hover = [&](int index) {
            if (std::exchange(self->hovered, index) != index) self->repaint = true;
        };
        switch (message) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            TrackMouseEvent(&track);
            hover(self->buttonAt(lparam));
            SetCursor(LoadCursorW(nullptr, self->hovered >= 0 ? IDC_HAND : IDC_ARROW));
            return 0;
        }
        case WM_MOUSELEAVE:
            self->pressed = -1;
            hover(-1);
            return 0;
        case WM_LBUTTONDOWN:
            self->pressed = self->shownFor >= settleSeconds ? self->buttonAt(lparam) : -1;
            return 0;
        case WM_LBUTTONUP:
            if (const int index = std::exchange(self->pressed, -1); index >= 0 && index == self->buttonAt(lparam))
                self->answer = index == 1 ? Answer::Yes : Answer::No;
            return 0;
        default: return DefWindowProcW(window, message, wparam, lparam);
        }
    }

    void paint() {
        const SIZE size{std::lround((width + 2 * margin) * dpiScale), std::lround((height + 2 * margin) * dpiScale)};
        bitmap.resize(size.cx, size.cy);
        mask.resize(size.cx, size.cy);
        std::fill_n(static_cast<std::uint8_t*>(mask.pixels), static_cast<std::size_t>(size.cx) * size.cy * 4, std::uint8_t{0});
        const auto font = CreateFontW(-std::lround(fontSize * dpiScale), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                      DEFAULT_PITCH, thoughtTypeface(ThoughtBubbleSettings::interTypeface));
        const auto previousFont = font ? SelectObject(mask.dc, font) : nullptr;
        SetBkMode(mask.dc, TRANSPARENT);
        SetTextColor(mask.dc, RGB(255, 255, 255));
        const std::array buttons{button(0), button(1)};
        RECT area{std::lround((margin + padding) * dpiScale), std::lround((margin + 13.0f) * dpiScale),
                  std::lround((margin + width - padding) * dpiScale), buttons[0].top - std::lround(5.0f * dpiScale)};
        DrawTextW(mask.dc, question.data(), static_cast<int>(question.size()), &area,
                  DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL | DT_END_ELLIPSIS);
        constexpr std::array labels{L"No", L"Yes"};
        for (std::size_t index = 0; index < labels.size(); ++index) {
            auto label = buttons[index];
            DrawTextW(mask.dc, labels[index], -1, &label, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        }
        GdiFlush();
        if (previousFont) SelectObject(mask.dc, previousFont);
        if (font) DeleteObject(font);

        const auto box = [&](float x, float y, float halfWidth, float halfHeight, float radius) {
            const float qx = std::abs(x) - halfWidth + radius, qy = std::abs(y) - halfHeight + radius;
            return std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - radius;
        };
        auto* pixels = static_cast<OverlayPixel*>(bitmap.pixels);
        const auto* glyphs = static_cast<const OverlayPixel*>(mask.pixels);
        for (LONG row = 0; row < size.cy; ++row) {
            const LONG y = size.cy - 1 - row; // The rows are stored bottom first.
            for (LONG x = 0; x < size.cx; ++x) {
                const auto at = row * size.cx + x;
                auto& pixel = pixels[at];
                pixel = {};
                const float dx = (static_cast<float>(x) + 0.5f - size.cx * 0.5f) / dpiScale;
                const float dy = (static_cast<float>(row) + 0.5f - size.cy * 0.5f) / dpiScale;
                paintGraphiteShell(pixel, box(dx, dy, width * 0.5f, height * 0.5f, 16.0f), dy * 42.0f / height, dpiScale);
                float ink = 240.0f;
                for (int index = 0; index < 2; ++index) {
                    const auto& edge = buttons[static_cast<std::size_t>(index)];
                    const float distance = box((x + 0.5f - (edge.left + edge.right) * 0.5f) / dpiScale,
                                               (y + 0.5f - (edge.top + edge.bottom) * 0.5f) / dpiScale,
                                               buttonWidth * 0.5f, buttonHeight * 0.5f, 8.0f);
                    if (distance > 1.0f) continue;
                    const bool lit = hovered == index;
                    const float shade = index == 1 ? (lit ? 255.0f : 228.0f) : (lit ? 74.0f : 52.0f);
                    composite(pixel, shade, shade, shade, coverage(distance, dpiScale));
                    if (index == 1) ink = 18.0f;
                }
                if (const auto glyph = glyphs[at].g) composite(pixel, ink, ink, ink, glyph / 255.0f);
            }
        }
    }

    Answer update(double now, std::string_view text, bool hold, bool aboveMeter, GLFWwindow* studio) {
        const double elapsed = std::min(now - lastFrame, 0.05);
        if (elapsed < 1.0 / 60.0) return Answer::None;
        lastFrame = now;
        if (auto next = wide(text); !next.empty() && next != question) {
            question = std::move(next);
            shownFor = 0.0;
            answer = Answer::None;
            repaint = true;
        }
        const bool visible = !text.empty() && !hold;
        if (visible && opacity == 0.0f) {
            auto foreground = GetForegroundWindow();
            if (!foreground) foreground = glfwGetWin32Window(studio);
            monitor = MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST);
            dpiScale = std::clamp(static_cast<float>(GetDpiForWindow(foreground)) / 96.0f, 1.0f, 3.0f);
            repaint = true;
        }
        opacity = std::clamp(opacity + static_cast<float>(elapsed) * (visible ? 7.0f : -7.0f), 0.0f, 1.0f);
        if (opacity == 0.0f) {
            if (window && IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
            hovered = pressed = -1;
            if (text.empty()) question.clear(); // The same question later starts over.
            return Answer::None;
        }
        if (!window) {
            WNDCLASSW description{};
            description.lpfnWndProc = message;
            description.hInstance = GetModuleHandleW(nullptr);
            description.lpszClassName = windowClass;
            if (!RegisterClassW(&description) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
                fail("Could not register the question window");
            window = CreateWindowExW(overlayStyles & ~WS_EX_TRANSPARENT, windowClass, L"compAInion Question", WS_POPUP,
                                     0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), this);
            if (!window) fail("Could not create the question window");
            setCaptureHidden(captureHidden);
        }
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) {
            monitor = MonitorFromWindow(glfwGetWin32Window(studio), MONITOR_DEFAULTTOPRIMARY);
            if (!GetMonitorInfoW(monitor, &info)) return Answer::None;
        }
        if (std::exchange(repaint, false)) paint();
        const auto& area = info.rcWork;
        const POINT position{area.left + (area.right - area.left - bitmap.size.cx) / 2,
                             area.bottom - bitmap.size.cy - std::lround((aboveMeter ? 66.0f : 20.0f) * dpiScale)};
        bitmap.present(window, position, static_cast<BYTE>(std::lround(opacity * 255.0f)));
        if (!visible) {
            answer = Answer::None;
            return Answer::None;
        }
        if (hovered < 0) shownFor += elapsed;
        if (answer == Answer::None && shownFor >= waitSeconds) return Answer::Ignored;
        return std::exchange(answer, Answer::None);
    }

    void setCaptureHidden(bool hidden) {
        captureHidden = hidden;
        if (window) SetWindowDisplayAffinity(window, hidden ? excludeFromCapture : WDA_NONE);
    }
};

QuestionOverlay::QuestionOverlay() : impl_(std::make_unique<Impl>()) {}
QuestionOverlay::~QuestionOverlay() = default;
QuestionOverlay::Answer QuestionOverlay::update(double now, std::string_view question, bool hold, bool aboveMeter,
                                                GLFWwindow* studioWindow) {
    return impl_->update(now, question, hold, aboveMeter, studioWindow);
}
void QuestionOverlay::setCaptureHidden(bool hidden) { impl_->setCaptureHidden(hidden); }
TranscriptOverlay::Picture QuestionOverlay::draw(std::string_view question, float scale) {
    Impl overlay;
    overlay.dpiScale = scale;
    overlay.question = wide(question);
    overlay.paint();
    const auto& bitmap = overlay.bitmap;
    const auto* bytes = static_cast<const std::uint8_t*>(bitmap.pixels);
    return {bitmap.size.cx, bitmap.size.cy, 1,
            {bytes, bytes + static_cast<std::size_t>(bitmap.size.cx) * bitmap.size.cy * 4}};
}

} // namespace waifu
