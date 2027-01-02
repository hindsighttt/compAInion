#ifdef _WIN32 // src/mac/window_frame.mm is the one for macOS.
#include "window_frame.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <windowsx.h>

#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#include <algorithm>
#include <stdexcept>

namespace waifu {
namespace {

constexpr const wchar_t* frameProperty = L"compAInionWindowFrame";

int resizeBorder(HWND window) {
    const UINT dpi = GetDpiForWindow(window);
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

// A maximized window that covers the whole monitor would keep an auto-hidden taskbar from sliding in.
void leaveRoomForHiddenTaskbar(HWND window, RECT& client) {
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const auto hidden = [&](UINT edge) {
        APPBARDATA bar{sizeof(bar)};
        bar.uEdge = edge;
        bar.rc = monitor.rcMonitor;
        return SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar) != 0;
    };
    if (hidden(ABE_BOTTOM)) client.bottom -= 2;
    else if (hidden(ABE_TOP)) client.top += 2;
    else if (hidden(ABE_LEFT)) client.left += 2;
    else if (hidden(ABE_RIGHT)) client.right -= 2;
}

} // namespace

struct WindowFrame::Native {
    static HWND window(const WindowFrame& frame) { return static_cast<HWND>(frame.handle_); }

    static Button buttonFor(WPARAM hit) {
        switch (hit) {
        case HTMINBUTTON: return Button::Minimize;
        case HTMAXBUTTON: return Button::Maximize;
        case HTCLOSE: return Button::Close;
        default: return Button::None;
        }
    }

    // Hit code for a point inside the client area, which reaches up to the window's top edge.
    static LRESULT hitTest(const WindowFrame& frame, POINT screen) {
        const HWND window = Native::window(frame);
        POINT point = screen;
        RECT client{};
        ScreenToClient(window, &point);
        GetClientRect(window, &client);
        const Layout& layout = frame.layout_;
        if (point.y < 0 || point.y >= layout.height || point.x < 0 || point.x >= client.right) return HTCLIENT;
        // Half the usual border, so the menus and buttons keep most of their height.
        if (!IsZoomed(window) && point.y < resizeBorder(window) / 2) return HTTOP;
        if (layout.covered) return HTCLIENT;
        const auto inside = [&](const Box& box) {
            return point.x >= box.left && point.x < box.right && point.y >= box.top && point.y < box.bottom;
        };
        constexpr LRESULT hits[]{HTMINBUTTON, HTMAXBUTTON, HTCLOSE};
        for (std::size_t i = 0; i < layout.buttons.size(); ++i)
            if (inside(layout.buttons[i])) return hits[i];
        return std::ranges::any_of(layout.controls, inside) ? HTCLIENT : HTCAPTION;
    }

    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = static_cast<WindowFrame*>(GetPropW(window, frameProperty));
        if (!self) return DefWindowProcW(window, message, wparam, lparam);
        const auto previous = [&] {
            return CallWindowProcW(reinterpret_cast<WNDPROC>(self->previousProc_), window, message, wparam, lparam);
        };
        switch (message) {
        case WM_NCCALCSIZE: {
            if (!wparam) break;
            // Keep the side and bottom borders, and give the title bar's space to the client area.
            RECT& client = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0];
            const LONG top = client.top;
            if (const LRESULT result = previous()) return result;
            client.top = top;
            if (IsZoomed(window)) {
                client.top += resizeBorder(window); // This much of a maximized window is off screen.
                leaveRoomForHiddenTaskbar(window, client);
            }
            return 0;
        }
        case WM_NCHITTEST: {
            const LRESULT result = previous();
            if (result != HTCLIENT) return result;
            return hitTest(*self, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
        }
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            // Windows would draw its own old-style buttons while it tracks the press.
            self->pressed_ = buttonFor(wparam);
            if (self->pressed_ != Button::None) return 0;
            break;
        case WM_NCLBUTTONUP: {
            const Button button = buttonFor(wparam);
            const bool clicked = button != Button::None && button == self->pressed_;
            self->pressed_ = Button::None;
            if (button == Button::None) break;
            if (clicked) {
                const WPARAM command = button == Button::Minimize ? SC_MINIMIZE
                    : button == Button::Close                     ? SC_CLOSE
                    : IsZoomed(window)                            ? SC_RESTORE
                                                                  : SC_MAXIMIZE;
                PostMessageW(window, WM_SYSCOMMAND, command, lparam);
            }
            return 0;
        }
        default: break;
        }
        return previous();
    }

    static void refresh(HWND window) {
        SetWindowPos(window, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
    }
};

WindowFrame::WindowFrame(GLFWwindow* window) : handle_(glfwGetWin32Window(window)) {
    const HWND native = Native::window(*this);
    if (!SetPropW(native, frameProperty, this)) throw std::runtime_error("Could not set up the Studio title bar");
    previousProc_ = reinterpret_cast<void*>(GetWindowLongPtrW(native, GWLP_WNDPROC));
    SetWindowLongPtrW(native, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Native::proc));
    Native::refresh(native);
}

WindowFrame::~WindowFrame() {
    const HWND native = Native::window(*this);
    SetWindowLongPtrW(native, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(previousProc_));
    RemovePropW(native, frameProperty);
}

WindowFrame::Button WindowFrame::hovered() const {
    POINT point{};
    if (!GetCursorPos(&point) || WindowFromPoint(point) != Native::window(*this)) return Button::None;
    return Native::buttonFor(static_cast<WPARAM>(Native::hitTest(*this, point)));
}

WindowFrame::Button WindowFrame::pressed() const {
    const int key = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    return pressed_ != Button::None && GetAsyncKeyState(key) < 0 && hovered() == pressed_ ? pressed_ : Button::None;
}

bool WindowFrame::maximized() const { return IsZoomed(Native::window(*this)) != 0; }
bool WindowFrame::focused() const { return GetForegroundWindow() == Native::window(*this); }

} // namespace waifu

#endif
