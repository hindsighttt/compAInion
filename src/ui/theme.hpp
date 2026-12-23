#pragma once

#include <array>

namespace ui {

// The interface's colors, as Appearance saves them.
struct ThemeSettings {
    int preset = 0; // 0 = Default, 1 = Obsidian, 2 = Custom
    std::array<float, 3> background{}, surface{}, panel{}, control{}, border{}, accent{}, text{}, textDim{};
    bool operator==(const ThemeSettings&) const = default;
};

inline constexpr const char* themePresetNames[]{"Default", "Obsidian", "Custom"};
ThemeSettings themePreset(int index);
void applyTheme(const ThemeSettings& settings);

} // namespace ui
