#pragma once

// What the first start and the Add character window share: choosing a model, and words to start a personality from.

#include "app.hpp"

#include <array>
#include <filesystem>
#include <optional>

namespace studio {

struct Personality { const char *name, *text; };
inline constexpr std::array<Personality, 3> personalities{{
    {"Warm", "You are kind and easy to talk to. You remember the small things, you're honest when something looks wrong, and you never lecture."},
    {"Dry", "You are quick, dry and a little sarcastic, but always on the user's side. You keep it short and get to the point."},
    {"Curious", "You find everything interesting and ask good questions. You get excited about odd details and share what you find."}}};

inline constexpr const char* wrongModel = " isn't a GLB, glTF or VRM model. Export it as one of those and try again."; // After its name.
std::optional<std::filesystem::path> chooseModel(); // With the system's dialog.
void fileIcon(ImDrawList* list, float cx, float cy, Color color);
void dashedEdge(ImDrawList* list, const Rect& box, Color color); // Around a place to drop a file, 22 round.

} // namespace studio
