#pragma once

#include "window.hpp"

#include <array>

namespace setup {

enum class Mood { Open, Happy, Shut, Sad };

// The logo, alive: she watches the pointer, blinks, and fills up while files are copied.
// The same motion as on the web design, painted pixel by pixel so the edges stay smooth at any size.
class Mascot {
public:
    struct Pose {
        float size = 156, top = 76; // In the window, centered.
        Mood mood = Mood::Open;
        float fill = 1;             // From 0 to 1.
        bool away = false;          // Looks down instead of at the pointer.
    };
    void update(const Pose& pose, float pointerX, float pointerY, bool still); // The pointer in the window's own pixels.
    void paint(const Picture& picture) const;

private:
    using Eye = std::array<float, 7>;
    static Eye shape(Mood mood);
    Eye eye_ = shape(Mood::Open);
    Mood mood_ = Mood::Open;
    float size_ = 0, top_ = 0, x_ = 0, y_ = 0, fill_ = 1, squash_ = 0, speed_ = 0, lid_ = 1, time_ = 0;
    double blink_ = 1.8;
    bool still_ = false, started_ = false;
};

} // namespace setup
