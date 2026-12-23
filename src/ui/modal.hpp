#pragma once

#include "app.hpp"

namespace studio {

// A dialog in the middle of the window. Everything behind it is darkened and blurred.
struct Modal {
    bool draw = false, dismissed = false; // dismissed: Escape, or a click beside it.
    ui::Shown shown{};
    Rect box;
    ImDrawList* list = nullptr;
    std::optional<ui::Group> motion;
    bool appeared = false;
    float alpha = 1;
};
Modal beginModal(const char* name, bool open, float width, float height);
void endModal(Modal& modal);
inline constexpr ui::Type title22{ui::Face::Medium, 22, 33, -0.025f};

} // namespace studio
