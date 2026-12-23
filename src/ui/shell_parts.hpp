#pragma once

// Pieces of the window that Studio and the first start both draw: the black frame, its notches, the window's own
// buttons, the logo's filling and the bubble over her head.

#include "app.hpp"

#include "window_frame.hpp"

#include <functional>
#include <vector>

namespace studio {

void windowBorder(); // The black frame around everything.
void notch(ImDrawList* list, const ui::Rect& r, ImDrawFlags corners, bool left, bool right);
waifu::WindowFrame::Box pixelsOf(const ui::Rect& r);
// Minimize, maximize and close, from x. Closing asks first.
void windowButtons(GLFWwindow* window, waifu::WindowFrame* frame, ImDrawList* list, float x, waifu::WindowFrame::Layout& chrome);

// The logo's speech bubble, clockwise from the top.
std::vector<ImVec2> markOutline(ImVec2 at, float size);
// The part of a shape below a wavy surface, which gives the height for every x.
void fillBelow(ImDrawList* list, const std::vector<ImVec2>& outline, const std::function<float(float)>& surface, ui::Color color);

} // namespace studio
