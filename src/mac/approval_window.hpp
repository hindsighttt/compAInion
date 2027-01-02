#pragma once

// The approval prompt's window on macOS: a panel that never takes the keyboard by itself, and its shadow under it.
// The prompt's own thread draws and decides. AppKit keeps its windows and the mouse on the main thread, so that
// thread only passes on what happened. Screen pixels are those of screen.hpp.

#include "mac/approval_text.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>

namespace waifu::mac::approval {

struct PixelRect {
    long left = 0, top = 0, right = 0, bottom = 0;
};
struct PixelPoint {
    long x = 0, y = 0;
};

enum class Key { None, Escape, Tab, Enter, Space, Down, Up, PageDown, PageUp, Home, End, Copy };

struct Event {
    enum class Kind { Move, Leave, Down, Up, Wheel, Key, Close };
    Kind kind = Kind::Move;
    double time = 0;    // When it happened, in seconds since the Mac started. It may be handled later.
    float x = 0, y = 0; // Screen pixels from the top left of the prompt.
    float notches = 0;  // Wheel: steps of a wheel. Positive is towards the top.
    float pixels = 0;   // Wheel: a trackpad's own distance, in screen pixels.
    Key key = Key::None;
    bool shift = false;
};

// What the prompt is placed by.
struct Surroundings {
    PixelRect work;                 // Of the screen to use, without menu bar and Dock.
    std::optional<PixelRect> studio; // When Studio is the window in front.
    float scale = 1.0f;
    bool still = false;              // The user asked for less motion.
};

class Window {
public:
    explicit Window(std::function<void(const Event&)> happened); // Called on the main thread.
    ~Window(); // Nothing is called after this.
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // These two wait for the main thread. They give up, with nothing, once a stop is requested.
    [[nodiscard]] std::optional<Surroundings> look(std::stop_token stop, void* studio, std::optional<PixelRect> her);
    struct Frame {
        PixelRect prompt, shadow;
        float titleBottom = 0; // Screen pixels from the prompt's top. Above it, the prompt can be moved.
        std::string title;
        long asker = 0; // The process that wants the answer. Clicks and keys made by it don't count.
    };
    // Returns when it came on screen, on the clock of Event::time.
    std::optional<double> show(std::stop_token stop, const Frame& frame);

    // Any thread. The pictures are copied.
    void drawPrompt(const Bitmap& bitmap, float opacity);
    void drawShadow(const Bitmap& bitmap, float opacity);
    void hide();
    void pointer(bool hand);
    void copy(const std::string& text);

private:
    struct State;
    std::shared_ptr<State> state_;
};

[[nodiscard]] bool running(long process);

} // namespace waifu::mac::approval
