// The Settings window. Pages are plain functions that list their rows, so searching runs all of them and the
// row widgets in bui skip what doesn't match.

#include "settings_panel.hpp"

#include "avatar.hpp"
#include "bui.hpp"
#include "render_settings.hpp"
#include "renderer.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace waifu {

namespace {

using bui::Icon;
using bui::px;
namespace theme = bui::theme;

constexpr const char* restartBadge = "Restart to apply";
constexpr const char* windowId = "Settings##window";

struct PageInfo {
    const char* name;
    Icon icon;
    bool groupEnd;
};
constexpr PageInfo pageInfo[]{
    {"General", Icon::Gear, false},
    {"Appearance", Icon::Look, false},
    {"Shortcuts", Icon::Keyboard, true},
    {"Microphone", Icon::Microphone, false},
    {"Voice", Icon::Voice, false},
    {"API Keys", Icon::Key, true},
    {"Behavior", Icon::Personality, false},
    {"Permissions", Icon::Shield, false},
    {"Connections", Icon::Plug, true},
    {"Desktop", Icon::Desktop, false},
    {"About", Icon::Info, false},
};
static_assert(std::size(pageInfo) == static_cast<std::size_t>(SettingsPageId::Count));

struct KeyInfo {
    const char* name;
    const char* file;
    const char* variable;
    const char* purpose;
    const wchar_t* url;
    bool required;
};
constexpr KeyInfo keyInfo[]{
    {"DeepSeek", "deepseek.key", "DEEPSEEK_API_KEY", "Writes her replies.", L"https://platform.deepseek.com/api_keys", true},
    {"Fish Audio", "fish.key", "FISH_API_KEY", "Gives her a voice.", L"https://fish.audio/app/api-keys/", true},
    {"Tavily", "tavily.key", "TAVILY_API_KEY", "Used for web search when set.", L"https://app.tavily.com/home", false},
    {"Brave Search", "brave.key", "BRAVE_SEARCH_API_KEY", "Used for web search when Tavily isn't set.",
     L"https://api-dashboard.search.brave.com/app/keys", false},
};

void openExternal(const wchar_t* target) {
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", target, nullptr, nullptr, SW_SHOWNORMAL);
#else
    (void)target;
#endif
}

void openFolder(const std::filesystem::path& path) {
#ifdef _WIN32
    openExternal(path.c_str());
#else
    (void)path;
#endif
}

std::string readKeyFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
    return trimmed(text);
}

// Keys are single tokens of visible ASCII. Anything else is a paste mistake, such as a whole sentence or two keys.
bool plausibleKey(std::string_view key) {
    return key.size() >= 8 && std::ranges::all_of(key, [](unsigned char ch) { return ch > ' ' && ch < 127; });
}

std::string maskedKey(const std::string& key) {
    // Short values would give most of themselves away, so only long keys show how they end.
    return std::string("\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2") +
           (key.size() >= 16 ? key.substr(key.size() - 4) : std::string{});
}

void writeSmallFile(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    auto staging = path;
    staging += ".tmp";
    try {
        std::ofstream out(staging, std::ios::binary);
        out << text << '\n';
        out.close();
        if (!out) throw std::runtime_error("Could not save " + path.filename().string());
        std::filesystem::rename(staging, path);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(staging, ignored);
        throw;
    }
}

template<class Action>
bool attempt(std::string& status, Action&& action) {
    try {
        action();
        return true;
    } catch (const std::exception& error) {
        status = error.what();
        return false;
    }
}

// The fields of the desktop settings that this window edits. The rest belong to Properties > Desktop.
void copyDesktopFields(const DesktopPresentation& from, DesktopPresentation& to) {
    copyDesktopLook(from, to);
    copyPeekControls(from, to);
    to.openStudio = from.openStudio;
    to.studio = from.studio;
}

} // namespace

void SettingsUi::open(TuningPanel& t, std::optional<SettingsPageId> page) {
    auto& w = t.settingsWindow_;
    w.open = true;
    w.search.fill('\0');
    w.confirm.clear();
    w.toast.clear();
    w.toastTime = -100.0;
    if (page) w.page = *page;
    w.scrollToTop = true;
#ifdef _WIN32
    t.startWithWindows_ = startupRegistered(true);
#endif
    w.phoneAccess = readKeyFile(t.voiceDirectory_ / "remote-access.txt") == "on";
    w.phonePaired = readKeyFile(t.voiceDirectory_ / "remote.key").size() >= 16;
}

void SettingsUi::close(TuningPanel& t) {
    auto& w = t.settingsWindow_;
    commit(t);
    w.open = false;
    for (auto& key : w.keys) {
        key.draft.fill('\0');
        key.editing = key.reveal = false;
    }
    if (auto* voice = t.frame_.voice; voice && std::exchange(w.voiceIdTyped, false)) { // Drop a voice ID that was typed but not applied.
        voice->fishVoiceDraft.fill('\0');
        std::ranges::copy(voice->fishVoiceReference, voice->fishVoiceDraft.begin());
    }
}

void SettingsUi::loadKeys(TuningPanel& t) {
    t.settingsWindow_.phoneAccessAtStart = readKeyFile(t.voiceDirectory_ / "remote-access.txt") == "on";
    for (std::size_t i = 0; i < std::size(keyInfo); ++i) {
        auto& key = t.settingsWindow_.keys[i];
        key = {};
        key.saved = readKeyFile(t.voiceDirectory_ / keyInfo[i].file);
        // Environment variables win over the files. Voice chat removes its own two from Studio's environment and
        // lists the ones that were set in WAIFU_ENVIRONMENT_KEYS instead.
        const char* value = std::getenv(keyInfo[i].variable);
        const char* listed = std::getenv("WAIFU_ENVIRONMENT_KEYS");
        key.fromEnvironment = (value && !trimmed(value).empty()) ||
                              (listed && std::string_view(listed).find(keyInfo[i].variable) != std::string_view::npos);
    }
}

// Applies and saves what the page changed. Called when no control is held, and when the window closes.
void SettingsUi::commit(TuningPanel& t) {
    auto& w = t.settingsWindow_;
    if (std::exchange(w.voiceEdited, false) && t.frame_.voice) attempt(t.status_, [&] { t.frame_.voice->save(); });
    if (std::exchange(w.duckEdited, false) && t.frame_.voice)
        attempt(t.status_, [&] { t.frame_.voice->setDuckAmount(t.frame_.voice->duckAmount); });
    if (std::exchange(w.themeEdited, false)) t.saveTheme();
#ifdef _WIN32
    if (std::exchange(w.desktopEdited, false)) {
        // Properties > Desktop may hold unsaved edits. Save only this window's changes and keep those pending.
        auto pending = t.desktopDraft_;
        t.desktopDraft_ = t.desktopPresentation_;
        copyDesktopFields(w.desktop, t.desktopDraft_);
        t.desktopSettingsError_.clear();
        t.saveDesktopDraft(false, true);
        if (t.desktopDraftActive_) {
            if (t.desktopSettingsError_.empty()) copyDesktopFields(w.desktop, pending);
            t.desktopDraft_ = std::move(pending);
        }
        if (!t.desktopSettingsError_.empty()) t.status_ = std::exchange(t.desktopSettingsError_, {});
    }
#endif
}

bool SettingsUi::shortcutSetting(TuningPanel& t, int id, const char* label, const char* description, Shortcut& binding,
                                 std::span<const Shortcut> conflicts, bool optional) {
    id += 100; // Properties can show the same shortcut at the same time.
    bool cleared = false;
    const bool clearable = optional && binding.key != GLFW_KEY_UNKNOWN;
    const bool clicked = bui::settingShortcut({label, description}, TuningPanel::bindingText(binding).c_str(),
                                              t.recordingId_ == id, clearable ? &cleared : nullptr);
    bool changed = t.recordShortcut(id, label, binding, conflicts, optional, clicked);
    if (cleared) {
        binding = {};
        changed = true;
    }
    return changed;
}

// A button that needs a second click, for things that can't be undone.
bool SettingsUi::confirmButton(TuningPanel& t, const std::string& id, const char* label, float width) {
    auto& waiting = t.settingsWindow_.confirm;
    const bool armed = waiting == id;
    ImGui::PushID("confirm");
    const bool pressed = armed ? bui::dangerButton("Confirm###button", width)
                               : bui::settingsButton((std::string(label) + "###button").c_str(), width);
    ImGui::PopID();
    if (pressed) {
        if (armed) {
            // The second half of a double-click isn't a confirmation.
            if (ImGui::GetTime() - t.settingsWindow_.confirmTime < 0.4) return false;
            waiting.clear();
            return true;
        }
        waiting = id;
        t.settingsWindow_.confirmTime = ImGui::GetTime();
    } else if (armed && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsItemHovered()) {
        waiting.clear();
    }
    return false;
}

// Heading text for settings that are saved with the open character. Empty without one.
std::string SettingsUi::onlyForCharacter(const TuningPanel& t) {
    const auto character = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
    return character != t.characters_.end() ? "Only for " + character->name + "." : std::string();
}

// ----- Pages -------------------------------------------------------------------------------------------

void SettingsUi::general(TuningPanel& t) {
#ifdef _WIN32
    bui::settingsSection("Startup");
    if (bool startup = t.startWithWindows_;
        bui::settingToggle({"Start with Windows", "Opens her on your desktop when you sign in."}, &startup)) {
        if (attempt(t.status_, [&] { setStartupRegistered(startup); })) t.startWithWindows_ = startup;
    }
#endif
    bui::settingsSection("Studio");
    if (t.frame_.voice)
        bui::settingToggle({"Message box", "Type to her from the bottom of the viewport."}, &t.promptBoxVisible_);
    bui::settingToggle({"Timeline", "The animation picker and playback bar."}, &t.playbackVisible_);
    bui::settingToggle({"Performance overlay", "Frame rate and GPU memory over the viewport."}, &t.performanceOverlayVisible_);
    bui::settingToggle({"VSync", "Matches Studio's frame rate to your monitor."},
                       &t.frame_.settings->vsync);
    if (bui::settingButton({"Layout", "Puts the panels of this workspace back where they started."}, "Reset Layout")) {
        t.resetLayout_ = true;
        t.status_ = "Layout reset";
    }
    if (!t.voiceDirectory_.empty()) {
        bui::settingsSection("Files");
        if (bui::settingButton({"Voice chat folder", "Settings, session log and API keys."}, "Open Folder"))
            openFolder(t.voiceDirectory_);
    }
}

void SettingsUi::appearance(TuningPanel& t) {
    auto& w = t.settingsWindow_;
    bool changed = false;
    bui::settingsSection("Theme", "Studio, its menus and this window all use it.");
    const std::array themes{bui::themePreset(0), bui::themePreset(1), t.theme_.preset == 2 ? t.theme_ : t.customTheme_};
    const int chosen = bui::themeCards(bui::themePresetNames, themes.data(), 3, t.theme_.preset);
    if (chosen >= 0 && chosen != t.theme_.preset) {
        t.theme_ = themes[static_cast<std::size_t>(chosen)];
        t.theme_.preset = chosen;
        changed = true;
    }
    bui::settingsSection("Colors", "Changing a color saves these colors as your Custom theme.");
    bool recolored = false;
    recolored |= bui::settingColor({"Accent", "Switches, sliders and selected items."}, t.theme_.accent.data());
    recolored |= bui::settingColor({"Background", "Behind and between the panels."}, t.theme_.background.data());
    recolored |= bui::settingColor({"Surface", "Menus and this window."}, t.theme_.surface.data());
    recolored |= bui::settingColor({"Panels", "Groups in the Properties editor."}, t.theme_.panel.data());
    recolored |= bui::settingColor({"Controls", "Buttons and fields."}, t.theme_.control.data());
    recolored |= bui::settingColor({"Borders"}, t.theme_.border.data());
    recolored |= bui::settingColor({"Text"}, t.theme_.text.data());
    recolored |= bui::settingColor({"Secondary text"}, t.theme_.textDim.data());
    if (recolored) t.theme_.preset = 2;
    if (changed || recolored) {
        bui::applyTheme(t.theme_);
        w.themeEdited = true;
    }
}

void SettingsUi::shortcuts(TuningPanel& t) {
    auto& w = t.settingsWindow_;
    auto* voice = t.frame_.voice;
    auto& d = w.desktop;
    bui::settingsSection("Studio", "Click a shortcut, then press the new keys. Tap and release a modifier to use it by itself.");
    for (std::size_t i = 0; i < studioActions.size(); ++i) {
        auto others = d.studio;
        others[i] = {};
        std::vector<Shortcut> conflicts(others.begin(), others.end());
        if (voice) {
            conflicts.push_back(effectiveVoiceShortcut(voice->talkShortcut, false));
            conflicts.push_back(effectiveVoiceShortcut(voice->muteShortcut, false));
            conflicts.push_back(voice->systemAudioShortcut);
            conflicts.push_back(voice->dictationShortcut);
        }
        w.desktopEdited |= shortcutSetting(t, static_cast<int>(i), studioActions[i], nullptr, d.studio[i], conflicts);
    }
    if (d.studio != defaultStudioShortcuts &&
        bui::settingButton({"Studio defaults", "Puts every Studio shortcut above back to its default."}, "Restore")) {
        d.studio = defaultStudioShortcuts;
        w.desktopEdited = true;
        t.status_ = "Studio shortcuts restored";
    }
#ifdef _WIN32
    const auto talkLive = voice ? effectiveVoiceShortcut(voice->talkShortcut, true) : Shortcut{};
    const auto muteLive = voice ? effectiveVoiceShortcut(voice->muteShortcut, true) : Shortcut{};
    const auto computer = voice ? voice->systemAudioShortcut : Shortcut{};
    const auto dictation = voice ? voice->dictationShortcut : Shortcut{};
    bui::settingsSection("On your desktop", "These work in every app. Peek and Return to Studio only while she is live.");
    const std::array peekConflicts{d.openStudio, talkLive, muteLive, computer, dictation};
    w.desktopEdited |= shortcutSetting(t, 30, "Peek", "Shows or hides the corner portrait or card.", d.peek, peekConflicts);
    const std::array openConflicts{d.peek, talkLive, muteLive, computer, dictation};
    w.desktopEdited |= shortcutSetting(t, 31, "Return to Studio", nullptr, d.openStudio, openConflicts);
    if (voice)
        w.voiceEdited |= shortcutSetting(t, 23, "Dictation shortcut", nullptr, voice->dictationShortcut,
                                         t.voiceConflicts(3), true);
#endif
    if (!voice) return;
    bui::settingsSection("Talking");
    w.voiceEdited |= shortcutSetting(t, 21, "Push to talk", voice->talkMode == 0 ? "Not used while the microphone is always on." : nullptr,
                                     voice->talkShortcut, t.voiceConflicts(1));
    w.voiceEdited |= shortcutSetting(t, 20, "Mute her voice", nullptr, voice->muteShortcut, t.voiceConflicts(0), true);
#ifdef _WIN32
    w.voiceEdited |= shortcutSetting(t, 22, "Listen to computer audio", nullptr, voice->systemAudioShortcut,
                                     t.voiceConflicts(2), true);
#endif
}

// The microphone level voice chat publishes while it records, smoothed for the meter.
float SettingsUi::sampleLevel(TuningPanel& t, bool& live) {
    auto& w = t.settingsWindow_;
    const double now = ImGui::GetTime();
    if (now >= w.nextLevelRead) {
        w.nextLevelRead = now + 1.0 / 30.0;
        std::ifstream in(t.voiceDirectory_ / "mic-level.txt");
        std::uint64_t sample{};
        float value{};
        if (in >> sample >> value && sample != w.levelSample && std::isfinite(value)) {
            // The first reading may be left over from an earlier recording.
            if (w.levelSample) w.levelAt = value >= 0.0f ? now : -100.0;
            w.levelSample = sample;
            w.level = std::max(w.level, std::sqrt(std::clamp(value / 0.13f, 0.0f, 1.0f)));
        }
    }
    live = now - w.levelAt < 0.4;
    w.level = std::max(0.0f, w.level - ImGui::GetIO().DeltaTime * (live ? 1.6f : 6.0f));
    return w.level;
}

void SettingsUi::microphone(TuningPanel& t) {
    auto* voice = t.frame_.voice;
    auto& w = t.settingsWindow_;
    bui::settingsSection("Input");
    std::vector<const char*> names;
    int index = 0;
    for (std::size_t i = 0; i < voice->microphones.size(); ++i) {
        names.push_back(voice->microphones[i].second.c_str());
        if (voice->microphones[i].first == voice->microphone) index = static_cast<int>(i);
    }
    if (bui::settingEnum({"Microphone", "New devices appear here after a restart."}, &index, names.data(),
                         static_cast<int>(names.size()))) {
        voice->microphone = voice->microphones[static_cast<std::size_t>(index)].first;
        w.voiceEdited = true;
    }
    bool live = false;
    const float level = sampleLevel(t, live);
    const std::string talk = shortcutName(effectiveVoiceShortcut(voice->talkShortcut, false));
    const std::string state = voice->muteMicrophone ? "Muted."
        : live ? "Listening."
        : voice->talkMode == 1 ? "Hold " + talk + " and speak to test it."
        : voice->talkMode == 2 ? "Press " + talk + " and speak to test it."
        : "Moves while she listens.";
    if (bui::beginSetting({"Level", state.c_str(), nullptr, live && !voice->muteMicrophone ? theme::live : 0u}, px(210))) {
        bui::levelMeter(level, live && !voice->muteMicrophone, px(210));
        bui::endSetting();
    }
    w.voiceEdited |= bui::settingToggle({"Mute microphone", "She stops hearing you until you turn this off."}, &voice->muteMicrophone);
#ifdef _WIN32
    w.voiceEdited |= bui::settingToggle({"Level meter on the desktop", "A small overlay while she listens."}, &voice->microphoneOverlay);
    if (bool on = voice->showTranscript;
        bui::settingToggle({"Show what I'm saying", voice->speechModel == 1 && !voice->speechOnGpu
                                ? "Your words appear on screen as you talk. Uses Parakeet for this (about 650 MB)."
                                : "Your words appear on screen as you talk."}, &on))
        attempt(t.status_, [&] { voice->setShowTranscript(on); });
#endif

    bui::settingsSection("Talking to her");
    static constexpr const char* talkModes[]{"Always", "Hold", "Toggle"};
    static constexpr const char* talkHelp[]{"She listens all the time and answers when you pause.",
                                            "She listens while you hold the shortcut. Holding it also interrupts her.",
                                            "Press once to start, again to send. Starting also interrupts her."};
    w.voiceEdited |= bui::settingSegments({"When to listen", talkHelp[std::clamp(voice->talkMode, 0, 2)]}, &voice->talkMode, talkModes, 3);
    if (voice->talkMode != 0)
        w.voiceEdited |= shortcutSetting(t, 41, "Push to talk", nullptr, voice->talkShortcut, t.voiceConflicts(1));

    bui::settingsSection("Understanding you");
    static constexpr const char* speechModels[]{"Parakeet v3", "Fluid Speech Pro"};
    w.voiceEdited |= bui::settingEnum({"Speech model", voice->speechModel == 1
                                           ? "Downloads about 800 MB the first time."
                                           : "Turns what you say into text, on this computer.",
                                       voice->speechModel != w.speechModelAtStart ? restartBadge : nullptr},
                                      &voice->speechModel, speechModels, 2);
#ifdef _WIN32
    if (bool on = voice->speechOnGpu; voice->speechModel == 1 &&
        bui::settingToggle({"Use graphics card", "Understands you faster. Uses about 1.3 GB of graphics memory while voice chat runs.",
                            on != w.speechOnGpuAtStart ? restartBadge : nullptr}, &on))
        attempt(t.status_, [&] { voice->setSpeechOnGpu(on); });
#endif
#ifdef _WIN32
    bui::settingsSection("Dictation", "Types what you say into the app you're using. She doesn't hear it.");
    w.voiceEdited |= shortcutSetting(t, 43, "Dictation shortcut", nullptr, voice->dictationShortcut, t.voiceConflicts(3), true);
    static constexpr const char* dictationModes[]{"Hold", "Toggle"};
    w.voiceEdited |= bui::settingSegments({"Shortcut mode", voice->dictationMode == 0
                                               ? "Hold to talk. Your words are pasted when you let go."
                                               : "Press once to start, again to paste."}, &voice->dictationMode, dictationModes, 2);
    bui::settingsSection("Dictation words", "Words dictation hears wrongly, and how you spell them.");
    if (bool on = voice->dictationLearning;
        bui::settingToggle({"Learn from my corrections",
                            "Watches the text box for up to 30 seconds after pasting. Fix a word twice and it asks whether to "
                            "always use your spelling. Never reads password boxes."}, &on))
        attempt(t.status_, [&] { voice->setDictationLearning(on); });
    const auto stopEditing = [&] {
        w.wordEdited.reset();
        w.wordHeard.fill('\0');
        w.wordCorrect.fill('\0');
    };
    const auto wordFields = [&](const char* title, const char* button) {
        const float width = bui::settingsButtonWidth("Save");
        if (!bui::beginSetting({title, "What it hears, then what to write."}, 2 * px(130) + 2 * px(6) + width)) return;
        bool enter = bui::settingsField("##word_heard", w.wordHeard.data(), w.wordHeard.size(), "Versal", px(130));
        ImGui::SameLine();
        enter |= bui::settingsField("##word_correct", w.wordCorrect.data(), w.wordCorrect.size(), "Vercel", px(130));
        ImGui::SameLine();
        const bool ready = !trimmed(w.wordHeard.data()).empty() && !trimmed(w.wordCorrect.data()).empty();
        ImGui::BeginDisabled(!ready);
        enter |= bui::settingsButton(button, width, ready);
        ImGui::EndDisabled();
        if (enter && ready &&
            attempt(t.status_, [&] { voice->saveDictationWord({w.wordHeard.data(), w.wordCorrect.data()}, w.wordEdited); }))
            stopEditing();
        bui::endSetting();
    };
    const auto words = voice->dictationWords;
    for (std::size_t i = 0; i < words.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const std::string heard = "Instead of \"" + words[i].heard + "\"";
        const float change = bui::settingsButtonWidth("Edit"), remove = bui::settingsButtonWidth("Confirm");
        if (w.wordEdited == i) {
            wordFields("Change the word", "Save");
        } else if (bui::beginSetting({words[i].correct.c_str(), heard.c_str()}, change + px(6) + remove)) {
            if (bui::settingsButton("Edit", change)) {
                w.wordEdited = i;
                std::snprintf(w.wordHeard.data(), w.wordHeard.size(), "%s", words[i].heard.c_str());
                std::snprintf(w.wordCorrect.data(), w.wordCorrect.size(), "%s", words[i].correct.c_str());
            }
            ImGui::SameLine();
            if (confirmButton(t, "word" + words[i].heard, "Delete", remove) &&
                attempt(t.status_, [&] { voice->removeDictationWord(i); }) && w.wordEdited)
                stopEditing();
            bui::endSetting();
        }
        ImGui::PopID();
    }
    if (!w.wordEdited) wordFields("Add a word", "Add");
    bui::settingsSection("Computer audio", "Lets her hear what your computer is playing, such as a call, instead of your microphone.");
    static constexpr const char* systemAudioModes[]{"Hold", "Toggle"};
    w.voiceEdited |= shortcutSetting(t, 42, "Listen to computer audio", nullptr, voice->systemAudioShortcut, t.voiceConflicts(2), true);
    w.voiceEdited |= bui::settingSegments({"Shortcut mode", voice->systemAudioMode == 0 ? "She listens while you hold the shortcut."
                                                                    : "Press once to start, again to send."}, &voice->systemAudioMode, systemAudioModes, 2);
#endif
}

void SettingsUi::voice(TuningPanel& t) {
    auto* voice = t.frame_.voice;
    auto& w = t.settingsWindow_;
    bui::settingsSection("Playback");
    w.voiceEdited |= bui::settingInt({"Volume"}, &voice->volume, 0, 100, "%d%%");
    w.voiceEdited |= bui::settingToggle({"Mute her voice", "Replies still play her animations and lip sync."}, &voice->muteVoice);
#ifdef _WIN32
    if (bool on = voice->duckApps; bui::settingToggle({"Lower other apps while she speaks", "They return to their own volume afterwards."}, &on))
        attempt(t.status_, [&] { voice->setDuckApps(on); });
    if (voice->duckApps) {
        w.duckEdited |= bui::settingInt({"Lower by"}, &voice->duckAmount, 0, 100, "%d%%");
    }
#endif

    bui::settingsSection("Fish Audio");
    w.voiceEdited |= bui::settingEnum({"Voice model", "S2.1 Pro (Free) costs nothing. The others use Fish Audio credits."},
                                      &voice->fishModel, fishModels, static_cast<int>(std::size(fishModels)));
    static constexpr const char* qualityHelp[]{"Best sound, slowest to start.", "A mix of sound and speed.", "Quickest to start speaking."};
    w.voiceEdited |= bui::settingSegments({"Quality", qualityHelp[std::clamp(voice->fishQuality, 0, 2)]}, &voice->fishQuality,
                                          fishQualities, static_cast<int>(std::size(fishQualities)));
    const std::string owner = onlyForCharacter(t);
    bui::settingsSection("Her voice", owner.empty() ? nullptr : owner.c_str());
    float speed = static_cast<float>(voice->fishSpeed);
    if (bui::settingFloat({"Speaking speed", "1.0 is normal."}, &speed, 0.5f, 2.0f, "%.2fx")) {
        voice->fishSpeed = std::round(static_cast<double>(speed) * 100.0) / 100.0;
        w.voiceEdited = true;
    }
    const std::string draft = trimmed(voice->fishVoiceDraft.data());
    const bool edited = draft != voice->fishVoiceReference;
    const bool usesCissia = voice->fishVoiceReference == cissiaFishVoice;
    const float apply = bui::settingsButtonWidth("Apply");
    bool reset = false;
    const auto text = bui::SettingText{"Voice ID", usesCissia ? "Using Cissia's voice." : "The 32-character ID from a Fish Audio voice page.",
                                       nullptr, 0, usesCissia ? nullptr : "Use Cissia's voice"};
    if (bui::beginSetting(text, px(280) + px(6) + apply, &reset)) {
        const auto before = voice->fishVoiceDraft;
        bool enter = bui::settingsField("##voice_id", voice->fishVoiceDraft.data(), voice->fishVoiceDraft.size(),
                                        "32-character ID", px(280));
        w.voiceIdTyped |= voice->fishVoiceDraft != before;
        ImGui::SameLine();
        ImGui::BeginDisabled(!edited);
        enter |= bui::settingsButton("Apply", apply, edited);
        ImGui::EndDisabled();
        if (enter && edited) {
            if (!validFishVoice(draft)) {
                t.status_ = "A voice ID is 32 characters, using 0-9 and a-f.";
            } else {
                voice->fishVoiceReference = draft;
                w.voiceEdited = true;
                t.status_ = "Voice changed";
            }
        }
        bui::endSetting();
    }
    if (reset) {
        voice->fishVoiceReference = cissiaFishVoice;
        voice->fishVoiceDraft.fill('\0');
        std::ranges::copy(std::string_view(cissiaFishVoice), voice->fishVoiceDraft.begin());
        w.voiceEdited = true;
        t.status_ = "Using Cissia's voice";
    }

    bui::settingsSection("Timing");
    w.voiceEdited |= bui::settingToggle({"Prepare the whole reply first", "Avoids gaps mid-sentence. Off: she starts sooner."}, &voice->bufferReply);
    w.voiceEdited |= bui::settingInt({"Reply delay", voice->bufferReply ? "Pause between the audio being ready and her speaking."
                                                                        : "How much audio to collect before she starts."},
                                     &voice->replyDelayMs, 0, 3000, "%d ms");
}

void SettingsUi::apiKey(TuningPanel& t, std::size_t index) {
    const auto& info = keyInfo[index];
    auto& key = t.settingsWindow_.keys[index];
    std::string description = info.purpose;
    std::uint32_t dot = 0;
    if (key.fromEnvironment) {
        description += std::string(" Set by the ") + info.variable + " environment variable, which is used instead of a saved key.";
        dot = theme::live;
    } else if (!key.saved.empty()) {
        description += " Key saved.";
        dot = key.changed ? theme::warning : theme::live;
    } else if (info.required) {
        description += " Voice chat needs this key.";
        dot = theme::warning;
    }
    bool link = false;
    const bool entering = !key.fromEnvironment && (key.saved.empty() || key.editing);
    const float save = bui::settingsButtonWidth("Save"), cancel = bui::settingsButtonWidth("Cancel");
    const float replace = bui::settingsButtonWidth("Replace"), remove = bui::settingsButtonWidth("Confirm");
    const float field = px(key.editing ? 176.0f : 220.0f), shown = px(112);
    const float gap = px(6);
    const float width = key.fromEnvironment ? 0.0f
        : entering ? field + gap + save + (key.editing ? gap + cancel : 0.0f)
                   : shown + gap + replace + (info.required ? 0.0f : gap + remove);
    if (!bui::beginSetting({info.name, description.c_str(), key.changed ? restartBadge : nullptr, dot, entering ? "Get a key" : nullptr}, width, &link)) return;
    if (entering) {
        if (std::exchange(key.focus, false)) ImGui::SetKeyboardFocusHere();
        bool submit = bui::settingsField("##key", key.draft.data(), key.draft.size(), "Paste your key", field, &key.reveal);
        const std::string draft = trimmed(key.draft.data());
        ImGui::SameLine(0, gap);
        ImGui::BeginDisabled(draft.empty());
        submit |= bui::settingsButton("Save", save, !draft.empty());
        ImGui::EndDisabled();
        if (submit && !draft.empty()) {
            if (!plausibleKey(draft)) {
                t.status_ = "That doesn't look like an API key. Copy just the key, without spaces.";
                key.focus = true;
            } else if (attempt(t.status_, [&] { writeSmallFile(t.voiceDirectory_ / info.file, draft); })) {
                // Voice chat reads its two keys when it starts, and the web search keys for every search.
                key.changed = key.changed || (info.required && key.saved != draft);
                key.saved = draft;
                key.draft.fill('\0');
                key.editing = key.reveal = false;
                t.status_ = std::string(info.name) + (key.changed ? " key saved. Restart compAInion to use it." : " key saved");
            }
        }
        if (key.editing) {
            ImGui::SameLine(0, gap);
            if (bui::settingsButton("Cancel", cancel)) {
                key.draft.fill('\0');
                key.editing = key.reveal = false;
            }
        }
    } else if (!key.fromEnvironment) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const std::string masked = maskedKey(key.saved);
        ImGui::PushFont(bui::mono(), 0.0f);
        const ImVec2 size = ImGui::CalcTextSize(masked.c_str());
        ImGui::GetWindowDrawList()->AddText({at.x + shown - size.x - px(6), std::floor(at.y + (px(26) - size.y) * 0.5f)},
                                            bui::color(theme::textDim), masked.c_str());
        ImGui::PopFont();
        ImGui::Dummy({shown, px(26)});
        ImGui::SameLine(0, gap);
        if (bui::settingsButton("Replace", replace)) key.editing = key.focus = true;
        // compAInion doesn't start without the two voice chat keys, so those can only be replaced.
        if (!info.required) ImGui::SameLine(0, gap);
        if (!info.required && confirmButton(t, info.file, "Remove", remove)) {
            if (attempt(t.status_, [&] { std::filesystem::remove(t.voiceDirectory_ / info.file); })) {
                key.saved.clear();
                t.status_ = std::string(info.name) + " key removed";
            }
        }
    }
    bui::endSetting();
    if (link) openExternal(info.url);
}

void SettingsUi::apiKeys(TuningPanel& t) {
    bui::settingsSection("Voice chat", "Both are needed for her to answer out loud.");
    apiKey(t, 0);
    apiKey(t, 1);
    bui::settingsSection("Web search", "Optional. Without a key she searches with Exa, which is free.");
    apiKey(t, 2);
    apiKey(t, 3);
    bui::settingNote("Keys are saved on this computer, as plain text files in the voice chat folder.", 0, Icon::Shield);
}

void SettingsUi::behavior(TuningPanel& t) {
    auto* voice = t.frame_.voice;
    auto& w = t.settingsWindow_;
    bui::settingsSection("Expression");
    w.voiceEdited |= bui::settingToggle({"Emotions", "Her voice carries emotion and her face shows it."}, &voice->emotions);
    w.voiceEdited |= bui::settingToggle({"Choose her own animations", "She can sit, sleep or react when it fits."}, &voice->animationControl);
    const bool gestures = voice->emotions && voice->animationControl;
    ImGui::BeginDisabled(!gestures);
    if (bool on = voice->speechGestures;
        bui::settingToggle({"Gestures while speaking", gestures ? "Plays a matching gesture when she sounds surprised or shy."
                                                                : "Needs the two settings above."}, &on))
        attempt(t.status_, [&] { voice->setSpeechGestures(on); });
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!voice->animationControl);
    if (bool on = voice->holdGestures;
        bui::settingToggle({"Hold gestures until she finishes", "Off: each gesture plays once, then she returns to idle."}, &on))
        attempt(t.status_, [&] { voice->setHoldGestures(on); });
    ImGui::EndDisabled();

    const std::string owner = onlyForCharacter(t);
    bui::settingsSection("Between animations", owner.empty() ? nullptr : owner.c_str());
    w.voiceEdited |= bui::settingToggle({"Thinking pose", "Used while she prepares an answer."}, &voice->animateReplies);
    w.voiceEdited |= bui::settingToggle({"Finish the current loop first", "Smoother, but she reacts a moment later."}, &voice->waitForLoopEnd);
    static constexpr const char* transitions[]{"Smooth", "Softer"};
    w.voiceEdited |= bui::settingSegments({"Transition"}, &voice->replyTransitionPreset, transitions, 2);
    w.voiceEdited |= bui::settingInt({"Transition motion", "Small head and upper-body movement during the change."},
                                     &voice->transitionMotion, 0, 100, "%d%%");
}

void SettingsUi::permissions(TuningPanel& t) {
    auto* voice = t.frame_.voice;
    auto& w = t.settingsWindow_;
    bui::settingsSection("What she can see", "Only when you ask. Images are sent to DeepSeek to be described, and are not kept.");
    w.voiceEdited |= bui::settingToggle({"Screen", "Your screen, one window, or where the pointer is."}, &voice->screenAccess);
    w.voiceEdited |= bui::settingToggle({"Clipboard", "Text, images and files you copied."}, &voice->clipboardAccess);
    if (voice->desktopPermissionFile.empty()) return;

    bui::settingsSection("What she can do");
    static constexpr const char* modes[]{"Ask First", "Automatic"};
    int mode = voice->desktopPermissions;
    if (bui::settingSegments({"Approvals", mode == 0 ? "She asks before editing files, running commands or starting coding agents."
                                                     : "She edits files, runs commands and starts coding agents without asking."},
                             &mode, modes, 2))
        attempt(t.status_, [&] { voice->setDesktopPermissions(mode); });
    if (bool on = voice->fullDiskAccess;
        bui::settingToggle({"Files on the whole computer", "Off: only the workspace folder. Coding agents always stay there."}, &on))
        attempt(t.status_, [&] { voice->setFullDiskAccess(on); });
    if (bool on = voice->backgroundControl;
        bui::settingToggle({"Use apps in the background", "She can read, click and type in permitted app windows while you work."}, &on))
        attempt(t.status_, [&] { voice->setBackgroundControl(on); });
    if (voice->desktopPermissions == 1 && (voice->fullDiskAccess || voice->backgroundControl))
        bui::settingNote("Approvals are automatic, so she uses these without asking. Pages and documents can contain text meant "
                         "to steer her.", theme::warning, Icon::Warning);
    if (!voice->backgroundControl) return;

    if (bool on = voice->backgroundAnyApp;
        bui::settingToggle({"Allow every app", "She can use any supported app you open. Turn this off to use your saved app list."}, &on))
        attempt(t.status_, [&] { voice->setBackgroundAnyApp(on); });
    if (voice->backgroundAnyApp) return;

    bui::settingsSection("Allowed apps");
    voice->refreshRunningApps(ImGui::GetTime());
    std::vector<const char*> choices{"Choose an open app"};
    for (const auto& app : voice->runningApps) choices.push_back(app.c_str());
    int choice = 0;
    if (bui::settingEnum({"Add an app", "Open it first, then pick it here."}, &choice, choices.data(), static_cast<int>(choices.size())) &&
        choice > 0) {
        attempt(t.status_, [&] {
            auto apps = voice->backgroundApps;
            apps.push_back(voice->runningApps[static_cast<std::size_t>(choice) - 1]);
            voice->setBackgroundApps(std::move(apps));
        });
    }
    const auto allowed = voice->backgroundApps;
    for (const auto& app : allowed) {
        if (bui::settingButton({app.c_str()}, "Remove")) {
            attempt(t.status_, [&] {
                auto apps = voice->backgroundApps;
                std::erase(apps, app);
                voice->setBackgroundApps(std::move(apps));
            });
        }
    }
}

void SettingsUi::connections(TuningPanel& t) {
    auto* voice = t.frame_.voice;
    auto& w = t.settingsWindow_;
    bui::settingsSection("Phone app");
    if (bool on = w.phoneAccess;
        bui::settingToggle({"Allow the phone app", "Talk to her from your phone on your own network.",
                            w.phoneAccess != w.phoneAccessAtStart ? restartBadge : nullptr}, &on)) {
        if (attempt(t.status_, [&] { writeSmallFile(t.voiceDirectory_ / "remote-access.txt", on ? "on" : "off"); }))
            w.phoneAccess = on;
    }
    if (w.phoneAccess) {
        if (w.phonePaired) {
            if (bui::settingButton({"Pairing token", "Anyone with it can control her, so share it only with your phone."}, "Copy Token")) {
                ImGui::SetClipboardText(readKeyFile(t.voiceDirectory_ / "remote.key").c_str());
                t.status_ = "Pairing token copied";
            }
        } else {
            bui::settingInfo("Pairing token", "Created after a restart");
        }
    }

    bui::settingsSection("MCP servers", "Extra tools from programs that run on this computer. Only add servers you trust.");
    if (bool on = voice->mcpEnabled; bui::settingToggle({"Use MCP servers", "She can also add or remove servers, and always asks first."}, &on))
        attempt(t.status_, [&] { voice->setMcpEnabled(on); });
    if (voice->mcpEnabled) {
        voice->refreshMcp(ImGui::GetTime());
        static constexpr const char* uses[]{"Off", "Ask First", "Automatic"};
        for (std::size_t i = 0; i < voice->mcpServers.size(); ++i) {
            const auto server = voice->mcpServers[i];
            if (server.name.empty() || server.name[0] == '!') continue;
            std::string state = server.state == "ready" ? "Running, " + std::to_string(server.tools) + (server.tools == 1 ? " tool" : " tools")
                : server.state == "failed" ? "Failed" : server.state == "starting" ? "Starting" : "Off";
            if (!server.message.empty()) state += ": " + server.message;
            const std::uint32_t dot = server.state == "ready" ? theme::live : server.state == "failed" ? theme::warning : theme::textMuted;
            int use = !server.enabled ? 0 : server.autoApprove ? 2 : 1;
            if (bui::settingSegments({server.name.c_str(), state.c_str(), nullptr, dot}, &use, uses, 3))
                attempt(t.status_, [&] { voice->setMcpServer(i, use != 0, use == 2 || (use == 0 && server.autoApprove)); });
        }
        if (bui::settingButton({"Server list", voice->mcpServers.empty() ? "No servers yet. Ask her to add one, or edit the file."
                                                                        : "Stored in mcp.json."}, "Open File")) {
            attempt(t.status_, [&] {
                const auto path = voice->mcpConfigPath();
                std::filesystem::create_directories(path.parent_path());
                if (!std::filesystem::exists(path)) std::ofstream(path) << "{\n  \"mcpServers\": {}\n}\n";
                openFolder(path);
            });
        }
    }

    bui::settingsSection("Scheduled tasks", "Things she does by herself while compAInion is open.");
    voice->refreshScheduled(ImGui::GetTime());
    const auto tasks = voice->scheduledTasks;
    for (const auto& task : tasks) {
        const std::string next = !task.enabled ? "Paused" : task.nextRun.empty() ? "Finished" : "Next: " + task.nextRun;
        const std::string description = task.when + ". " + next;
        const float pause = bui::settingsButtonWidth("Resume"), remove = bui::settingsButtonWidth("Confirm");
        ImGui::PushID(task.id.c_str());
        if (bui::beginSetting({task.name.c_str(), description.c_str()}, pause + px(6) + remove)) {
            if (bui::settingsButton(task.enabled ? "Pause" : "Resume", pause))
                attempt(t.status_, [&] { voice->requestScheduled(task.enabled ? "pause" : "resume", task.id); });
            ImGui::SameLine();
            if (confirmButton(t, "task" + task.id, "Delete", remove))
                attempt(t.status_, [&] { voice->requestScheduled("delete", task.id); });
            bui::endSetting();
        }
        ImGui::PopID();
    }
    if (tasks.empty())
        bui::settingNote("No tasks yet. Ask her for one, such as \"every morning at nine, tell me the news\".");
}

void SettingsUi::desktop(TuningPanel& t) {
#ifdef _WIN32
    auto& w = t.settingsWindow_;
    auto& d = w.desktop;
    const std::string owner = onlyForCharacter(t);
    bui::settingsSection("Live mode", owner.empty() ? nullptr : t.shareDesktopLook_ ? "The same for every character." : owner.c_str());
    if (!owner.empty()) {
        if (bool share = t.shareDesktopLook_;
            bui::settingToggle({"Same look for every character", share ? "Turn off to go back to each character's own look."
                                                                       : "Turn on to use the look below for all of them."}, &share)) {
            commit(t);
            attempt(t.status_, [&] { t.setShareDesktopLook(share); });
            d = t.desktopPresentation_;
        }
    }
    static constexpr const char* looks[]{"Full Figure", "Corner Peek", "Card"};
    static constexpr const char* lookHelp[]{"She stands on your desktop.", "A portrait that appears in a corner when you call her.",
                                            "A rounded card you can move and resize."};
    int look = d.card.enabled ? 2 : d.cornerPeek ? 1 : 0;
    if (bui::settingSegments({"Show her as", lookHelp[look]}, &look, looks, 3)) {
        d.cornerPeek = look == 1;
        d.card.enabled = look == 2;
        w.desktopEdited = true;
    }
    if (d.card.enabled) {
        static constexpr const char* behaviors[]{"Always on Top", "Peek"};
        int behavior = d.card.peek ? 1 : 0;
        if (bui::settingSegments({"Card behavior", d.card.peek ? "Appears when you call her or she replies." : "Stays in front of other windows."},
                                 &behavior, behaviors, 2)) {
            d.card.peek = behavior == 1;
            w.desktopEdited = true;
        }
        w.desktopEdited |= bui::settingInt({"Card size"}, &d.card.size, CardSettings::minSize, CardSettings::maxSize, "%d px");
    } else if (d.cornerPeek) {
        w.desktopEdited |= bui::settingInt({"Portrait size"}, &d.size, 260, 640, "%d px");
    }
    if (d.cornerPeek || d.card.enabled) {
        static constexpr const char* corners[]{"Top Left", "Top Right", "Bottom Left", "Bottom Right"};
        w.desktopEdited |= bui::settingEnum({d.card.enabled ? "Starting corner" : "Screen corner"}, &d.corner, corners, 4);
    }
    w.desktopEdited |= bui::settingToggle({"Thought bubble", "Short progress messages while she thinks."}, &d.thoughtBubble.enabled);
    if (bui::settingButton({"Framing, colors and bubble style", "Fine-tune each character with a live preview."}, "Open in Properties")) {
        close(t);
        t.tab_ = desktopTab;
    }
    if (d.peekMode()) {
        bui::settingsSection("Calling her", "The same for every character.");
        static constexpr const char* names[]{"Press to Toggle", "Hold Shortcut", "Hold and Hover"};
        static constexpr PeekActivation activations[]{PeekActivation::ToggleShortcut, PeekActivation::HoldShortcut,
                                                      PeekActivation::HoldAndHover};
        int activation = static_cast<int>(std::ranges::find(activations, d.activation) - std::begin(activations));
        const std::string how = "The shortcut is " + shortcutName(d.peek) + ".";
        if (bui::settingEnum({"How to call her", how.c_str()}, &activation, names, 3)) {
            d.activation = activations[activation];
            w.desktopEdited = true;
        }
        w.desktopEdited |= bui::settingToggle({"Listen while she is showing", "Records until you hide her, then sends what you said."},
                                              &d.listenWithPeek);
    }
#else
    (void)t;
#endif
}

void SettingsUi::about(TuningPanel& t) {
    const Renderer& renderer = *t.frame_.renderer;
    bui::settingsSection("compAInion");
    bui::settingInfo("Version", WAIFU_VERSION);
    if (bui::settingButton({"Project page", "Guides, releases and source."}, "Open GitHub"))
        openExternal(L"https://github.com/hindsighttt/compAInion");
    bui::settingsSection("Graphics");
    if (!t.gpuRenderer_.empty()) bui::settingInfo("GPU", t.gpuRenderer_.c_str());
    bui::settingInfo("Memory", t.gpuMemoryLine().c_str());
    char line[64];
    std::snprintf(line, sizeof(line), "%.0f fps", ImGui::GetIO().Framerate);
    bui::settingInfo("Frame rate", line);
    bui::settingInfo("Shaders", renderer.shaderStatus().c_str());
}

void SettingsUi::pages(TuningPanel& t, SettingsPageId page) {
    bui::settingsPage(pageInfo[static_cast<int>(page)].name);
    const bool needsVoice = page == SettingsPageId::Microphone || page == SettingsPageId::Voice || page == SettingsPageId::Behavior ||
                            page == SettingsPageId::Permissions || page == SettingsPageId::Connections;
    if (needsVoice && !t.frame_.voice) {
        bui::settingNote("These settings belong to voice chat, which isn't running. Start compAInion normally to change them.", 0, Icon::Info);
        return;
    }
    switch (page) {
    case SettingsPageId::General: general(t); break;
    case SettingsPageId::Appearance: appearance(t); break;
    case SettingsPageId::Shortcuts: shortcuts(t); break;
    case SettingsPageId::Microphone: microphone(t); break;
    case SettingsPageId::Voice: voice(t); break;
    case SettingsPageId::ApiKeys: apiKeys(t); break;
    case SettingsPageId::Behavior: behavior(t); break;
    case SettingsPageId::Permissions: permissions(t); break;
    case SettingsPageId::Connections: connections(t); break;
    case SettingsPageId::Desktop: desktop(t); break;
    case SettingsPageId::About: about(t); break;
    case SettingsPageId::Count: break;
    }
}

void SettingsUi::draw(TuningPanel& t) {
    auto& w = t.settingsWindow_;
    auto& io = ImGui::GetIO();
    if (!w.speechModelAtStart && t.frame_.voice) {
        w.speechModelAtStart = t.frame_.voice->speechModel;
        w.speechOnGpuAtStart = t.frame_.voice->speechOnGpu;
    }
    const bool idle = t.recordingId_ < 0 && t.capturedKey_ == GLFW_KEY_UNKNOWN;
    // The empty search field takes the cursor when the window opens, which shouldn't cost an extra Esc to close.
    const bool typing = ImGui::GetCurrentContext()->ActiveId != 0 && !w.emptySearchFocused;
    const bool taken = std::ranges::find(t.desktopPresentation_.studio, Shortcut{GLFW_KEY_COMMA, GLFW_MOD_CONTROL}) !=
                       t.desktopPresentation_.studio.end();
    if (idle && !taken && io.KeyCtrl && !io.KeyShift && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_Comma, false)) {
        if (w.open) close(t);
        else if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) open(t);
    }
    if (w.open && !ImGui::IsPopupOpen(windowId)) bui::openSettingsWindow(windowId);
    bool closing = false;
    if (!bui::beginSettingsWindow(windowId, &closing)) return;
    if (!w.open) {
        ImGui::CloseCurrentPopup();
        bui::endSettingsWindow();
        return;
    }
    if (idle && !typing && !w.menuWasOpen && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) closing = true;
    if (!w.desktopEdited) w.desktop = t.desktopPresentation_;
    // Collect what this frame's controls report, so repeating a message shows it again.
    std::string previousStatus = std::exchange(t.status_, {});

    bool compact = false;
    bool searching = w.search[0] != '\0';
    if (bui::beginSettingsNav(&compact)) {
        if (!compact) {
            const auto before = w.search;
            const bool focus = ImGui::IsWindowAppearing() || (io.KeyCtrl && idle && ImGui::IsKeyPressed(ImGuiKey_F, false));
            const bool focused = bui::navSearch(w.search.data(), w.search.size(), focus);
            w.emptySearchFocused = focused && w.search[0] == '\0';
            if (w.search != before) {
                w.scrollToTop = true;
                w.confirm.clear();
            }
            ImGui::Dummy({0, px(8)});
        }
        searching = w.search[0] != '\0';
        for (int i = 0; i < static_cast<int>(SettingsPageId::Count); ++i) {
            const auto page = static_cast<SettingsPageId>(i);
#ifndef _WIN32
            if (page == SettingsPageId::Desktop) continue;
#endif
            if (bui::navItem(pageInfo[i].name, pageInfo[i].icon, !searching && w.page == page, compact)) {
                w.page = page;
                w.search.fill('\0');
                w.scrollToTop = true;
                w.toast.clear();
                w.confirm.clear();
                searching = false;
            }
            if (pageInfo[i].groupEnd) bui::navGap();
        }
    }
    bui::endSettingsNav();

    if (std::exchange(w.scrollToTop, false)) ImGui::SetNextWindowScroll({0, 0});
    if (bui::beginSettingsBody("##body")) {
        if (compact) { // The narrow page list has no room for the search field.
            const auto before = w.search;
            const bool focused = bui::navSearch(w.search.data(), w.search.size(), io.KeyCtrl && idle && ImGui::IsKeyPressed(ImGuiKey_F, false));
            w.emptySearchFocused = focused && w.search[0] == '\0';
            if (w.search != before) w.confirm.clear();
            searching = w.search[0] != '\0';
            ImGui::Dummy({0, px(16)});
        }
        bui::setSettingsFilter(searching ? w.search.data() : "");
        if (searching) {
            for (int i = 0; i < static_cast<int>(SettingsPageId::Count); ++i) pages(t, static_cast<SettingsPageId>(i));
            if (!bui::settingsShown()) {
                const std::string none = std::string("No settings match \"") + w.search.data() + "\".";
                ImGui::TextDisabled("%s", none.c_str());
            }
        } else {
            pages(t, w.page);
        }
        ImGui::Dummy({0, px(24)});
    }
    bui::endSettingsBody();

    if (!ImGui::IsAnyItemActive()) commit(t);
    // The status bar that normally shows messages is behind this window.
    const double now = ImGui::GetTime();
    if (t.status_.empty()) {
        t.status_ = std::move(previousStatus);
    } else {
        w.toast = t.status_;
        w.toastTime = now;
    }
    if (const double age = now - w.toastTime; age < 4.0 && !w.toast.empty())
        bui::settingsToast(w.toast.c_str(), static_cast<float>(std::min(1.0, (4.0 - age) * 3.0)));
    w.menuWasOpen = ImGui::GetCurrentContext()->OpenPopupStack.Size > ImGui::GetCurrentContext()->BeginPopupStack.Size;
    if (closing && w.open) close(t);
    if (!w.open) ImGui::CloseCurrentPopup();
    bui::endSettingsWindow();
}

} // namespace waifu
