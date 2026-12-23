#pragma once

#include <array>
#include <vector>

struct GLFWwindow;

namespace waifu {

// Replaces the Windows title bar with one Studio draws itself. Windows still sees a normal window, so dragging,
// snapping, the system menu, edge resizing and the maximize button's snap layouts keep working.
// The app's own class, changed so the buttons and menus can sit anywhere on the bar.
class WindowFrame {
public:
    enum class Button { None, Minimize, Maximize, Close };
    struct Box { int left = 0, top = 0, right = 0, bottom = 0; };
    // In client pixels.
    struct Layout {
        int height = 0;
        std::array<Box, 3> buttons{}; // In the order of Button.
        std::vector<Box> controls;    // Parts of the bar that belong to Studio. The rest drags the window.
        bool covered = false;         // Clicks on the bar then go to Studio.
    };

    explicit WindowFrame(GLFWwindow* window);
    ~WindowFrame();
    WindowFrame(const WindowFrame&) = delete;
    WindowFrame& operator=(const WindowFrame&) = delete;

    void setLayout(Layout layout) { layout_ = std::move(layout); }
    [[nodiscard]] Button hovered() const;
    [[nodiscard]] Button pressed() const; // The button held down with the pointer still on it.
    [[nodiscard]] bool maximized() const;
    [[nodiscard]] bool focused() const;

private:
    struct Native;
    void* handle_;
    void* previousProc_ = nullptr;
    Layout layout_;
    Button pressed_ = Button::None;
};

} // namespace waifu
