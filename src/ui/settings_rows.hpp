#pragma once

// A list of settings that can be drawn as a page, as cards in a side panel, as search results, or only listed.

#include "app.hpp"

namespace studio {

class Settings {
public:
    enum class Mode { Page, Cards, Results, List };
    Settings(waifu::TuningPanel& panel, Mode kind, Column* target) : t(panel), mode(kind), column(target) {}
    ~Settings() { finish(); }
    Settings(const Settings&) = delete;
    Settings& operator=(const Settings&) = delete;

    waifu::TuningPanel& t;
    Mode mode;
    std::string query;                          // For results, in lower case.
    int found = 0;
    waifu::SettingsPageId page{};
    std::vector<waifu::SettingsUi::Entry>* list = nullptr;

    void section(std::string_view title, std::string_view help = {}, bool* toggle = nullptr, bool* toggled = nullptr, bool startsOpen = true);
    void finish();
    // Whether to draw this setting now. Opens its card when it is the first.
    bool row(std::string_view label, std::string_view help = {});
    Column& at() { return inner_; }
    [[nodiscard]] bool listing() const { return mode == Mode::List; }

    bool toggle(std::string_view label, std::string_view help, bool& value, std::string_view warning = {}, bool enabled = true);
    bool slider(std::string_view label, std::string_view help, int& value, int min, int max, const char* format, std::optional<double> reset = {});
    bool slider(std::string_view label, std::string_view help, float& value, float min, float max, const char* format, std::optional<double> reset = {});
    bool segments(std::string_view label, std::string_view help, ui::Names names, int& value);
    bool select(std::string_view label, std::string_view help, ui::Names names, int& value);
    bool color(std::string_view label, std::string_view help, std::array<float, 3>& gamma);
    bool linearColor(std::string_view label, std::string_view help, std::array<float, 3>& value);
    bool button(std::string_view label, std::string_view help, std::string_view text, bool enabled = true);
    void value(std::string_view label, std::string_view text);
    bool shortcut(int id, std::string_view label, std::string_view help, waifu::Shortcut& binding, std::span<const waifu::Shortcut> conflicts, bool optional = false);
    void note(std::string_view text);
    void warning(std::string_view text);
    // Rows that only show while something else is on.
    void when(bool open, std::string_view name, const std::function<void()>& rows);

private:
    void open();
    Column* column;
    Column inner_{};
    std::string title_, help_;
    bool pageNamed_ = false, open_ = false, hidden_ = false;
    waifu::SettingsPageId named_{};
    std::optional<Backing> back_;
    std::optional<Card> card_;
};

// Groups of settings that are both in the Settings window and in a workspace.
void voicePlayback(Settings& s);
void voiceModel(Settings& s);
// Runs the action. When it fails, says why in the status line and returns false.
template<class Action>
bool attempt(waifu::TuningPanel& t, Action&& action) {
    try {
        action();
        return true;
    } catch (const std::exception& error) {
        t.reportStatus(error.what());
        return false;
    }
}

void herVoice(Settings& s);
void voiceTiming(Settings& s);
void expression(Settings& s);
void sees(Settings& s, bool inPanel);
void does(Settings& s);
void servers(Settings& s);
void tasks(Settings& s);
// Calling her, while the portrait only shows on demand.
void calling(Settings& s, waifu::DesktopPresentation& d, bool& edited, int shortcutId);

} // namespace studio
