#include "desktop_overlay.hpp"
#include "overlay_drawing.hpp"

#ifdef __APPLE__
#include "mac/overlay_keys.hpp"
#include "mac/overlay_tray.hpp"
#else
#include <dwmapi.h>
#include <shellapi.h>
#include <timeapi.h>
#include <windowsx.h>
#include "wide_text.hpp"

#define GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_NATIVE_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#endif

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>

namespace waifu {
namespace {

#ifdef _WIN32
constexpr wchar_t windowClass[] = L"WaifuAI.DesktopOverlay";
constexpr UINT trayMessage = WM_APP + 1;
#endif
constexpr int peekHotkeyId = 1;
constexpr int dictationHotkeyId = 2;
#ifdef _WIN32
constexpr int altMaskKey = 0xE8; // A virtual key Windows leaves unassigned.
constexpr UINT_PTR menuTimerId = 1;
// Her window takes the mouse only on her visible pixels: per-pixel alpha hit testing passes clicks
// on the transparent area through to whatever is underneath. It never takes keyboard focus.
constexpr DWORD avatarStyles = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
#endif
constexpr float minimumScale = 0.35f;
constexpr float maximumScale = 2.5f;

// A length in the settings, in screen pixels.
LONG px(LONG length) {
#ifdef __APPLE__
    return std::lround(static_cast<float>(length) * pixelScale());
#else
    return length;
#endif
}

#ifdef __APPLE__
// A key is the same place on the keyboard in every layout, so there is only one.
using HKL = const void*;
HKL foregroundKeyboardLayout() { return &minimumScale; }

const wchar_t* const IDC_SIZENWSE = L"\\";
const wchar_t* const IDC_SIZENESW = L"/";
const wchar_t* const IDC_SIZEWE = L"-";
const wchar_t* const IDC_SIZENS = L"|";

void UnregisterHotKey(const HWND&, int id) { mac::releaseShortcut(id); }
#else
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

#endif

#ifdef _WIN32
std::wstring wideShortcutName(Shortcut shortcut) { return wide(shortcutName(shortcut)); }

#endif

// In the pixels of the work area. pixels is how many of them one in the settings is.
DesktopOverlay::CornerLayout cornerLayout(const RECT& work, const DesktopPresentation& presentation, float pixels = 1.0f) {
    const auto scaled = [pixels](int length) { return static_cast<int>(static_cast<float>(length) * pixels); };
    const int inset = scaled(10);
    const int width = static_cast<int>(work.right - work.left);
    const int height = static_cast<int>(work.bottom - work.top);
    if (presentation.card.enabled) {
        // The card has no headroom: its surface is the card plus room for the shadow, parked in the chosen corner.
        const int cardInset = scaled(12);
        const int size = std::max(1, std::min(scaled(presentation.card.size + 2 * cardMarginPixels(presentation.card)),
                                              std::min(width, height) - 2 * cardInset));
        return {width, height,
                presentation.corner % 2 == 1 ? width - size - cardInset : cardInset,
                presentation.corner >= 2 ? height - size - cardInset : cardInset, size, 0};
    }
    const int headroom = std::min(scaled(thoughtHeadroom(presentation.thoughtBubble)), std::max(0, height - inset * 2 - 1));
    const int size = std::max(1, std::min({scaled(presentation.size), width - inset * 2, height - inset * 2 - headroom}));
    return {width, height,
            presentation.corner % 2 == 1 ? width - size - inset : inset,
            presentation.corner >= 2 ? height - size - inset : inset + headroom, size, headroom};
}

} // namespace

struct DesktopOverlay::Impl {
    HWND window{};
    HMONITOR monitor{};
    LayeredBitmap bitmap;
    POINT position{};
    int portraitSize{};
    bool openStudioDown{};
#ifdef __APPLE__
    std::optional<mac::TrayIcon> tray;
#endif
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
#ifdef __APPLE__
        window.overlay->raise();
#else
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
#endif
    }

    bool fullscreenAppInFront() const {
        const auto front = GetForegroundWindow();
        if (!front || front == window) return false;
#ifdef _WIN32
        wchar_t name[32]{};
        GetClassNameW(front, name, 32);
        if (!lstrcmpW(name, L"Progman") || !lstrcmpW(name, L"WorkerW")) return false; // The desktop itself.
#endif
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info)) return false;
        RECT bounds{};
        if (!GetWindowRect(front, &bounds)) return false;
        return bounds.left <= info.rcMonitor.left && bounds.top <= info.rcMonitor.top &&
               bounds.right >= info.rcMonitor.right && bounds.bottom >= info.rcMonitor.bottom;
    }
    Action action = Action::None;
#ifdef _WIN32
    UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
#endif

    ~Impl() {
        close();
#ifdef _WIN32
        if (trayShown) {
            auto icon = trayIcon();
            Shell_NotifyIconW(NIM_DELETE, &icon);
        }
#endif
        if (window) DestroyWindow(window);
    }

#ifdef __APPLE__
    void createWindow() {
        if (window) return;
        // Not over full-screen apps, which have a space of their own. Clicks on her transparent pixels go through.
        window.overlay = new mac::OverlayWindow("compAInion Live", [this](const mac::OverlayMouse& mouse) {
            return active && !presentation.cornerPeek && handleMouse(windowsMessage(mouse), wheelParameter(mouse.notches));
        }, false);
    }

    void updateTray() {
        if (!tray) {
            tray.emplace([this](mac::TrayIcon::Choice choice) {
                action = choice == mac::TrayIcon::Choice::OpenStudio ? Action::OpenStudio
                       : choice == mac::TrayIcon::Choice::Exit ? Action::Exit : Action::CopyDictation;
            });
            tray->whileMenuOpen([this] { if (menuWork) menuWork(); });
            tray->setDictationAvailable(dictationAvailable);
            mac::stayAwake(); // Her shortcuts and voice go on while nothing of the app can be seen.
        }
        tray->setShortcut(shortcutName(presentation.openStudio));
        tooltipShortcut = presentation.openStudio;
    }

    bool registerShortcut(const HWND&, int id, Shortcut shortcut, HKL) {
        return mac::reserveShortcut(id, shortcut, [this] {
            if (active && peekHotkeyRegistered) peekToggled = !peekToggled;
        });
    }

    void SetCursor(const wchar_t* shape) {
        window.overlay->setCursor(shape == IDC_SIZENWSE ? mac::OverlayCursor::ResizeFalling
                                  : shape == IDC_SIZENESW ? mac::OverlayCursor::ResizeRising
                                  : shape == IDC_SIZEWE ? mac::OverlayCursor::ResizeHorizontal
                                                        : mac::OverlayCursor::ResizeVertical);
    }
#else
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

#endif

    void showTray(const DesktopPresentation& options) {
        createWindow();
        presentation.openStudio = options.openStudio;
        if (trayShown && tooltipShortcut == options.openStudio) return;
        trayShown = true;
        updateTray();
    }

#ifdef _WIN32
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

#endif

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
#ifdef __APPLE__
        window.overlay->setMouseThrough(presentation.cornerPeek);
#else
        const auto styles = GetWindowLongPtrW(window, GWL_EXSTYLE);
        SetWindowLongPtrW(window, GWL_EXSTYLE, presentation.cornerPeek ? styles | WS_EX_TRANSPARENT
                                                                      : styles & ~WS_EX_TRANSPARENT);
#endif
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
#ifdef _WIN32
        if (!active && timeBeginPeriod(1) == TIMERR_NOERROR) fineTimer = true;
#endif
        active = true;
    }

    void close() {
        if (!window) return;
        active = false;
        unregisterPeekHotkey();
#ifdef __APPLE__
        moving = rotating = resizing = false; // Windows says so itself when a window hides.
#else
        if (fineTimer) {
            timeEndPeriod(1);
            fineTimer = false;
        }
#endif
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
        const LONG margin = px(cardMarginPixels(card));
        const LONG limit = std::max(px(100), std::min(area.right - area.left, area.bottom - area.top));
        const LONG body = std::clamp(static_cast<LONG>(std::lround(px(card.size) * scale)), px(80),
                                     std::max(px(80), limit - 2 * margin));
        const LONG side = body + 2 * margin;
        if (!anchored) {
            const LONG inset = px(12);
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
        return {portraitSize, portraitSize, bitmap.pixels, pixelScale()};
    }

    Surface peekSurface(const MONITORINFO& info, float elapsed, bool replying) {
        const auto& work = info.rcWork;
        const auto& display = info.rcMonitor;
        const bool right = presentation.corner % 2 == 1;
        const bool bottom = presentation.corner >= 2;
        const auto layout = cornerLayout(work, presentation, pixelScale());
        const LONG size = layout.size;
        position = {work.left + layout.x, work.top + layout.y - layout.headroom};
        switch (presentation.activation) {
        case PeekActivation::HoldAndHover: {
            const LONG reach = peekEngaged ? size : std::min(size, px(48));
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
        portraitSize = static_cast<int>(size);
        // The GL readback fills the square at the bottom of the same bottom-up bitmap.
        bitmap.resize(size, size + layout.headroom);
        return {portraitSize, portraitSize, bitmap.pixels, pixelScale()};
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
        const auto baseHeight = std::max(px(10), std::min({(area.bottom - area.top) * 3 / 5,
                                                       (area.right - area.left) * 5 / 4, px(900)}));
        if (!anchored) {
            // Default spot: bottom-right corner of the work area, standing on the taskbar edge.
            anchor = {area.right - baseHeight * 4 / 5 / 2 - px(12), area.bottom - px(12)};
            anchored = true;
        }
        const auto tallest = std::max(10L, area.bottom - area.top);
        const auto height = std::clamp(static_cast<LONG>(std::lround(baseHeight * scale)), 10L, tallest);
        const auto width = height * 4 / 5;
        position = {anchor.x - width / 2, anchor.y - height};
        bitmap.resize(width, height);
        return {static_cast<int>(bitmap.size.cx), static_cast<int>(bitmap.size.cy), bitmap.pixels, pixelScale()};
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
            anchor.x = std::clamp(anchor.x, area.left + px(40), area.right - px(40));
            anchor.y = std::clamp(anchor.y, area.top + px(80), area.bottom + bitmap.size.cy / 2);
        }
        monitor = nearest;
    }

    void moveWindowNow() {
        // Move immediately instead of waiting for the next 30 fps frame, so dragging feels attached.
        position = {anchor.x - bitmap.size.cx / 2, anchor.y - bitmap.size.cy};
#ifdef __APPLE__
        window.overlay->move(position.x, position.y);
#else
        SetWindowPos(window, nullptr, position.x, position.y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
#endif
    }

    static constexpr int zoneLeft = 1, zoneRight = 2, zoneTop = 4, zoneBottom = 8;

    // The card's body (without its shadow margin) in screen pixels, where she was last drawn.
    RECT cardBody() const {
        const LONG margin = px(cardMarginPixels(presentation.card));
        return {position.x + margin, position.y + margin, position.x + bitmap.size.cx - margin,
                position.y + bitmap.size.cy - margin};
    }

    // Which edges of the card the pointer is on, for resizing it like a window. Zero in the middle.
    int cardZone(POINT cursor) const {
        if (!presentation.card.enabled || bitmap.size.cx <= 0) return 0;
        const auto body = cardBody();
        const LONG grip = px(9), outside = px(4);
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
        const LONG normal = px(card.size);
        const LONG wantedWidth = (resizeZone & zoneLeft) ? grabBody.right - cursor.x
                               : (resizeZone & zoneRight) ? cursor.x - grabBody.left : 0;
        const LONG wantedHeight = (resizeZone & zoneTop) ? grabBody.bottom - cursor.y
                                : (resizeZone & zoneBottom) ? cursor.y - grabBody.top : 0;
        const float minimum = static_cast<float>(px(80)) / static_cast<float>(normal);
        const float maximum = std::max(maximumScale, static_cast<float>(px(1600)) / static_cast<float>(normal));
        scale = std::clamp(static_cast<float>(std::max(wantedWidth, wantedHeight)) / static_cast<float>(normal),
                           minimum, maximum);
        const LONG body = std::max(px(80), static_cast<LONG>(std::lround(normal * scale)));
        const LONG margin = px(cardMarginPixels(card));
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
#ifdef __APPLE__
            SetCursor(shape);
#else
            SetCursor(LoadCursorW(nullptr, shape));
#endif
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

#ifdef _WIN32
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
#endif
};

DesktopOverlay::DesktopOverlay() : impl_(std::make_unique<Impl>()) {}
DesktopOverlay::~DesktopOverlay() = default;
void DesktopOverlay::open(GLFWwindow* studioWindow, const DesktopPresentation& presentation) {
    impl_->open(studioWindow, presentation);
}
void DesktopOverlay::close() { impl_->close(); }
void DesktopOverlay::showTray(const DesktopPresentation& presentation) { impl_->showTray(presentation); }
void DesktopOverlay::setDictationAvailable(bool available) {
    impl_->dictationAvailable = available;
#ifdef __APPLE__
    if (impl_->tray) impl_->tray->setDictationAvailable(available);
#endif
}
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
DesktopOverlay::ViewInput DesktopOverlay::takeViewInput() {
    auto input = std::exchange(impl_->view, ViewInput{});
    // The same movement of the hand turns her as far on every screen.
    input.rotateX /= pixelScale();
    input.rotateY /= pixelScale();
    return input;
}

std::optional<DesktopOverlay::Placement> DesktopOverlay::placement() const {
    if (!impl_->anchored) return std::nullopt;
#ifdef __APPLE__
    // Saved in points, so she stands in the same spot when another screen has changed the scale.
    const float points = 1.0f / pixelScale();
    return Placement{std::lround(static_cast<float>(impl_->anchor.x) * points),
                     std::lround(static_cast<float>(impl_->anchor.y) * points), impl_->scale};
#else
    return Placement{impl_->anchor.x, impl_->anchor.y, impl_->scale};
#endif
}

void DesktopOverlay::setCaptureHidden(GLFWwindow* studioWindow, bool hidden) {
#ifdef __APPLE__
    // tools/mac_screen.py leaves compAInion's windows out of the picture itself. See mac/overlay_window.hpp.
    (void)studioWindow, (void)hidden;
#else
    const DWORD affinity = hidden ? excludeFromCapture : WDA_NONE;
    if (impl_->window) SetWindowDisplayAffinity(impl_->window, affinity);
    if (studioWindow) SetWindowDisplayAffinity(glfwGetWin32Window(studioWindow), affinity);
#endif
}

void DesktopOverlay::restorePlacement(Placement placement) {
    if (!std::isfinite(placement.scale)) return;
    impl_->anchor = {px(static_cast<LONG>(placement.x)), px(static_cast<LONG>(placement.y))};
    impl_->scale = std::clamp(placement.scale, minimumScale, maximumScale);
    impl_->anchored = true;
    // A saved spot on a monitor that is no longer connected moves onto the nearest one.
    impl_->keepReachable();
}
std::optional<DesktopOverlay::Area> DesktopOverlay::onScreen() const {
    RECT area{};
    if (!impl_->active || !impl_->window || !IsWindowVisible(impl_->window) || !GetWindowRect(impl_->window, &area)) return std::nullopt;
    return Area{area.left, area.top, area.right, area.bottom};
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
        composeThoughtBubble({static_cast<int>(impl_->bitmap.size.cx), static_cast<int>(impl_->bitmap.size.cy),
                              impl_->bitmap.pixels, pixelScale()},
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
#ifdef __APPLE__
        // Studio's preview thinks in the settings' pixels.
        const auto points = [](LONG length) { return std::lround(static_cast<float>(length) / pixelScale()); };
        const auto& work = info.rcWork;
        return cornerLayout({points(work.left), points(work.top), points(work.right), points(work.bottom)}, presentation);
#else
        return cornerLayout(info.rcWork, presentation);
#endif
    }
    return cornerLayout({0, 0, 1920, 1080}, presentation);
}

#ifdef __APPLE__
bool DesktopOverlay::globalShortcutDown(Shortcut shortcut) { return mac::shortcutHeld(shortcut); }
bool DesktopOverlay::otherKeyDown(Shortcut shortcut) { return mac::otherKeyDown(shortcut); }
void DesktopOverlay::maskAltRelease() {} // Option alone calls no menu here.
#else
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

#endif

ReservedHotkey::~ReservedHotkey() { update({}); }

void ReservedHotkey::update(Shortcut shortcut) {
    // Follows the layout of the app in front, like the Peek shortcut.
    const HKL layout = shortcut.key == GLFW_KEY_UNKNOWN ? nullptr : foregroundKeyboardLayout();
    if (shortcut == shortcut_ && layout == layout_) return;
    if (std::exchange(registered_, false)) UnregisterHotKey({}, dictationHotkeyId);
    shortcut_ = shortcut;
#ifdef __APPLE__
    layout_ = const_cast<void*>(layout);
    if (shortcut.key != GLFW_KEY_UNKNOWN) registered_ = mac::reserveShortcut(dictationHotkeyId, shortcut);
#else
    layout_ = layout;
    if (shortcut.key != GLFW_KEY_UNKNOWN) registered_ = registerShortcut(nullptr, dictationHotkeyId, shortcut, layout);
#endif
}

} // namespace waifu
