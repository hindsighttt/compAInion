#pragma once

// The design's controls. Each draws into the box it is given and returns true when it changed something.

#include "kit.hpp"

#include <array>
#include <optional>
#include <span>

namespace ui {

enum class Tone { Quiet, Light, Accent, Danger };
float buttonWidth(std::string_view label, bool icon = false, float padding = 16);
bool button(Id id, const Rect& r, std::string_view label, Tone tone = Tone::Quiet, Icon icon = Icon::None, bool enabled = true,
            const Type& type = medium13);
bool ghostButton(Id id, const Rect& r, std::string_view label); // No background until the pointer is on it.
float splitWidth(std::string_view label, const Type& type = medium13, float padding = 16);
bool splitButton(Id id, const Rect& r, std::string_view label, const Type& type = medium13, float padding = 16, bool enabled = true);

struct IconOptions {
    float size = 36, glyph = 16, radius = 12;
    bool active = false, enabled = true, mirrored = false;
    int tip = 0;            // 0 below, 1 above, 2 right, -1 none.
    bool closes = false;    // The window's close button turns red.
    bool accent = false;    // The glyph in the accent color.
    bool bright = false;    // Full text color instead of dimmed.
};
bool iconButton(Id id, float x, float y, Icon icon, std::string_view label, const IconOptions& options = {});

inline constexpr float switchWidth = 44, switchHeight = 24;
bool toggle(Id id, float x, float y, bool& on, std::string_view label);

float pressScale(Id id, bool held); // Pressing something makes it a little smaller.

using Names = std::span<const std::string>;
float segmentsWidth(Names options);
bool segments(Id id, const Rect& r, Names options, int& value, bool grow, std::string_view label = {});

struct SliderOptions {
    const char* format = "%.2f";
    std::optional<double> reset;
    double step = 0;         // 0 follows the format.
    bool integer = false;
    bool showLabel = true;
    bool enabled = true;
};
bool slider(Id id, const Rect& r, std::string_view label, float& value, float min, float max, const SliderOptions& options = {});
bool slider(Id id, const Rect& r, std::string_view label, int& value, int min, int max, SliderOptions options = {});
std::string number(const char* format, double value);

bool select(Id id, const Rect& r, Names options, int& value, std::string_view label);
// The value is gamma encoded, as shown on screen.
bool colorButton(Id id, float right, float y, Color& value, std::string_view label);

float keysWidth(std::string_view chord);
void keys(ImDrawList* list, float x, float cy, std::string_view chord, Color ink = {-1, 0, 0, 0});
float shortcutWidth(std::string_view chord, bool recording);
// Ends at right. Returns true when pressed.
bool shortcutButton(Id id, float right, float y, std::string_view chord, bool recording, bool clearable, bool* cleared, std::string_view label);

bool searchField(Id id, const Rect& r, char* buffer, std::size_t size, std::string_view placeholder, bool focus = false);
bool textField(Id id, const Rect& r, char* buffer, std::size_t size, std::string_view placeholder, ImGuiInputTextFlags flags = 0, bool focus = false);
void warning(ImDrawList* list, const Rect& r, std::string_view text);
void codeBoxes(ImDrawList* list, float x, float y, std::string_view code); // A box for every character, 56 high, with a gap in the middle.

// Rows that open and close. Between begin and end, lay content out from the returned y.
struct Fold { Id id = 0; float y = 0; bool visible = false; std::optional<Group> group; float amount = 0; };
Fold beginFold(Id id, float y, bool open, float width, float x);
float endFold(const Fold& fold, float contentEnd); // Returns where the next thing goes.

// ----- Popovers ------------------------------------------------------------------------------------
using PopoverBody = std::function<void(ImDrawList*, const Rect&)>;
void openPopover(Id owner, const Rect& anchor, bool alignEnd, ImVec2 size, PopoverBody body);
bool popoverOpen(Id owner);
bool typingNumber(); // A slider's value is being typed. Escape then only ends that.
bool anyPopover();
Id closePopover(); // Gives back whose it was.
void anchorPopover(Id owner, const Rect& anchor);
void drawPopovers();

struct MenuItem {
    std::string label;
    Icon icon = Icon::None;
    std::string hint;
    int checked = -1; // -1: not a choice.
    bool danger = false, disabled = false;
    int portrait = 0; // The character's number plus one, or 0 for none.
    std::function<void()> run;
    std::filesystem::path picture; // The character's headshot.
    static MenuItem line() { return {}; }
};
void openMenu(Id owner, const Rect& anchor, float width, std::vector<MenuItem> items, bool alignEnd = false);
// A character's own backdrop, by their place in the list, and their headshot on it, or else their initial.
void tintFill(ImDrawList* list, const Rect& r, int character, float radius);
void initial(ImDrawList* list, const Rect& r, std::string_view name);
void portrait(ImDrawList* list, float x, float y, float size, std::string_view name, int character, const std::filesystem::path& picture);

Color toColor(const std::array<float, 3>& c);
std::string hexOf(Color c);

} // namespace ui
