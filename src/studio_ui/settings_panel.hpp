#pragma once

#include "tuning_panel.hpp"

namespace waifu {

// The Settings window: every app-wide setting in one place, one page per topic. It edits the same state as the
// Properties editor, and changes apply and save immediately.
struct SettingsUi {
    static constexpr const char* shortcut = "Ctrl+,";
    static constexpr int desktopTab = 7; // Properties > Desktop, checked against the tab list in studio.cpp.

    static void open(TuningPanel& t, std::optional<SettingsPageId> page = std::nullopt);
    static void draw(TuningPanel& t);
    static void loadKeys(TuningPanel& t);

private:
    static void close(TuningPanel& t);
    static void commit(TuningPanel& t);
    static void pages(TuningPanel& t, SettingsPageId page);
    static void general(TuningPanel& t);
    static void appearance(TuningPanel& t);
    static void shortcuts(TuningPanel& t);
    static void microphone(TuningPanel& t);
    static void voice(TuningPanel& t);
    static void apiKeys(TuningPanel& t);
    static void behavior(TuningPanel& t);
    static void permissions(TuningPanel& t);
    static void connections(TuningPanel& t);
    static void desktop(TuningPanel& t);
    static void about(TuningPanel& t);
    static void apiKey(TuningPanel& t, std::size_t index);
    static bool shortcutSetting(TuningPanel& t, int id, const char* label, const char* description, Shortcut& binding,
                                std::span<const Shortcut> conflicts, bool optional = false);
    static bool confirmButton(TuningPanel& t, const std::string& id, const char* label, float width);
    static std::string onlyForCharacter(const TuningPanel& t);
    static float sampleLevel(TuningPanel& t, bool& live);
};

} // namespace waifu
