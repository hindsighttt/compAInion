#pragma once

// What the interface remembers besides the app's own settings, and the pieces its views share.

#include "default_character.hpp"
#include "stage.hpp"
#include "widgets.hpp"

#include "account.hpp"
#include "avatar.hpp"
#include "character_file.hpp"
#include "render_settings.hpp"
#include "tuning_panel.hpp"
#include "updates.hpp"

#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace studio {

using ui::Color;
using ui::Icon;
using ui::Id;
using ui::Rect;
using ui::theme;
using ui::Tone;

enum class Workspace { Talk, Look, Motion, Character, Desktop };
inline const std::array<std::string, 5> workspaceNames{"Talk", "Look", "Motion", "Character", "Desktop"};
enum class Dialog { None, Palette, SaveAs, Quit, Update, ExportUnsaved, ImportCharacter, Transfer, AddCharacter };
enum class Notice { Plain, Good, Warn };

struct Toast {
    int id = 0;
    std::string text;
    Notice notice = Notice::Plain;
    std::function<void()> undo;
    double until = 0;
};

// A character on her way into a file or out of one, on a thread of her own.
struct Transfer {
    std::string name;
    std::filesystem::path file; // Where an export goes. Empty for an import.
    std::atomic<float> progress = 0;
    std::atomic<bool> stop = false;
    std::future<std::string> work; // The new character's ID, for an import.
    ~Transfer() { stop = true; } // The future then waits for it.
};

struct App {
    Workspace workspace = Workspace::Talk;
    Dialog dialog = Dialog::None;
    Backdrop backdrop = Backdrop::Plain;
    bool reframe = true, reframeInstant = true; // Put the camera back where the workspace wants it.
    bool started = false;
    double startedAt = 0;
    bool uncovered = false, opened = false; // The opening animation: the cover started to open, and it's gone.
    float loading = -1; // A capture script can hold the loading picture here.
    bool quit = false;      // The person confirmed it.
    waifu::Updates updates;
    waifu::Account account;
    bool updating = false;  // It quits to install an update.
    bool website = false;   // The website's version: she talks through the account, and otherwise with the person's own keys.
    bool automaticUpdates = true;
    std::string spotlight;  // A setting to point out, by its key.
    std::string spotlightGroup; // The card it is on, which opens for it.
    double spotlightAt = -100;
    bool spotlightSeen = false;
    std::optional<float> scrollTo; // Where it is, for the column to bring into view.
    Toast toast;
    bool focusSearch = false;
    std::vector<float> savedLook; // What the look was when it was last saved or opened.
    waifu::RenderSettings savedSettings;
    // The clip being played, owned by main.cpp.
    std::size_t* clip = nullptr;
    float* time = nullptr;
    bool* paused = nullptr;
    bool* looping = nullptr;
    bool seeked = false;
    bool talking = false;      // The talk button is held.
    std::string thought; // In the bubble over her head.
    double bubbleAt = 0;
    bool bubbleShown = false;
    bool covered = false; // Something is open over the views, so their shortcuts wait.
    std::unique_ptr<Transfer> transfer;
    std::optional<waifu::CharacterFile> offered; // Dropped on the window, and shown before it is added.
    std::filesystem::path offeredPicture;
    std::filesystem::path scriptedFile; // Where a capture script saves, as it can't use Windows' dialog.
    std::filesystem::path scriptedDrop;
    bool characterChanged = false; // Her model or resting poses aren't as they were saved.
    bool exportNext = false; // Once the changes are saved.
    std::optional<waifu::RenderSettings> reloadedFrom; // What a reload replaced, to undo it.
};
extern App app;
extern float forcedScale; // For pictures: the window's scale, whatever the monitor's is.

void openWithWindows(const wchar_t* target); // Opens a file, folder or web page in its own app. Scripts open nothing.
#ifdef __APPLE__
void openWithWindows(const char* target);
#endif
// Text that names the system it runs on.
constexpr const char* forSystem([[maybe_unused]] const char* windows, [[maybe_unused]] const char* mac) {
#ifdef __APPLE__
    return mac;
#else
    return windows;
#endif
}
void toast(std::string text, Notice notice = Notice::Plain, std::function<void()> undo = {});
std::vector<float> fingerprint(const waifu::RenderSettings& settings);
bool lookChanged(const waifu::RenderSettings& settings);
void lookSaved(const waifu::RenderSettings& settings);
void loadOptions(const std::filesystem::path& file);
void saveOptions();

std::string settingsPageName(waifu::SettingsPageId page);
std::string clipLabel(std::string_view name); // The model's clip names, made readable.
inline const std::array<std::string, 3> lookPresetNames{"Custom", waifu::default_character::looks[0].name, waifu::default_character::looks[1].name};
struct LookEntry { int tab; std::string group, label, key; };
const std::vector<LookEntry>& lookEntries(); // Every rendering setting, for search.
void showLookSetting(const LookEntry& entry);

// ----- Rows --------------------------------------------------------------------------------------
// A column of controls laid out from the top. Panels are compact: sliders carry their own label.
struct Column {
    ImDrawList* list;
    float x, y, w;
    bool compact = true;
    Id id = 0;
    [[nodiscard]] Id key(std::string_view name) const { return ui::id(id, name); }
};

// A box drawn before what is in it, whose height is only known afterwards.
class Backing {
public:
    Backing(ImDrawList* list, float x, float y, float w, Color color, float radius);
    void finish(float bottom);
private:
    ImDrawList* list_;
    int first_, last_;
    float top_;
};

// A card with a title that opens and closes, and a switch when the whole group can be turned off.
struct Card {
    Column inner;
    bool visible = false;
    std::optional<Backing> back;
    ui::Fold fold{};
};
Card beginCard(Column& column, std::string_view name, bool startsOpen = true, bool* toggle = nullptr, bool* toggled = nullptr);
void endCard(Column& column, Card& card);

struct RowText {
    std::string_view label;
    std::string_view help = {};
    std::string_view key = {}; // For search. The label when empty.
};
// Each returns true when the value changed.
bool rowSlider(Column& c, const RowText& text, float& value, float min, float max, const ui::SliderOptions& options = {});
bool rowSlider(Column& c, const RowText& text, int& value, int min, int max, const ui::SliderOptions& options = {});
bool rowToggle(Column& c, const RowText& text, bool& value, std::string_view warning = {}, bool enabled = true);
bool rowSegments(Column& c, const RowText& text, ui::Names names, int& value);
bool rowSelect(Column& c, const RowText& text, ui::Names names, int& value, bool enabled = true);
bool rowColor(Column& c, const RowText& text, std::array<float, 3>& gamma);
ui::Color linearColor(const float* rgb); // As the renderer keeps it, for the screen.
bool rowLinearColor(Column& c, const RowText& text, float* rgb);
bool rowButton(Column& c, const RowText& text, std::string_view button, Tone tone = Tone::Quiet, bool enabled = true);
void rowValue(Column& c, const RowText& text, std::string_view value, Color color = {-1, 0, 0});
void rowNote(Column& c, std::string_view text, Color color = {-1, 0, 0});
void rowWarning(Column& c, std::string_view text);
bool rowField(Column& c, const RowText& text, char* buffer, std::size_t size, std::string_view placeholder, ImGuiInputTextFlags flags = 0);
bool rowBall(Column& c, std::string_view key, glm::vec3& direction, Color light, const glm::vec3& standard);
// The row's box with its label on the left. Put a control of this width at the right of it.
Rect rowBox(Column& c, const RowText& text, float control, float height = 0);

// ----- Panels ------------------------------------------------------------------------------------
struct Panel {
    bool draw = false;
    Rect box;
    ImDrawList* list = nullptr;
    std::optional<ui::Group> motion;
    ui::Shown shown{};
    bool right = true;
};
Panel beginPanel(const char* name, bool open, bool right, float width);
void endPanel(Panel& panel);
// The title row, 64 high. Returns the box its extras go in, right aligned.
Rect panelTitle(const Panel& panel, std::string_view title);

// Ends a panel's column, bringing a setting that search opened into view first.
void endColumn(const ui::Scroll& scroll, float contentEnd);

// What is drawn while it exists comes in anew whenever the value changes.
class Swap {
public:
    Swap(ImDrawList* list, Id id, int value);
    ~Swap();
    Swap(const Swap&) = delete;
    Swap& operator=(const Swap&) = delete;
private:
    ui::Group group_;
    float amount_;
};

// The cards of one tab of rendering settings: 0 light, 1 style, 2 render, 3 motion. Or only the named card.
void renderSettingCards(Column& column, waifu::RenderSettings& settings, int tab, std::string_view only = {});

} // namespace studio

namespace waifu {

struct StudioUi {
    static void frame(TuningPanel& t);
    static bool loader(TuningPanel& t, bool ready, float progress); // False once it's gone.
    static void performance(TuningPanel& t);
    static void aim(TuningPanel& t);
    static void keys(TuningPanel& t);

    static void topBar(TuningPanel& t);
    static void bubble(TuningPanel& t);
    static void talk(TuningPanel& t, bool open);
    static void composer(TuningPanel& t, bool open);
    static void look(TuningPanel& t, bool open);
    static void motion(TuningPanel& t, bool open);
    static void character(TuningPanel& t, bool open);
    static void desktop(TuningPanel& t, bool open);
    static void cornerPreview(TuningPanel& t);
    static void dialogs(TuningPanel& t);
    static void palette(TuningPanel& t);
    static void saveAs(TuningPanel& t);
    // The Add character window (new_character.cpp).
    static void openAdd(TuningPanel& t);
    static void addCharacter(TuningPanel& t);
    static bool takeModel(TuningPanel& t, const std::filesystem::path& file); // A dropped one, when the window is open for it.
    static void quit(TuningPanel& t);
    static void confirmUpdate(TuningPanel& t);
    // Characters as files (character_files.cpp). The main loop has the library, so it starts the work.
    static void askExport(TuningPanel& t);
    static void chooseExport(TuningPanel& t);
    static void offerCharacter(TuningPanel& t, const std::filesystem::path& file);
    static void startExport(const CharacterLibrary& library, const std::string& id, const std::string& name, const std::filesystem::path& file);
    static void startImport(const CharacterLibrary& library);
    static std::optional<std::string> takeImported(TuningPanel& t); // The ID of one that was just added.
    static void characterFiles(TuningPanel& t);
    static void restartToUpdate(TuningPanel& t);
    static void toasts();

    static void applyPreset(TuningPanel& t, int index); // One of lookPresetNames, from 1.
    static void play(TuningPanel& t, std::size_t clip);
    static void go(TuningPanel& t, studio::Workspace workspace);
    static void goLive(TuningPanel& t);
    static void saveLook(TuningPanel& t);
    static void reloadLook(TuningPanel& t);
    static void openCharacter(TuningPanel& t, const std::string& id);
    static void openSaveAs(TuningPanel& t);
    static void resetLayout(TuningPanel& t);
    static void openFolder(TuningPanel& t);
    static void saveVoice(TuningPanel& t);
    static std::string characterName(const TuningPanel& t);
    static int characterNumber(TuningPanel& t); // Their place in the list.
    static std::filesystem::path characterPicture(const TuningPanel& t);
    static std::string binding(const TuningPanel& t, StudioAction action);
    static bool shortcutRow(TuningPanel& t, studio::Column& c, int id, const studio::RowText& text, Shortcut& binding,
                            std::span<const Shortcut> conflicts, bool optional = false);
    // The microphone level voice chat publishes while it records, smoothed for the meter.
    static float microphoneLevel(TuningPanel& t, bool& live);
    static void ensurePersonality(TuningPanel& t);
    static void savePersonality(TuningPanel& t);
    static bool personalityEdited(const TuningPanel& t);
    static VoiceControls* voice(const TuningPanel& t) { return t.frame_.voice; }
    static SettingsWindow& edits(TuningPanel& t) { return t.settingsWindow_; }
    static const Avatar* avatar(const TuningPanel& t) { return t.frame_.avatar; }
    static bool settingsOpen(const TuningPanel& t) { return t.settingsWindow_.open; }
    // What the Desktop workspace shows: the changes being made, or the saved ones.
    static const DesktopPresentation& studioDesktop(const TuningPanel& t) {
        return t.desktopDraftActive_ ? t.desktopDraft_ : t.desktopPresentation_;
    }
    static bool panels(const TuningPanel& t) { return t.visible_; }
};

struct SettingsUi {
    struct Pages; // Every page's list, in settings.cpp.
    static void open(TuningPanel& t, std::optional<SettingsPageId> page = std::nullopt);
    static void close(TuningPanel& t);
    static void draw(TuningPanel& t);
    static void loadKeys(TuningPanel& t);
    static void commit(TuningPanel& t);
    struct Entry { SettingsPageId page; std::string section, label; };
    static const std::vector<Entry>& entries(TuningPanel& t); // Every setting, for search.
};

} // namespace waifu
