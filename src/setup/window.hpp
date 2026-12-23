#pragma once

// The setup window: a rounded card with its own shadow, drawn by ImGui without a graphics driver.
//
// It is drawn with Windows' software Direct3D and handed to the desktop as a picture with soft edges. So it looks the
// same on every PC, also where a graphics driver is missing, which matters for an uninstaller.

#include <functional>
#include <memory>
#include <string>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace setup {

inline constexpr float windowWidth = 420, windowHeight = 496;

struct Picture { // Premultiplied BGRA.
    unsigned* pixels = nullptr;
    int width = 0, height = 0;
    float scale = 1;
};

class Window {
public:
    explicit Window(const std::wstring& title);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    std::function<void()> tick;                  // Before every frame, and also while minimized.
    std::function<void()> draw;                  // One ImGui frame.
    std::function<void(const Picture&)> finish;  // What is painted over it afterwards.
    std::function<void()> askClose;              // The close button, Alt+F4 or the taskbar.

    void run();   // Until close().
    void close(); // Fades out and ends run().
    void minimize();
    void later(std::function<void()> dialog); // For Windows' own dialogs: after this frame, and the window keeps moving behind it.
    void progress(float part); // On the taskbar button. Below zero hides it.
    void keepAwake(const wchar_t* reason); // Asks Windows not to shut down now. Null when it may again.
    void attention(); // Flashes the taskbar button when something else is in front.
    [[nodiscard]] HWND handle() const;
    [[nodiscard]] bool still() const; // Animations are switched off in Windows.

private:
    struct Native;
    std::unique_ptr<Native> native_;
};

} // namespace setup
