#pragma once

struct GLFWwindow;

namespace waifu {

// Replaces the Windows title bar with one Studio draws itself. Windows still sees a normal window, so dragging,
// snapping, the system menu, edge resizing and the maximize button's snap layouts keep working.
class WindowFrame {
public:
    enum class Button { None, Minimize, Maximize, Close };
    // In client pixels. The window buttons sit at the right end, in the order of Button.
    struct Layout {
        int height = 0;
        int buttonWidth = 0;
        int menusEnd = 0;      // Everything left of this belongs to the menus.
        bool menuOpen = false; // Clicks on the bar then go to Studio, which closes the menu.
    };

    explicit WindowFrame(GLFWwindow* window);
    ~WindowFrame();
    WindowFrame(const WindowFrame&) = delete;
    WindowFrame& operator=(const WindowFrame&) = delete;

    void setLayout(const Layout& layout) { layout_ = layout; }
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
