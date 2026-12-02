#include "desktop_overlay.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <shellapi.h>
#include <timeapi.h>
#include <windowsx.h>

#define GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_NATIVE_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <stdexcept>
#include <string>
#include <utility>

namespace waifu {
namespace {

constexpr wchar_t windowClass[] = L"WaifuAI.DesktopOverlay";
constexpr UINT trayMessage = WM_APP + 1;
constexpr int peekHotkeyId = 1;
// The microphone meter never takes the mouse.
constexpr DWORD overlayStyles = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                                WS_EX_NOACTIVATE | WS_EX_TOPMOST;
// Cissia's window takes the mouse only on her visible pixels: per-pixel alpha hit testing passes clicks
// on the transparent area through to whatever is underneath. It never takes keyboard focus.
constexpr DWORD avatarStyles = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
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

DesktopOverlay::CornerLayout cornerLayout(const RECT& work, const DesktopPresentation& presentation) {
    constexpr int inset = 10;
    const int width = work.right - work.left;
    const int height = work.bottom - work.top;
    const int headroom = std::min(thoughtHeadroom(presentation.thoughtBubble), std::max(0, height - inset * 2 - 1));
    const int size = std::max(1, std::min({presentation.size, width - inset * 2, height - inset * 2 - headroom}));
    return {width, height,
            presentation.corner % 2 == 1 ? width - size - inset : inset,
            presentation.corner >= 2 ? height - size - inset : inset + headroom, size, headroom};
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
    bool tray{};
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

    void addTray() {
        auto icon = trayIcon();
        icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        icon.uCallbackMessage = trayMessage;
        icon.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        const auto tip = L"compAInion Live (" + wideShortcutName(presentation.openStudio) + L" opens Studio)";
        lstrcpynW(icon.szTip, tip.c_str(), static_cast<int>(std::size(icon.szTip)));
        tray = Shell_NotifyIconW(NIM_ADD, &icon) != FALSE;
        if (tray) {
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
        const auto [key, modifiers] = presentation.peek;
        // Keep plain typing and standalone modifiers available to the focused app.
        if ((modifiers & (GLFW_MOD_CONTROL | GLFW_MOD_ALT)) == 0 || modifierForKey(key)) return;
        const int vk = virtualKey(key, layout);
        if (!vk) return;
        UINT flags = MOD_NOREPEAT;
        if (modifiers & GLFW_MOD_CONTROL) flags |= MOD_CONTROL;
        if (modifiers & GLFW_MOD_SHIFT) flags |= MOD_SHIFT;
        if (modifiers & GLFW_MOD_ALT) flags |= MOD_ALT;
        peekHotkeyRegistered = RegisterHotKey(window, peekHotkeyId, flags, static_cast<UINT>(vk)) != FALSE;
    }

    void pollPeekShortcut() {
        if (!presentation.cornerPeek || presentation.activation != PeekActivation::ToggleShortcut) return;
        updatePeekHotkey(foregroundKeyboardLayout());
        const bool held = DesktopOverlay::globalShortcutDown(presentation.peek);
        const bool wasHeld = std::exchange(peekShortcutDown, held);
        if (!peekHotkeyRegistered && held && !wasHeld) peekToggled = !peekToggled;
    }

    void open(GLFWwindow* studio, const DesktopPresentation& options) {
        createWindow();
        unregisterPeekHotkey();
        presentation = options;
        peekEngaged = peekToggled = false;
        peekShortcutDown = presentation.cornerPeek && DesktopOverlay::globalShortcutDown(presentation.peek);
        if (presentation.cornerPeek && presentation.activation == PeekActivation::ToggleShortcut)
            updatePeekHotkey(foregroundKeyboardLayout());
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
        addTray();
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
        if (tray) {
            auto icon = trayIcon();
            Shell_NotifyIconW(NIM_DELETE, &icon);
            tray = false;
        }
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
        // Automatic visibility follows the reply only. Listening still follows the actual shortcut.
        const bool showPortrait = peekEngaged || replying;
        const float delta = std::clamp(elapsed, 0.0f, 0.05f);
        peekVisibility = std::clamp(peekVisibility + delta * (showPortrait ? 6.5f : -5.0f), 0.0f, 1.0f);
        if (peekVisibility == 0.0f) {
            if (IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
            return {};
        }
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
        anchor.x = std::clamp(anchor.x, area.left + 40, area.right - 40);
        anchor.y = std::clamp(anchor.y, area.top + 80, area.bottom + bitmap.size.cy / 2);
        monitor = nearest;
    }

    void moveWindowNow() {
        // Move immediately instead of waiting for the next 30 fps frame, so dragging feels attached.
        position = {anchor.x - bitmap.size.cx / 2, anchor.y - bitmap.size.cy};
        SetWindowPos(window, nullptr, position.x, position.y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }

    bool handleMouse(UINT message, WPARAM wparam) {
        POINT cursor{};
        GetCursorPos(&cursor);
        switch (message) {
        case WM_MOUSEACTIVATE:
            return true; // Answered with MA_NOACTIVATE below: never steal focus from the user's app.
        case WM_LBUTTONDOWN:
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
            if (moving) {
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
            if (message == WM_LBUTTONUP) moving = false;
            else rotating = false;
            if (!moving && !rotating) ReleaseCapture();
            return true;
        case WM_CAPTURECHANGED:
            moving = rotating = false;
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
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        const auto openLabel = L"Open Studio\t" + wideShortcutName(presentation.openStudio);
        AppendMenuW(menu, MF_STRING, 1, openLabel.c_str());
        AppendMenuW(menu, MF_STRING, 2, L"Exit compAInion");
        SetForegroundWindow(window);
        switch (TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                               cursor.x, cursor.y, 0, window, nullptr)) {
        case 1: action = Action::OpenStudio; break;
        case 2: action = Action::Exit; break;
        }
        DestroyMenu(menu);
        PostMessageW(window, WM_NULL, 0, 0);
    }

    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self && self->active) {
            if (message == self->taskbarCreated) {
                self->addTray();
                return 0;
            }
            if (message == WM_CLOSE) {
                self->action = Action::Exit;
                return 0;
            }
            if (message == WM_HOTKEY && wparam == peekHotkeyId && self->peekHotkeyRegistered) {
                self->peekToggled = !self->peekToggled;
                return 0;
            }
            if (!self->presentation.cornerPeek && self->handleMouse(message, wparam)) {
                return message == WM_MOUSEACTIVATE ? MA_NOACTIVATE : 0;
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
        return DefWindowProcW(window, message, wparam, lparam);
    }
};

DesktopOverlay::DesktopOverlay() : impl_(std::make_unique<Impl>()) {}
DesktopOverlay::~DesktopOverlay() = default;
void DesktopOverlay::open(GLFWwindow* studioWindow, const DesktopPresentation& presentation) {
    impl_->open(studioWindow, presentation);
}
void DesktopOverlay::close() { impl_->close(); }
DesktopOverlay::Action DesktopOverlay::takeAction() {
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
    // WDA_EXCLUDEFROMCAPTURE (Windows 10 2004 and later): the window disappears from screenshots and
    // recordings while staying visible on screen.
    constexpr DWORD excludeFromCapture = 0x00000011;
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
    if (!impl_->active || !presentation.cornerPeek || !presentation.listenWithPeek) return std::nullopt;
    if (presentation.activation == PeekActivation::ToggleShortcut) return impl_->peekToggled;
    if (presentation.activation == PeekActivation::HoldShortcut) return globalShortcutDown(presentation.peek);
    return impl_->peekEngaged;
}

void DesktopOverlay::present(std::string_view thought) {
    if (impl_->presentation.cornerPeek && impl_->bitmap.size.cy > impl_->portraitSize) {
        composeThoughtBubble({impl_->bitmap.size.cx, impl_->bitmap.size.cy, impl_->bitmap.pixels},
                             impl_->portraitSize, impl_->presentation.thoughtBubble, thought);
    }
    const auto opacity = impl_->presentation.cornerPeek ? smoothstep(0.0f, 1.0f, impl_->peekVisibility) : 1.0f;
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

struct MicrophoneOverlay::Impl {
    static constexpr int columns = 32;
    static constexpr float width = 166.0f, height = 42.0f;

    std::filesystem::path levelFile;
    HWND window{};
    HMONITOR monitor{};
    LayeredBitmap bitmap;
    std::array<float, columns> levels{};
    std::uint64_t lastSample{};
    double nextFrame{}, lastLevelAt{};
    float dpiScale = 1.0f;
    float opacity = 0.0f;
    float latestLevel = 0.0f;
    bool capturing = false;

    explicit Impl(std::filesystem::path file) : levelFile(std::move(file)) {}

    ~Impl() {
        if (window) DestroyWindow(window);
    }

    void paint() {
        auto* pixels = static_cast<OverlayPixel*>(bitmap.pixels);
        const float scale = dpiScale;
        constexpr float spacing = 4.0f, rowSpacing = 3.6f;
        constexpr float first = (width - spacing * (columns - 1)) * 0.5f;
        std::array<float, columns> taper{};
        for (int column = 0; column < columns; ++column) {
            const auto edge = std::min(column, columns - 1 - column);
            const float progress = std::min(1.0f, static_cast<float>(edge) / 7.0f);
            taper[column] = progress * progress * (3.0f - 2.0f * progress);
        }
        for (LONG y = 0; y < bitmap.size.cy; ++y) {
            const float py = (static_cast<float>(y) + 0.5f) / scale;
            for (LONG x = 0; x < bitmap.size.cx; ++x) {
                const float px = (static_cast<float>(x) + 0.5f) / scale;
                auto& pixel = pixels[y * bitmap.size.cx + x];
                pixel = {};
                const float dx = std::max(0.0f, std::abs(px - width * 0.5f) - 62.0f);
                const float dy = py - height * 0.5f - 1.0f;
                const float body = std::hypot(dx, dy) - 16.0f;
                paintGraphiteShell(pixel, body, dy, scale);

                if (body > -1.0f) continue;
                const int column = static_cast<int>(std::lround((px - first) / spacing));
                const int row = static_cast<int>(std::lround(dy / rowSpacing));
                if (column < 0 || column >= columns || std::abs(row) > 3) continue;
                const float edge = taper[column];
                const float reach = 0.16f + 3.18f * levels[column] * edge;
                const float light = std::clamp(reach - static_cast<float>(std::abs(row)), 0.0f, 1.0f);
                const float distance = std::hypot(px - first - spacing * column, dy - rowSpacing * row);
                const float shade = 152.0f + 96.0f * light;
                const float alpha = edge * (0.17f + 0.83f * light);
                composite(pixel, shade, shade, shade,
                          alpha * coverage(distance - (0.87f + 0.44f * light), scale));
            }
        }
    }

    void update(double now, bool enabled, GLFWwindow* studio) {
        if (now < nextFrame) return;
        nextFrame = now + 1.0 / 30.0;
        if (enabled) {
            std::ifstream input(levelFile);
            std::uint64_t sequence{};
            float sample{};
            if (input >> sequence >> sample && sequence != lastSample && std::isfinite(sample)) {
                lastSample = sequence;
                lastLevelAt = now;
                capturing = sample >= 0.0f;
                latestLevel = std::sqrt(std::clamp(sample / 0.13f, 0.0f, 1.0f));
            }
        }
        const bool visible = enabled && capturing && now - lastLevelAt < 0.28;
        if (visible && opacity == 0.0f) {
            auto target = GetForegroundWindow();
            if (!target) target = glfwGetWin32Window(studio);
            monitor = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
            dpiScale = std::clamp(static_cast<float>(GetDpiForWindow(target)) / 96.0f, 1.0f, 3.0f);
            levels.fill(0.0f);
        }
        opacity = std::clamp(opacity + (visible ? 0.38f : -0.26f), 0.0f, 1.0f);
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
            window = CreateWindowExW(overlayStyles, L"STATIC", L"compAInion Microphone", WS_POPUP,
                                     0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!window) fail("Could not create the microphone overlay");
        }
        const float level = std::lerp(levels.back(), visible ? latestLevel : 0.0f, 0.58f);
        std::move(levels.begin() + 1, levels.end(), levels.begin());
        levels.back() = level;
        bitmap.resize(std::lround(width * dpiScale), std::lround(height * dpiScale));
        paint();
        const auto& area = info.rcWork;
        const POINT position{area.left + (area.right - area.left - bitmap.size.cx) / 2,
                             area.bottom - bitmap.size.cy - std::lround(20.0f * dpiScale)};
        bitmap.present(window, position, static_cast<BYTE>(std::lround(opacity * 255.0f)));
    }
};

MicrophoneOverlay::MicrophoneOverlay(std::filesystem::path file) : impl_(std::make_unique<Impl>(std::move(file))) {}
MicrophoneOverlay::~MicrophoneOverlay() = default;
void MicrophoneOverlay::update(double now, bool enabled, GLFWwindow* studioWindow) {
    impl_->update(now, enabled, studioWindow);
}

} // namespace waifu
