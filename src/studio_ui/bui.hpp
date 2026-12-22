#pragma once

// Blender-style widgets for Dear ImGui. Colors come from Blender's default theme
// (release/datafiles/userdef/userdef_default_theme.c); only the values are reused, no code.

#include <imgui.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace bui {

enum class Icon {
    None, Scene, Collection, Object, Mesh, Armature, Material, Camera, Light, Sun, Eye, EyeOff, CameraRestrict,
    Render, Look, Animation, Action, Personality, Voice, Microphone, Desktop, Keyboard, Diagnostics,
    Select, Cursor, Move, Orbit, Pan, Zoom, Frame, LightTool, Search, Pin, ChevronDown, ChevronRight, Grip,
    Play, Pause, PlayReverse, JumpStart, JumpEnd, PrevKey, NextKey, Loop,
    ViewFinal, ViewAO, ViewNormals, ViewDepth, ViewShadow,
    Viewport3D, Outliner, Properties, Timeline, TextEditor, ClipLibrary,
    Filter, Check, Close, Plus, Character, Gear, Warning, Live, Ortho, Overlay, Logo, Chat,
    Key, Shield, Plug, Info,
};

// Theme colors as 0xRRGGBBAA. Mutable entries are updated live by applyTheme().
namespace theme {
inline std::uint32_t editorBorder = 0x0a0a0aff;
inline std::uint32_t topBar = 0x0e0e0eff;
inline std::uint32_t header = 0x121212ff;
inline std::uint32_t region = 0x0f0f0fff;
inline std::uint32_t viewport = 0x0f0f0fff;
inline std::uint32_t outliner = 0x0f0f0fff;
inline std::uint32_t panel = 0x151515ff;
inline std::uint32_t navBar = 0x0c0c0cff;
inline std::uint32_t field = 0x262626ff;
inline std::uint32_t fieldHover = 0x303030ff;
inline std::uint32_t fieldActive = 0x0b0b0bff;
inline std::uint32_t textField = 0x0b0b0bff;
inline std::uint32_t menuField = 0x121212ff;
inline std::uint32_t menuBack = 0x0f0f0fff;
inline std::uint32_t menuOutline = 0x1a1a1aff;
inline std::uint32_t outline = 0x1a1a1aff;
inline std::uint32_t emboss = 0x00000026;
inline std::uint32_t selection = 0x4772b3ff;
inline std::uint32_t text = 0xe6e6e6ff;
inline std::uint32_t textDim = 0xa6a6a6ff;
inline std::uint32_t textMuted = 0x7a7a7aff;
inline std::uint32_t tooltip = 0x0b0b0bff;
inline std::uint32_t scrubbing = 0x0b0b0bff;
inline std::uint32_t outlinerActive = 0x27406bff;
inline std::uint32_t outlinerSelected = 0x172338ff;
inline constexpr std::uint32_t activeObject = 0xffaf29ff;
inline constexpr std::uint32_t selectedObject = 0xed5700ff;
inline constexpr std::uint32_t axisX = 0xff3352ff;
inline constexpr std::uint32_t axisY = 0x8bdc00ff;
inline constexpr std::uint32_t axisZ = 0x2890ffff;
inline constexpr std::uint32_t keyframe = 0xbfbfbfff;
inline constexpr std::uint32_t keyframeSelected = 0xffbe33ff;
inline constexpr std::uint32_t iconScene = 0xccccccff;
inline constexpr std::uint32_t iconCollection = 0xffffffff;
inline constexpr std::uint32_t iconObject = 0xe19658ff;
inline constexpr std::uint32_t iconData = 0x00d4a3ff;
inline constexpr std::uint32_t iconModifier = 0x74a2ffff;
inline constexpr std::uint32_t iconShading = 0xcc6670ff;
inline constexpr std::uint32_t iconFolder = 0xccad63ff;
inline constexpr std::uint32_t warning = 0xe8a33dff;
inline constexpr std::uint32_t live = 0x53992eff;
inline constexpr std::uint32_t danger = 0xb8403fff;
} // namespace theme

struct ThemeSettings {
    int preset = 0; // 0 = Default, 1 = Obsidian, 2 = Custom
    std::array<float, 3> background{0x0a / 255.0f, 0x0a / 255.0f, 0x0a / 255.0f};
    std::array<float, 3> surface{0x0f / 255.0f, 0x0f / 255.0f, 0x0f / 255.0f};
    std::array<float, 3> panel{0x15 / 255.0f, 0x15 / 255.0f, 0x15 / 255.0f};
    std::array<float, 3> control{0x26 / 255.0f, 0x26 / 255.0f, 0x26 / 255.0f};
    std::array<float, 3> border{0x1a / 255.0f, 0x1a / 255.0f, 0x1a / 255.0f};
    std::array<float, 3> accent{0x47 / 255.0f, 0x72 / 255.0f, 0xb3 / 255.0f};
    std::array<float, 3> text{0xe6 / 255.0f, 0xe6 / 255.0f, 0xe6 / 255.0f};
    std::array<float, 3> textDim{0xa6 / 255.0f, 0xa6 / 255.0f, 0xa6 / 255.0f};
    bool operator==(const ThemeSettings&) const = default;
};

inline constexpr const char* themePresetNames[]{"Default", "Obsidian", "Custom"};
ThemeSettings themePreset(int index);
void applyTheme(const ThemeSettings& settings);

// Fonts, style and scale. Call setup once after ImGui::CreateContext.
void setup(float scale);
void setScale(float scale);
float px(float units);
ImFont* mono();

// A theme color, faded by the current style alpha so disabled widgets dim.
ImU32 color(std::uint32_t rgba, float alpha = 1.0f);
ImU32 lighten(std::uint32_t rgba, int amount);
void drawIcon(ImDrawList* list, Icon icon, ImVec2 center, float size, ImU32 tint);

// Property search shared by every property row. Matching labels are highlighted and
// panels with no match collapse and dim, as in Blender's properties editor.
void setSearch(const char* text);
bool searching();
// True while a collapsed panel's contents run only to look for search matches. Guard raw ImGui calls with it.
bool measuring();

// --- Areas -----------------------------------------------------------------------------------
// One editor area: a docked window with a rounded body and a header bar.
bool beginArea(const char* name);
void endArea();
// Header row at the top of the area. Widgets go on one line with SameLine between beginHeader and endHeader.
void beginHeader(bool translucent = false);
void endHeader();
// The rest of the area below the header. Always pair with endBody.
void beginBody(const char* id, std::uint32_t background, ImVec2 padding = {-1, -1}, bool scroll = true);
void endBody();

// --- Header widgets --------------------------------------------------------------------------
// Editor type dropdown at the left of every header. Returns the chosen index, or -1.
int editorTypeMenu(Icon current, const char* const* names, const Icon* icons, int count);
// A menu in a header (View, Select...). Returns true while open; call ImGui::EndPopup then.
bool pulldown(const char* label);
bool menuItem(const char* label, const char* shortcut = nullptr, bool checked = false, bool enabled = true,
              Icon icon = Icon::None);
bool toolButton(const char* id, Icon icon, bool active, const char* tip, float size = 0.0f);
// Joined icon buttons, like the viewport shading switch. Returns true when the choice changed.
bool iconSegments(const char* id, int* value, const Icon* icons, const char* const* tips, int count);
bool textSegments(const char* id, int* value, const char* const* labels, int count, float width = 0.0f,
                  float height = 0.0f);
bool button(const char* label, ImVec2 size = {}, bool primary = false, Icon icon = Icon::None);
bool searchField(const char* id, char* buffer, std::size_t capacity, const char* placeholder, float width);
// Number field without a label, for headers.
bool intField(const char* id, int* value, int min, int max, float width, const char* format = "%d");
bool dropdown(const char* id, const char* preview, float width, Icon icon = Icon::None, float height = 0.0f);
void endDropdown();
bool option(const char* label, bool selected, Icon icon = Icon::None);

// --- Panels ----------------------------------------------------------------------------------
// Collapsible panel. `enabled` adds a checkbox to the header and dims the contents when off.
// Always call endPanel, whatever beginPanel returns.
bool beginPanel(const char* title, bool defaultOpen, bool* enabled = nullptr, Icon icon = Icon::None);
void endPanel();

// --- Property rows (label on the left, control on the right) ----------------------------------
bool propFloat(const char* label, float* value, float min, float max, const char* format = "%.3f",
               bool slider = true);
bool propInt(const char* label, int* value, int min, int max, const char* format = "%d", bool slider = true);
bool propCheck(const char* label, bool* value);
bool propEnum(const char* label, int* value, const char* const* names, int count);
bool propExpand(const char* label, int* value, const char* const* names, int count);
bool propColor(const char* label, float* rgb);
bool propVector(const char* label, float* xyz, float speed, const char* format = "%.3f");
bool propText(const char* label, char* buffer, std::size_t capacity, const char* placeholder = "");
bool propShortcut(const char* label, const char* binding, bool recording);
void propInfo(const char* label, const char* value);
void propNote(const char* text, std::uint32_t tint = 0);
bool propButtons(const char* first, const char* second = nullptr, const char* third = nullptr,
                 int* pressed = nullptr);
void hint(const char* text);
// Sparkline used by diagnostics.
void propGraph(const char* label, const float* values, int count, float max, const char* overlay);

// --- Settings window -------------------------------------------------------------------------
// A centered window over the whole Studio, with a page list on the left and one setting per row on the right.
// Call openSettingsWindow once, then beginSettingsWindow every frame; endSettingsWindow only when it returned true.
void openSettingsWindow(const char* id);
bool beginSettingsWindow(const char* id, bool* close);
void endSettingsWindow();
// The list of pages. `compact` shows icons only, for narrow windows.
bool beginSettingsNav(bool* compact);
void endSettingsNav();
// Search field for the page list. `focus` puts the cursor in it. Returns whether it has the cursor.
bool navSearch(char* buffer, std::size_t capacity, bool focus);
bool navItem(const char* label, Icon icon, bool selected, bool compact);
void navGap();
bool beginSettingsBody(const char* id);
void endSettingsBody();

// Text the rows are filtered by, across every page. Empty shows everything.
void setSettingsFilter(const char* text);
// How many rows were drawn since the filter was set.
int settingsShown();
// Titles are held back until a row below them is drawn, so filtered-out pages and sections leave no heading.
void settingsPage(const char* title);
void settingsSection(const char* title, const char* description = nullptr);

struct SettingText {
    const char* title;
    const char* description = nullptr;
    const char* badge = nullptr;
    std::uint32_t dot = 0;       // Colored status dot before the description.
    const char* link = nullptr;  // Clickable text under the description.
};
// One row: text on the left, controls on the right. Returns false when filtered out. While true, draw controls on
// one line (SameLine between them) that add up to `controlWidth`, then call endSetting.
bool beginSetting(const SettingText& text, float controlWidth, bool* linkPressed = nullptr);
void endSetting();
bool settingToggle(const SettingText& text, bool* value);
bool settingEnum(const SettingText& text, int* value, const char* const* names, int count);
bool settingSegments(const SettingText& text, int* value, const char* const* names, int count);
bool settingInt(const SettingText& text, int* value, int min, int max, const char* format = "%d");
bool settingFloat(const SettingText& text, float* value, float min, float max, const char* format = "%.2f");
bool settingButton(const SettingText& text, const char* button, Icon icon = Icon::None);
// Click to record a new binding. `cleared` adds a clear button when there is a binding to clear.
bool settingShortcut(const SettingText& text, const char* binding, bool recording, bool* cleared = nullptr);
// A color shown as it is stored (sRGB), with its hex value.
bool settingColor(const SettingText& text, float* rgb);
void settingInfo(const char* title, const char* value);
void settingNote(const char* text, std::uint32_t tint = 0, Icon icon = Icon::None);

bool toggle(const char* id, bool* value);
// Text input the height of the other settings controls. `reveal` hides the text and adds an eye button.
bool settingsField(const char* id, char* buffer, std::size_t capacity, const char* placeholder, float width,
                   bool* reveal = nullptr);
bool settingsButton(const char* label, float width = 0.0f, bool primary = false, Icon icon = Icon::None);
// Confirms something that can't be undone.
bool dangerButton(const char* label, float width);
float settingsButtonWidth(const char* label, Icon icon = Icon::None);
// Level meter: `level` from 0 to 1. Dimmed when not `live`.
void levelMeter(float level, bool live, float width);
// Theme choices, each drawn as a small Studio in its own colors. Returns the clicked index, or -1.
int themeCards(const char* const* names, const ThemeSettings* themes, int count, int selected);
// A short message over the bottom of the window.
void settingsToast(const char* text, float alpha);

} // namespace bui
