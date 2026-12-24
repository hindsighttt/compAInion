#include "window.hpp"

#include "failure.hpp"
#include "ui/kit.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#ifdef SETUP_TESTING
#include <fstream>
#endif
#include <utility>
#include <vector>

#include <d3d11.h>
#include <dwmapi.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wrl/client.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND window, UINT message, WPARAM wparam, LPARAM lparam);

namespace setup {
using Microsoft::WRL::ComPtr;
namespace {

constexpr const wchar_t* windowClass = L"compAInionSetup";
constexpr float corner = 30, opensWith = 72, openSeconds = 0.8f, closeSeconds = 0.18f;
constexpr float shadowReach = 120, shadowDrop = 40, shadowBlur = 90, shadowShrink = 20;

void check(HRESULT result) {
    if (FAILED(result)) throw Failure(Failure::Kind::Other, {}, static_cast<unsigned long>(result));
}

// A picture that Windows blends onto the desktop.
struct Layer {
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = nullptr;
    HGDIOBJ before = nullptr;
    unsigned* pixels = nullptr;
    SIZE size{};
    ~Layer() {
        release();
        DeleteDC(dc);
    }
    Layer() = default;
    Layer(const Layer&) = delete;
    Layer& operator=(const Layer&) = delete;
    void release() {
        if (!bitmap) return;
        SelectObject(dc, before);
        DeleteObject(bitmap);
        bitmap = nullptr;
    }
    void resize(int width, int height) {
        release();
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
        if (!bitmap) throw Failure(ERROR_NOT_ENOUGH_MEMORY);
        before = SelectObject(dc, bitmap);
        size = {width, height};
    }
    void show(HWND window, float opacity) {
        POINT origin{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, static_cast<BYTE>(std::lround(std::clamp(opacity, 0.0f, 1.0f) * 255)), AC_SRC_ALPHA};
        UpdateLayeredWindow(window, nullptr, nullptr, &size, dc, &origin, 0, &blend, ULW_ALPHA);
    }
};

// How far a point is outside a rounded box around the origin.
float roundedBox(float x, float y, float halfWidth, float halfHeight, float radius) {
    const float qx = std::abs(x) - halfWidth + radius, qy = std::abs(y) - halfHeight + radius;
    return std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - radius;
}

unsigned faded(unsigned pixel, float amount) {
    const auto part = [&](int shift) { return static_cast<unsigned>(static_cast<float>((pixel >> shift) & 255) * amount + 0.5f) << shift; };
    return part(0) | part(8) | part(16) | part(24);
}

} // namespace

struct Window::Native {
    Window& owner;
    HWND window = nullptr, shadow = nullptr;
    Layer picture, shade;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> target, readable;
    ComPtr<ID3D11RenderTargetView> view;
    ComPtr<ITaskbarList3> taskbar;
    float scale = 1, shadowOpacity = -1;
    bool running = true, drawing = false, animations = true, awake = false;
    double openedAt = -1, closingAt = -1;
    std::function<void()> dialog;
    UINT taskbarReady = RegisterWindowMessageW(L"TaskbarButtonCreated");

    explicit Native(Window& o) : owner(o) {}

    [[nodiscard]] int width() const { return static_cast<int>(std::lround(windowWidth * scale)); }
    [[nodiscard]] int height() const { return static_cast<int>(std::lround(windowHeight * scale)); }

    void fit(UINT dpi) {
        MONITORINFO monitor{sizeof(monitor)};
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
        const auto room = [&](LONG a, LONG b, float need) { return static_cast<float>(b - a) / need; };
#ifdef SETUP_TESTING
        wchar_t otherDpi[8]{};
        if (GetEnvironmentVariableW(L"SETUP_DPI", otherDpi, 8)) dpi = static_cast<UINT>(_wtoi(otherDpi));
#endif
        scale = std::min({static_cast<float>(dpi) / 96, room(monitor.rcWork.left, monitor.rcWork.right, windowWidth + 24),
                          room(monitor.rcWork.top, monitor.rcWork.bottom, windowHeight + 24)});
        ui::setScale(scale);
        picture.resize(width(), height());
        D3D11_TEXTURE2D_DESC wanted{static_cast<UINT>(width()), static_cast<UINT>(height()), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        view.Reset();
        check(device->CreateTexture2D(&wanted, nullptr, target.ReleaseAndGetAddressOf()));
        check(device->CreateRenderTargetView(target.Get(), nullptr, &view));
        wanted.Usage = D3D11_USAGE_STAGING;
        wanted.BindFlags = 0;
        wanted.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check(device->CreateTexture2D(&wanted, nullptr, readable.ReleaseAndGetAddressOf()));
        makeShadow();
    }

    void makeShadow() {
        const int w = static_cast<int>(std::lround((windowWidth + 2 * shadowReach) * scale)), h = static_cast<int>(std::lround((windowHeight + 2 * shadowReach) * scale));
        shade.resize(w, h);
        const float k = 1 / (shadowBlur * 0.5f * std::sqrt(2.0f));
        const auto cover = [&](int count, float length, float shift) {
            std::vector<float> line(static_cast<std::size_t>(count));
            for (std::size_t i = 0; i < line.size(); ++i) {
                const float at = (static_cast<float>(i) + 0.5f) / scale - shadowReach - shift;
                line[i] = 0.5f * (std::erf((at - shadowShrink) * k) - std::erf((at - length + shadowShrink) * k));
            }
            return line;
        };
        const auto across = cover(w, windowWidth, 0), down = cover(h, windowHeight, shadowDrop);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const float px = (static_cast<float>(x) + 0.5f) / scale - shadowReach - windowWidth * 0.5f, py = (static_cast<float>(y) + 0.5f) / scale - shadowReach - windowHeight * 0.5f;
                const float outside = roundedBox(px, py, windowWidth * 0.5f, windowHeight * 0.5f, corner);
                const float dark = 0.75f * across[static_cast<std::size_t>(x)] * down[static_cast<std::size_t>(y)];
                // A fine light line around the card, so it stands out on a dark desktop.
                const float line = 0.07f * std::clamp(0.5f + outside * scale, 0.0f, 1.0f) * std::clamp((1 - outside) * scale + 0.5f, 0.0f, 1.0f);
                const auto alpha = static_cast<unsigned>((line + dark * (1 - line)) * 255 + 0.5f), light = static_cast<unsigned>(line * 255 + 0.5f);
                shade.pixels[y * w + x] = (alpha << 24) | light * 0x010101u;
            }
        shadowOpacity = -1;
    }

    // Behind the card, all in one step: ShowWindow would bring it to the front first, and darken the card.
    void placeShadow() const {
        if (IsIconic(window) || !IsWindowVisible(window)) {
            ShowWindow(shadow, SW_HIDE);
            return;
        }
        RECT r{};
        GetWindowRect(window, &r);
        const int reach = static_cast<int>(std::lround(shadowReach * scale));
        SetWindowPos(shadow, window, r.left - reach, r.top - reach, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    }

    void frame() {
        if (drawing || !running) return;
        owner.tick();
        if (IsIconic(window)) return;
        drawing = true;
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        owner.draw();
        ImGui::Render();
        const float clear[4]{};
        context->OMSetRenderTargets(1, view.GetAddressOf(), nullptr);
        context->ClearRenderTargetView(view.Get(), clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        context->CopyResource(readable.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(context->Map(readable.Get(), 0, D3D11_MAP_READ, 0, &map))) {
            for (int y = 0; y < height(); ++y)
                std::memcpy(picture.pixels + static_cast<std::ptrdiff_t>(y) * width(), static_cast<const char*>(map.pData) + static_cast<std::size_t>(y) * map.RowPitch, static_cast<std::size_t>(width()) * 4);
            context->Unmap(readable.Get(), 0);
        }
        owner.finish({picture.pixels, width(), height(), scale});
        present();
        drawing = false;
    }

    // It opens from the middle, like Studio and the website.
    void present() {
        const double now = ui::now();
        if (openedAt < 0) openedAt = now + 0.05;
        const float time = static_cast<float>(now - openedAt);
        const float open = animations ? ui::bezier(std::clamp(time / openSeconds, 0.0f, 1.0f), 0.76f, 0, 0.24f, 1) : 1;
        const float round = opensWith + (corner - opensWith) * open, halfWidth = windowWidth * 0.5f * open, halfHeight = windowHeight * 0.5f * open;
        const float radius = std::min({round, halfWidth, halfHeight});
        for (int y = 0; y < height(); ++y) {
            const float py = (static_cast<float>(y) + 0.5f) / scale - windowHeight * 0.5f;
            unsigned* row = picture.pixels + static_cast<std::ptrdiff_t>(y) * width();
            // Only the ends of a row can be outside.
            const float safe = std::abs(py) <= halfHeight - radius - 1 ? halfWidth - 1 : halfWidth - radius - 1;
            for (int x = 0; x < width(); ++x) {
                const float px = (static_cast<float>(x) + 0.5f) / scale - windowWidth * 0.5f;
                if (std::abs(px) < safe && std::abs(py) < halfHeight - 1) {
                    x = std::max(x, static_cast<int>((safe + windowWidth * 0.5f) * scale) - 2);
                    continue;
                }
                const float inside = std::clamp(0.5f - roundedBox(px, py, halfWidth, halfHeight, radius) * scale, 0.0f, 1.0f);
                if (inside < 1) row[x] = open > 0 ? faded(row[x], inside) : 0;
            }
        }
        float opacity = 1;
        if (closingAt >= 0) {
            opacity = animations ? 1 - static_cast<float>(now - closingAt) / closeSeconds : 0;
            if (opacity <= 0) running = false;
        }
        GdiFlush();
#ifdef SETUP_TESTING // Every frame as it is shown, to look at animations.
        wchar_t record[1024]{};
        if (GetEnvironmentVariableW(L"SETUP_RECORD", record, 1024)) {
            std::ofstream file(std::wstring(record), std::ios::binary | std::ios::app);
            const float at = time;
            file.write(reinterpret_cast<const char*>(&at), 4).write(reinterpret_cast<const char*>(picture.pixels), static_cast<std::streamsize>(width()) * height() * 4);
        }
#endif
        picture.show(window, opacity);
        const float wanted = opacity * (animations ? ui::ease(std::clamp((time - 0.7f) / 0.4f, 0.0f, 1.0f)) : 1);
        if (wanted != shadowOpacity) shade.show(shadow, shadowOpacity = wanted);
        if (!IsWindowVisible(window)) {
#ifdef SETUP_TESTING // Out of the way of whoever is using the PC.
            ShowWindow(window, SW_SHOWNOACTIVATE);
#else
            ShowWindow(window, SW_SHOWNORMAL);
            SetForegroundWindow(window);
#endif
            placeShadow();
        }
    }

    static LRESULT CALLBACK proc(HWND handle, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams));
        auto* self = reinterpret_cast<Native*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
        if (!self || handle != self->window || !ImGui::GetCurrentContext()) return DefWindowProcW(handle, message, wparam, lparam);
        if (message == self->taskbarReady) {
            CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(self->taskbar.ReleaseAndGetAddressOf()));
            return 0;
        }
#ifdef SETUP_TESTING // Tests send clicks while the real pointer is somewhere else.
        if (message == WM_MOUSELEAVE) return 0;
#endif
        if (ImGui_ImplWin32_WndProcHandler(handle, message, wparam, lparam)) return 1;
        switch (message) {
        case WM_NCHITTEST: {
            POINT at{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(handle, &at);
            const float x = static_cast<float>(at.x) / self->scale, y = static_cast<float>(at.y) / self->scale;
            // The top moves the window, except for its two buttons.
            return y < 48 && !(x > 334 && x < 412 && y > 5 && y < 43) ? HTCAPTION : HTCLIENT;
        }
        case WM_NCLBUTTONDBLCLK: return 0; // There is nothing to maximize.
        case WM_NCRBUTTONUP: return 0;
        case WM_ENTERSIZEMOVE: SetTimer(handle, 1, 10, nullptr); return 0;
        case WM_EXITSIZEMOVE: KillTimer(handle, 1); return 0;
        case WM_TIMER: self->frame(); return 0;
        case WM_WINDOWPOSCHANGED:
            self->placeShadow();
            break;
        case WM_DPICHANGED: {
            const auto* place = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(handle, nullptr, place->left, place->top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            self->fit(HIWORD(wparam));
            SetWindowPos(handle, nullptr, 0, 0, self->width(), self->height(), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_SETTINGCHANGE: self->readAnimations(); break;
        case WM_CLOSE: self->owner.askClose(); return 0;
        case WM_QUERYENDSESSION: return !self->awake;
        case WM_ERASEBKGND: return 1;
        default: break;
        }
        return DefWindowProcW(handle, message, wparam, lparam);
    }

    void readAnimations() {
        BOOL on = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
        animations = on != FALSE;
#ifdef SETUP_TESTING
        if (GetEnvironmentVariableW(L"SETUP_STILL", nullptr, 0)) animations = false;
#endif
        ui::still = !animations;
    }
};

Window::Window(const std::wstring& title) : native_(std::make_unique<Native>(*this)) {
    Native& n = *native_;
    const HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSEXW type{sizeof(type)};
    type.lpfnWndProc = &Native::proc;
    type.hInstance = module;
    type.lpszClassName = windowClass;
    type.hIcon = static_cast<HICON>(LoadImageW(module, L"SETUP_ICON", IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    type.hIconSm = static_cast<HICON>(LoadImageW(module, L"SETUP_ICON", IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    RegisterClassExW(&type);
    n.shadow = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, windowClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, module, nullptr);
    // On the screen with the pointer, where Setup was just opened.
    POINT pointer{};
    GetCursorPos(&pointer);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromPoint(pointer, MONITOR_DEFAULTTOPRIMARY), &monitor);
    const RECT& work = monitor.rcWork;
    n.window = CreateWindowExW(WS_EX_LAYERED | WS_EX_APPWINDOW, windowClass, title.c_str(), WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
                               (work.left + work.right) / 2, (work.top + work.bottom) / 2, 1, 1, nullptr, nullptr, module, &n);
    if (!n.window || !n.shadow) throw Failure(GetLastError());

    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &n.device, nullptr, &n.context));
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ui::smallest = {windowWidth, windowHeight};
    ui::setup();
    ImGui_ImplWin32_Init(n.window);
    ImGui_ImplDX11_Init(n.device.Get(), n.context.Get());
    n.readAnimations();
    n.fit(GetDpiForWindow(n.window));
#ifdef SETUP_TESTING
    SetWindowPos(n.window, nullptr, -8000, -8000, n.width(), n.height(), SWP_NOZORDER | SWP_NOACTIVATE);
    return;
#endif
    SetWindowPos(n.window, nullptr, (work.left + work.right - n.width()) / 2, (work.top + work.bottom - n.height()) / 2, n.width(), n.height(), SWP_NOZORDER | SWP_NOACTIVATE);
}

Window::~Window() {
    keepAwake(nullptr);
    if (ImGui::GetCurrentContext()) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
    if (native_->shadow) DestroyWindow(native_->shadow);
    if (native_->window) DestroyWindow(native_->window);
}

void Window::run() {
    Native& n = *native_;
    while (n.running) {
        for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);) {
            if (message.message == WM_QUIT) return;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (IsIconic(n.window)) {
            // Progress and results still have to be noticed.
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 200, QS_ALLINPUT);
            n.frame();
            continue;
        }
        const ULONGLONG before = GetTickCount64();
        n.frame();
        if (const auto dialog = std::exchange(n.dialog, nullptr)) {
            SetTimer(n.window, 1, 15, nullptr);
            dialog();
            KillTimer(n.window, 1);
        }
        DwmFlush();
        if (GetTickCount64() - before < 4) Sleep(8); // Without a desktop to wait for, such as over a remote connection.
    }
}

void Window::close() { if (native_->closingAt < 0) native_->closingAt = ui::now(); }
void Window::minimize() { ShowWindow(native_->window, SW_MINIMIZE); }
void Window::later(std::function<void()> dialog) { native_->dialog = std::move(dialog); }
void Window::progress(float part) {
    if (!native_->taskbar) return;
    native_->taskbar->SetProgressState(native_->window, part < 0 ? TBPF_NOPROGRESS : TBPF_NORMAL);
    if (part >= 0) native_->taskbar->SetProgressValue(native_->window, static_cast<ULONGLONG>(part * 1000), 1000);
}
void Window::keepAwake(const wchar_t* reason) {
    if (native_->awake == (reason != nullptr)) return;
    native_->awake = reason != nullptr;
    if (reason) ShutdownBlockReasonCreate(native_->window, reason);
    else ShutdownBlockReasonDestroy(native_->window);
}
void Window::attention() {
    if (GetForegroundWindow() == native_->window) return;
    FLASHWINFO flash{sizeof(flash), native_->window, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0};
    FlashWindowEx(&flash);
}
HWND Window::handle() const { return native_->window; }
bool Window::still() const { return !native_->animations; }

} // namespace setup
