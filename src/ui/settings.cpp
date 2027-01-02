// The Settings window. Every page is the app's own list of settings, with its names, ranges and effects.

#include "capture.hpp"
#include "modal.hpp"
#include "settings_rows.hpp"

#include "avatar.hpp"
#include "files.hpp"
#include "../first_start.hpp"
#include "render_settings.hpp"
#include "renderer.hpp"
#include "updates.hpp"
#if defined(_WIN32) || defined(__APPLE__)
#include "startup_entry.hpp"
#endif

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

#include <GLFW/glfw3.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <fstream>

namespace studio {
bool confirmDelete(const std::string& name, float right, float cy, std::string_view label, std::string_view word);
void allowedApps(Settings& s);

namespace {
struct PageInfo { const char* name; Icon icon; const char* about; };
constexpr std::array<PageInfo, static_cast<std::size_t>(waifu::SettingsPageId::Count)> pageInfo{{
    {"General", Icon::Settings, "How the app starts and what Studio shows."},
    {"Account", Icon::CircleUserRound, forSystem("Your compAInion account, and this PC's place in it.", "Your compAInion account, and this Mac's place in it.")},
    {"Appearance", Icon::Palette, "Studio, its menus and this window all use it."},
    {"Shortcuts", Icon::Keyboard, "Click a shortcut, then press the new keys. Tap and release a modifier to use it by itself."},
    {"Microphone", Icon::Mic, "How she hears you, and dictation into other apps."},
    {"Voice", Icon::Volume2, "What she sounds like and when she speaks."},
    {"API keys", Icon::KeyRound, "Keys are saved on this computer, in the voice chat folder."},
    {"Behavior", Icon::Smile, "How much she moves and shows what she feels."},
    {"Permissions", Icon::ShieldCheck, "What she can see and do on this computer."},
    {"Connections", Icon::Plug, "Your phone, extra tools and scheduled tasks."},
    {"Desktop", Icon::AppWindow, "How she appears in Live mode."},
    {"About", Icon::Info, "This version, and how it runs on this computer."}}};
} // namespace

std::string settingsPageName(waifu::SettingsPageId page) { return pageInfo[static_cast<std::size_t>(page)].name; }

} // namespace studio

namespace waifu {

using namespace studio;

namespace {

// The fields of the desktop settings that this window edits. The rest belong to the Desktop workspace.
void copyDesktopFields(const DesktopPresentation& from, DesktopPresentation& to) {
    copyDesktopLook(from, to);
    copyPeekControls(from, to);
    to.openStudio = from.openStudio;
    to.studio = from.studio;
}

#ifdef __APPLE__
void localtime_s(std::tm* local, const std::time_t* time) { localtime_r(time, local); }
#endif

// When GitHub was last asked, such as "today at 14:05".
std::string dayAndTime(std::int64_t when) {
    const auto parts = [](std::int64_t seconds) {
        const auto time = static_cast<std::time_t>(seconds);
        std::tm local{};
        localtime_s(&local, &time);
        return local;
    };
    const auto then = parts(when), now = parts(std::time(nullptr)), before = parts(std::time(nullptr) - 24 * 60 * 60);
    const auto same = [&](const std::tm& other) { return then.tm_year == other.tm_year && then.tm_yday == other.tm_yday; };
    char date[32]{}, time[16]{};
    std::strftime(date, sizeof(date), "on %B %d", &then);
    std::strftime(time, sizeof(time), " at %H:%M", &then);
    return (same(now) ? "today" : same(before) ? "yesterday" : std::string(date)) + time;
}

std::string dayOf(std::int64_t when) {
    const auto time = static_cast<std::time_t>(when);
    std::tm local{};
    localtime_s(&local, &time);
    char month[32]{};
    std::strftime(month, sizeof(month), "%B ", &local);
    return month + std::to_string(local.tm_mday);
}

std::string restart(std::string_view help, bool changed) { return std::string(help) + (changed ? " Restart to apply." : ""); }

} // namespace

// ----- Opening, closing and saving -----------------------------------------------------------------
void SettingsUi::open(TuningPanel& t, std::optional<SettingsPageId> page) {
    auto& w = t.settingsWindow_;
    app.dialog = Dialog::None;
    w.open = true;
    w.search.fill('\0');
    if (page) w.page = *page;
    w.scrollToTop = true;
    t.startWithWindows_ = startupRegistered(!studio::capturing()); // Tests leave the entry alone.
    w.phoneAccess = readKeyFile(t.voiceDirectory_ / "remote-access.txt") == "on";
    w.phonePaired = readKeyFile(t.voiceDirectory_ / "remote.key").size() >= 16;
}
void SettingsUi::close(TuningPanel& t) {
    auto& w = t.settingsWindow_;
    if (!w.open) return;
    commit(t);
    ui::closePopover();
    w.open = false;
    for (auto& key : w.keys) {
        key.draft.fill('\0');
        key.editing = key.reveal = false;
    }
}
void SettingsUi::loadKeys(TuningPanel& t) {
    t.settingsWindow_.phoneAccessAtStart = readKeyFile(t.voiceDirectory_ / "remote-access.txt") == "on";
    for (std::size_t i = 0; i < keyInfo.size(); ++i) {
        auto& key = t.settingsWindow_.keys[i];
        key = {};
        key.saved = readKeyFile(t.voiceDirectory_ / keyInfo[i].file);
        key.fromEnvironment = keyFromEnvironment(keyInfo[i]);
    }
}
// Applies and saves what changed. Called when no control is held, and when the window closes.
void SettingsUi::commit(TuningPanel& t) {
    auto& w = t.settingsWindow_;
    auto* voice = t.frame_.voice;
    if (std::exchange(w.voiceEdited, false) && voice) attempt(t, [&] { voice->save(); });
    if (std::exchange(w.duckEdited, false) && voice) attempt(t, [&] { voice->setDuckAmount(voice->duckAmount); });
    if (std::exchange(w.themeEdited, false)) t.saveTheme();
    if (std::exchange(w.desktopEdited, false)) {
        // The Desktop workspace may hold unsaved edits. Save only this window's changes and keep those pending.
        auto pending = t.desktopDraft_;
        t.desktopDraft_ = t.desktopPresentation_;
        copyDesktopFields(w.desktop, t.desktopDraft_);
        t.desktopSettingsError_.clear();
        const std::string status = t.status_;
        t.saveDesktopDraft(false, true);
        if (t.desktopSettingsError_.empty()) t.status_ = status; // It says so for the workspace's own button.
        if (t.desktopDraftActive_) {
            if (t.desktopSettingsError_.empty()) copyDesktopFields(w.desktop, pending);
            t.desktopDraft_ = std::move(pending);
        }
        if (!t.desktopSettingsError_.empty()) t.status_ = std::exchange(t.desktopSettingsError_, {});
    }
}

// ----- Pages -------------------------------------------------------------------------------------
struct SettingsUi::Pages {
    Settings& s;
    TuningPanel& t = s.t;
    SettingsWindow& w = t.settingsWindow_;
    VoiceControls* voice = t.frame_.voice;

    // Heading text for settings that are saved with the open character. Empty without one.
    std::string owner() const {
        const auto character = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
        return character != t.characters_.end() ? "Only for " + character->name + "." : std::string();
    }

    void general() {
        s.section("Startup");
        if (bool startup = t.startWithWindows_; s.toggle(forSystem("Start with Windows", "Start with your Mac"), "Opens her on your desktop when you sign in.", startup))
            if (studio::capturing() || attempt(t, [&] { setStartupRegistered(startup); })) t.startWithWindows_ = startup;
        if (app.updates.status().stage != Updates::Stage::Source &&
            s.toggle("Update automatically", "Downloads new versions and installs them the next time compAInion starts.", app.automaticUpdates)) {
            saveOptions();
            app.updates.switched();
        }
        s.section("Studio");
        s.toggle("Message box", "Type to her from the bottom of the window.", t.promptBoxVisible_);
        s.toggle("Timeline", "The playback bar in Motion.", t.playbackVisible_);
        s.toggle("Performance overlay", "Frame rate and GPU memory over the 3D view.", t.performanceOverlayVisible_);
        s.toggle("VSync", "Matches the frame rate to your monitor.", t.frame_.settings->vsync);
        static const std::array<std::string, 3> backdrops{"Hills", "Night", "Plain"};
        int backdrop = static_cast<int>(app.backdrop);
        if (s.segments("Backdrop", "What's behind her in Studio. Plain uses the look's own background and floor.", backdrops, backdrop)) {
            app.backdrop = static_cast<Backdrop>(backdrop);
            saveOptions();
        }
        if (s.button("Layout", "Puts every panel back where it started.", "Reset layout")) StudioUi::resetLayout(t);
        s.section("Files");
        if (s.button("Voice chat folder", "Settings, session log and API keys.", "Open folder")) StudioUi::openFolder(t);
    }

    // How much of the month's allowance is used, with a bar under it.
    void usage(std::string_view label, std::string_view help, int used, int total, const std::string& amount) {
        using namespace ui;
        if (!s.row(label, help)) return;
        Column& c = s.at();
        const float part = total > 0 ? std::clamp(static_cast<float>(used) / static_cast<float>(total), 0.0f, 1.0f) : 0.0f;
        constexpr Type digits{Face::Regular, 13, 19.5f, 0, true};
        const float width = std::ceil(textWidth(amount, digits)) + 1;
        textIn(c.list, rowBox(c, {label, help}, width, 19.5f), amount, digits, theme.dim, Align::Right);
        const Rect bar{c.x, c.y, c.w, 6};
        fill(c.list, bar, theme.controlHover, 3);
        const float along = tween(id(c.key(label), "used"), part, 0.5f, {}, 0);
        if (along > 0.001f) fill(c.list, {bar.x, bar.y, std::max(6.0f, bar.w * along), 6}, part >= 1 ? ui::warn : theme.a, 3);
        c.y += 6 + 14;
    }
    void account() {
        using namespace ui;
        using Stage = Account::Stage;
        using Problem = Account::Problem;
        auto& account = app.account;
        if (s.mode == Settings::Mode::Page) account.refresh();
        const auto status = account.status();
        const bool connected = status.stage == Stage::Connected, waiting = status.stage == Stage::Waiting;
        s.section(forSystem("This PC", "This Mac"));
        constexpr std::string_view label = "compAInion account";
        if (connected) {
            if (s.button(label, "Connected. It stays that way until you sign out, here or on the website.", "Sign out")) attempt(t, [&] { account.signOut(); });
        } else if (status.stage == Stage::Off) {
            if (s.row(label, "Not available right now. Restart compAInion to try again.")) rowBox(s.at(), {label, "Not available right now. Restart compAInion to try again."}, 0);
        } else if (waiting || status.stage == Stage::Starting) {
            if (s.button(label, waiting ? forSystem("Sign in on the page that opened, check that it shows this code, and approve this PC.", "Sign in on the page that opened, check that it shows this code, and approve this Mac.") : "Getting a code...", "Cancel")) account.cancel();
        } else if (s.button(label, "Not connected. You sign in on our website, so the app never sees your email code.", "Connect account")) account.connect();
        s.when(waiting, "code", [&] {
            if (!s.row("Code")) return;
            Column& c = s.at();
            // It stays while the row folds away.
            if (waiting) w.accountCode = status.code;
            codeBoxes(c.list, c.x, c.y + 8, w.accountCode);
            const float open = buttonWidth("Open the page again");
            if (button(c.key("open page"), {c.x + c.w - open, c.y + 18, open, 36}, "Open the page again") && waiting)
                openWithWindows(pathFromUtf8(Account::pageFor(status.code)).c_str());
            c.y += 8 + 56 + 14;
        });
        switch (status.problem) {
        case Problem::None: break;
        case Problem::Offline: s.warning(connected ? "Can't reach the compAInion server, so this may be out of date." : "Can't reach the compAInion server. Check your internet connection, then try again."); break;
        case Problem::Busy: s.warning("Too many codes were asked for. Wait ten minutes, then try again."); break;
        case Problem::Expired: s.warning("The code ran out. Codes work for ten minutes, so connect again for a new one."); break;
        case Problem::Removed: s.warning(forSystem("This PC was signed out on the website.", "This Mac was signed out on the website.")); break;
        case Problem::NotSaved: s.warning(forSystem("The sign-in couldn't be saved on this PC. Check that the voice chat folder can be written to, then try again.", "The sign-in couldn't be saved on this Mac. Check that the voice chat folder can be written to, then try again.")); break;
        case Problem::StillListed: s.warning(forSystem("Signed out here, but the website couldn't be told. If this PC is still in the list there, sign it out there too.", "Signed out here, but the website couldn't be told. If this Mac is still in the list there, sign it out there too.")); break;
        }
        if (connected && status.plan) {
            const auto& plan = *status.plan;
            std::string name = plan.id;
            name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
            s.section("Plan", "The month starts over on " + dayOf(plan.resetsAt) + ".");
            if (s.button("Your plan", name + ".", "Manage account")) openWithWindows(L"https://compainion.cc/account");
            const auto minutes = [](int amount) { return std::to_string(amount / 60); };
            usage("Her voice", {}, plan.voiceSecondsUsed, plan.voiceSeconds, minutes(plan.voiceSecondsUsed) + " of " + minutes(plan.voiceSeconds) + " min");
            // Long tasks use more of it than short chats, so a number of replies would promise too much.
            const auto percent = plan.replies > 0 ? std::min<long long>(100, plan.repliesUsed * 100LL / plan.replies) : 0;
            usage("Usage", "Longer tasks use more.", plan.repliesUsed, plan.replies, std::to_string(percent) + "% used");
        }
        s.section("Talking to her");
        if (app.website) s.note(connected ? "Her replies and voice come from your account. If you just connected, restart compAInion."
                                          : "She can't talk without your account. Connect it here, then restart compAInion.");
        else s.note("This version talks with your own API keys, and only paid accounts can connect to it. The version from our website talks through your account, also on the Free plan.");
    }

    void themeCards() {
        if (!s.row("Theme")) return;
        using namespace ui;
        Column& c = s.at();
        const std::array themes{themePreset(0), themePreset(1), t.theme_.preset == 2 ? t.theme_ : t.customTheme_};
        const float width = (c.w - 36) / 4;
        ImVec2 size;
        const ImTextureID hills = hillsTexture(&size);
        for (std::size_t i = 0; i < themes.size(); ++i) {
            const Rect r{c.x + (width + 12) * static_cast<float>(i), c.y + 16, width, 96};
            const Id key = c.key(themePresetNames[i]);
            const Hit h = hit(key, {r.x, r.y, r.w, 123.5f}, themePresetNames[i]);
            const bool on = t.theme_.preset == static_cast<int>(i);
            const Group press(c.list);
            fill(c.list, r, toColor(themes[i].background), 16);
            imageCover(c.list, hills, size, r.inset(6, 6), 11);
            const Rect mini{r.r() - 12 - r.w * 0.42f, r.y + 12, r.w * 0.42f, 72};
            fill(c.list, mini, toColor(themes[i].surface), 9);
            fill(c.list, {mini.x + 6, mini.y + 6, (mini.w - 12) * 0.6f, 8}, toColor(themes[i].text), 4);
            fill(c.list, {mini.x + 6, mini.y + 20, mini.w - 12, 12}, toColor(themes[i].panel), 4);
            fill(c.list, {mini.x + 6, mini.y + 38, 28, 12}, toColor(themes[i].accent), 6);
            outline(c.list, r, lerp(lerp(theme.line, theme.controlHover, tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.15f, swift)), theme.a, tween(id(key, "on"), on ? 1.0f : 0.0f, 0.15f, swift)), 16, 2, 0);
            text(c.list, r.x, r.b() + 8, themePresetNames[i], medium13, theme.fg);
            press.end(pressScale(key, h.held), {r.cx(), r.cy()}, {}, 1);
            if (h.focused) focusRing(r.grow(2), 18);
            if (h.clicked && !on) {
                t.theme_ = themes[i];
                t.theme_.preset = static_cast<int>(i);
                applyTheme(t.theme_);
                w.themeEdited = true;
            }
        }
        c.y += 16 + 123.5f + 16;
    }
    void appearance() {
        s.section("Theme");
        themeCards();
        s.section("Colors", "Changing a color saves these colors as your Custom theme.");
        bool recolored = false;
        recolored |= s.color("Accent", "Switches, sliders and selected items.", t.theme_.accent);
        recolored |= s.color("Background", "The window's frame.", t.theme_.background);
        recolored |= s.color("Surface", "Panels, menus and this window.", t.theme_.surface);
        recolored |= s.color("Panels", "Groups inside the panels.", t.theme_.panel);
        recolored |= s.color("Controls", "Buttons and fields.", t.theme_.control);
        recolored |= s.color("Borders", {}, t.theme_.border);
        recolored |= s.color("Text", {}, t.theme_.text);
        recolored |= s.color("Secondary text", {}, t.theme_.textDim);
        if (recolored) {
            t.theme_.preset = 2;
            applyTheme(t.theme_);
            w.themeEdited = true;
        }
    }

    void shortcuts() {
        auto& d = w.desktop;
        s.section("Studio");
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
            w.desktopEdited |= s.shortcut(100 + static_cast<int>(i), studioActions[i], {}, d.studio[i], conflicts);
        }
        for (const auto& [label, chord] : {std::pair{"Search everything", "Ctrl+K"}, std::pair{"Settings", "Ctrl+,"}})
            if (s.row(label)) {
                // These two are fixed, but look like the others.
                const float width = ui::shortcutWidth(chord, false), shown = ui::keysWidth(chord);
                const Rect box = rowBox(s.at(), {label}, width, 36);
                ui::fill(s.at().list, box.middle(36), theme.controlRest, 12);
                ui::keys(s.at().list, box.x + (width - shown) * 0.5f, box.cy(), chord);
            }
        s.when(d.studio != defaultStudioShortcuts, "restore", [&] {
            if (s.button("Studio defaults", "Puts every Studio shortcut above back to its default.", "Restore")) {
                d.studio = defaultStudioShortcuts;
                w.desktopEdited = true;
                t.status_ = "Studio shortcuts restored";
            }
        });
        const auto talkLive = voice ? effectiveVoiceShortcut(voice->talkShortcut, true) : Shortcut{};
        const auto muteLive = voice ? effectiveVoiceShortcut(voice->muteShortcut, true) : Shortcut{};
        const auto computer = voice ? voice->systemAudioShortcut : Shortcut{};
        const auto dictation = voice ? voice->dictationShortcut : Shortcut{};
        s.section("On your desktop", "These work in every app. Peek and Return to Studio only while she is live.");
        const std::array peekConflicts{d.openStudio, talkLive, muteLive, computer, dictation};
        w.desktopEdited |= s.shortcut(130, "Peek", "Shows or hides the corner portrait or card.", d.peek, peekConflicts);
        const std::array openConflicts{d.peek, talkLive, muteLive, computer, dictation};
        w.desktopEdited |= s.shortcut(131, "Return to Studio", {}, d.openStudio, openConflicts);
        if (!voice) return;
        w.voiceEdited |= s.shortcut(123, "Dictation shortcut", {}, voice->dictationShortcut, t.voiceConflicts(3), true);
        s.section("Talking");
        w.voiceEdited |= s.shortcut(121, "Push to talk", voice->talkMode == 0 ? "Not used while the microphone is always on." : "", voice->talkShortcut, t.voiceConflicts(1));
        w.voiceEdited |= s.shortcut(120, "Mute her voice", {}, voice->muteShortcut, t.voiceConflicts(0), true);
        w.voiceEdited |= s.shortcut(122, "Listen to computer audio", {}, voice->systemAudioShortcut, t.voiceConflicts(2), true);
    }

    void microphone() {
        s.section("Input");
        std::vector<std::string> names;
        int index = 0;
        for (std::size_t i = 0; i < voice->microphones.size(); ++i) {
            names.push_back(voice->microphones[i].second);
            if (voice->microphones[i].first == voice->microphone) index = static_cast<int>(i);
        }
        if (names.empty()) names.push_back("Default microphone");
        if (s.select("Microphone", "New devices appear here after a restart.", names, index) && !voice->microphones.empty()) {
            voice->microphone = voice->microphones[static_cast<std::size_t>(index)].first;
            w.voiceEdited = true;
        }
        const std::string talk = shortcutName(effectiveVoiceShortcut(voice->talkShortcut, false));
        bool live = false;
        const float level = s.listing() ? 0 : StudioUi::microphoneLevel(t, live);
        const std::string state = voice->muteMicrophone ? "Muted." : live ? "Listening."
            : voice->talkMode == 1 ? "Hold " + talk + " and speak to test it."
            : voice->talkMode == 2 ? "Press " + talk + " and speak to test it." : "Moves while she listens.";
        if (s.row("Level", state)) {
            constexpr float width = 32 * 4 + 31 * 3;
            const Rect box = rowBox(s.at(), {"Level", state}, width, 36);
            const float shown = voice->muteMicrophone ? 0 : level;
            for (int i = 0; i < 32; ++i) {
                const float lit = ui::tween(ui::id(s.at().key("level"), i), static_cast<float>(i) / 32 < shown ? 1.0f : 0.16f, 0.075f);
                ui::fill(s.at().list, {box.x + 7 * static_cast<float>(i), box.cy() - 12, 4, 24}, (i > 26 ? ui::warn : theme.a).fade(lit), 2);
            }
        }
        w.voiceEdited |= s.toggle("Mute microphone", "She stops hearing you until you turn this off.", voice->muteMicrophone);
        w.voiceEdited |= s.toggle("Level meter on the desktop", "A small overlay while she listens.", voice->microphoneOverlay);
        if (bool on = voice->showTranscript;
            s.toggle("Show what I'm saying", voice->speechModel == 1 && !voice->speechOnGpu ? "Your words appear on screen as you talk. Uses Parakeet for this (about 650 MB)."
                                                                                           : "Your words appear on screen as you talk.", on))
            attempt(t, [&] { voice->setShowTranscript(on); });

        s.section("Talking to her");
        static const std::array<std::string, 3> talkModes{"Always", "Hold", "Toggle"};
        static constexpr const char* talkHelp[]{"She listens all the time and answers when you pause.", "She listens while you hold the shortcut. Holding it also interrupts her.",
                                                "Press once to start, again to send. Starting also interrupts her."};
        w.voiceEdited |= s.segments("When to listen", talkHelp[std::clamp(voice->talkMode, 0, 2)], talkModes, voice->talkMode);
        s.when(voice->talkMode != 0, "talk", [&] { w.voiceEdited |= s.shortcut(141, "Push to talk", {}, voice->talkShortcut, t.voiceConflicts(1)); });

        s.section("Understanding you");
        static const std::array<std::string, 2> speechModels{"Parakeet v3", "Fluid Speech Pro"};
        w.voiceEdited |= s.select("Speech model", restart(voice->speechModel == 1 ? "Downloads about 800 MB the first time." : "Turns what you say into text, on this computer.",
                                                          voice->speechModel != w.speechModelAtStart), speechModels, voice->speechModel);
        s.when(voice->speechModel == 1, "gpu", [&] {
#ifdef __APPLE__
            bool on = false;
            s.toggle("Use graphics card", "Not available on a Mac. Speech runs on the processor.", on, {}, false);
#else
            if (bool on = voice->speechOnGpu; s.toggle("Use graphics card", restart("Understands you faster. Uses about 1.3 GB of graphics memory while voice chat runs.", on != w.speechOnGpuAtStart), on))
                attempt(t, [&] { voice->setSpeechOnGpu(on); });
#endif
        });

        s.section("Dictation", "Types what you say into the app you're using. She doesn't hear it.");
        static const std::array<std::string, 2> holdToggle{"Hold", "Toggle"};
        w.voiceEdited |= s.shortcut(143, "Dictation shortcut", {}, voice->dictationShortcut, t.voiceConflicts(3), true);
        w.voiceEdited |= s.segments("Shortcut mode", voice->dictationMode == 0 ? "Hold to talk. Your words are pasted when you let go." : "Press once to start, again to paste.", holdToggle, voice->dictationMode);
        s.section("Dictation words", "Words dictation hears wrongly, and how you spell them.");
        dictationWords();
        s.section("Computer audio", "Lets her hear what your computer is playing, such as a call, instead of your microphone.");
        w.voiceEdited |= s.shortcut(142, "Listen to computer audio", {}, voice->systemAudioShortcut, t.voiceConflicts(2), true);
        w.voiceEdited |= s.segments("Computer audio mode", voice->systemAudioMode == 0 ? "She listens while you hold the shortcut." : "Press once to start, again to send.", holdToggle, voice->systemAudioMode);
    }

    void clearWord() const {
        w.wordEdited.reset();
        w.wordHeard.fill('\0');
        w.wordCorrect.fill('\0');
    }
    // The two fields of a word. A word being changed has them in its own row, a new one at the end.
    void wordFields(const std::string& label, std::string_view save) const {
        using namespace ui;
        const std::string about = "What it hears, then what to write.";
        Column& c = s.at();
        const float saveWidth = buttonWidth("Save");
        const Rect box = rowBox(c, {label, about, "word"}, 2 * 130 + 16 + saveWidth, 36);
        const float y = box.cy() - 18;
        bool enter = textField(c.key("heard"), {box.x, y, 130, 36}, w.wordHeard.data(), w.wordHeard.size(), "Versal", ImGuiInputTextFlags_EnterReturnsTrue);
        enter |= textField(c.key("correct"), {box.x + 138, y, 130, 36}, w.wordCorrect.data(), w.wordCorrect.size(), "Vercel", ImGuiInputTextFlags_EnterReturnsTrue);
        const bool ready = !trimmed(w.wordHeard.data()).empty() && !trimmed(w.wordCorrect.data()).empty();
        enter |= button(c.key("save word"), {box.r() - saveWidth, y, saveWidth, 36}, save, Tone::Quiet, Icon::None, ready);
        if (enter && ready && attempt(t, [&] { voice->saveDictationWord({w.wordHeard.data(), w.wordCorrect.data()}, w.wordEdited); })) clearWord();
    }
    void dictationWords() {
        using namespace ui;
        if (bool on = voice->dictationLearning;
            s.toggle("Learn from my corrections", "Watches the text box for up to 30 seconds after pasting. Fix a word twice and it asks whether to always use your spelling. Never reads password boxes.", on))
            attempt(t, [&] { voice->setDictationLearning(on); });
        if (s.mode == Settings::Mode::Page) {
            const auto words = voice->dictationWords;
            for (std::size_t i = 0; i < words.size(); ++i) {
                const std::string heard = "Instead of \"" + words[i].heard + "\"";
                if (!s.row(words[i].correct)) continue;
                if (w.wordEdited == i) {
                    wordFields("Change the word", "Save");
                    continue;
                }
                Column& c = s.at();
                const float edit = buttonWidth("Edit");
                const std::string name = "word" + words[i].heard;
                const Rect box = rowBox(c, {words[i].correct, heard, name}, edit + 90, 36);
                if (button(c.key("edit" + name), {box.x, box.cy() - 18, edit, 36}, "Edit")) {
                    w.wordEdited = i;
                    std::snprintf(w.wordHeard.data(), w.wordHeard.size(), "%s", words[i].heard.c_str());
                    std::snprintf(w.wordCorrect.data(), w.wordCorrect.size(), "%s", words[i].correct.c_str());
                }
                if (confirmDelete(name, box.r(), box.cy(), "Delete " + words[i].correct, "Delete") && attempt(t, [&] { voice->removeDictationWord(i); }) && w.wordEdited)
                    clearWord();
            }
        }
        if (!w.wordEdited && s.row("Add a word", "What it hears, then what to write.")) wordFields("Add a word", "Add");
    }

    void voicePage() {
        s.section("Playback");
        voicePlayback(s);
        s.section(app.website ? "Voice quality" : "Fish Audio");
        voiceModel(s);
        s.section("Her voice", owner());
        herVoice(s);
        s.section("Timing");
        voiceTiming(s);
    }

    void apiKey(std::size_t index) {
        using namespace ui;
        const auto& info = keyInfo[index];
        auto& key = w.keys[index];
        std::string help = info.purpose;
        if (key.fromEnvironment) help += std::string(" Set by the ") + info.variable + " environment variable, which is used instead of a saved key.";
        else if (key.saved.empty() && info.required) help += " Voice chat needs this key.";
        if (key.changed) help += " Restart to apply.";
        if (!s.row(info.name, help)) return;
        Column& c = s.at();
        c.y += 2;
        const std::string name = info.name;
        const bool saved = !key.saved.empty();
        const std::string_view main = saved ? "Replace" : "Add key";
        const float mainWidth = buttonWidth(main), removeWidth = 90;
        float width = key.fromEnvironment ? 60.0f : key.editing ? 0.0f : mainWidth + (saved ? 72 + (info.required ? 0 : removeWidth + 8) : 0);
        const Rect box = rowBox(c, {name, help}, width, 36);
        const float y = box.cy() - 18;
        const auto savedAt = [&](float right) {
            textIn(c.list, {right - 60, box.y, 60, box.h}, "Saved", regular13, theme.dim, Align::Right);
            circle(c.list, right - textWidth("Saved", regular13) - 11, box.cy(), 3, key.changed ? ui::warn : ui::good);
        };
        if (key.fromEnvironment) savedAt(box.r());
        else if (!key.editing) {
            float x = box.r() - mainWidth;
            if (button(c.key(name + " edit"), {x, y, mainWidth, 36}, main, saved ? Tone::Quiet : Tone::Light)) key.editing = key.focus = true;
            // compAInion doesn't start without the two voice chat keys, so those can only be replaced.
            if (saved && !info.required) {
                x -= 8;
                if (confirmDelete(name, x, box.cy(), "Remove " + name + " key", "Remove") && attempt(t, [&] { std::filesystem::remove(t.voiceDirectory_ / info.file); })) {
                    key.saved.clear();
                    t.status_ = name + " key removed";
                }
                x -= removeWidth - 8;
            }
            if (saved) savedAt(x - 16);
        }
        const Fold fold = beginFold(id(c.key(name), "edit fold"), c.y, key.editing, c.w + 16, c.x - 8);
        if (fold.visible) {
            const float save = buttonWidth("Save"), cancel = buttonWidth("Cancel"), top = c.y + 2;
            const Rect field{c.x, top, c.w - save - cancel - 16, 36};
            bool submit = textField(c.key(name + " key"), field, key.draft.data(), key.draft.size(), "Paste your key",
                                    ImGuiInputTextFlags_EnterReturnsTrue | (key.reveal ? 0 : ImGuiInputTextFlags_Password), std::exchange(key.focus, false));
            const std::string draft = trimmed(key.draft.data());
            if (button(c.key(name + " cancel"), {field.r() + 8, top, cancel, 36}, "Cancel")) {
                key.draft.fill('\0');
                key.editing = key.reveal = false;
            }
            submit |= button(c.key(name + " save"), {c.x + c.w - save, top, save, 36}, "Save", Tone::Light, Icon::None, !draft.empty());
            // Where to find one, and a way to check what was pasted.
            const float links = top + 44;
            const auto link = [&](float x, std::string_view label) {
                const Rect r{x, links, textWidth(label, medium12), 16};
                const Hit h = hit(c.key(name + std::string(label)), r, label);
                text(c.list, r.x, r.y, label, medium12, h.hovered ? theme.fg : theme.a);
                if (h.focused) focusRing(r.grow(2), 4);
                return std::pair{h.clicked, r.r()};
            };
            const auto [get, after] = link(c.x, "Get a key");
            if (get) openWithWindows(info.url);
            if (link(after + 16, key.reveal ? "Hide what I typed" : "Show what I typed").first) key.reveal = !key.reveal;
            if (submit && !draft.empty()) {
                if (!plausibleKey(draft)) {
                    t.status_ = "That doesn't look like an API key. Copy just the key, without spaces.";
                    key.focus = true;
                } else if (attempt(t, [&] { writeSmallFile(t.voiceDirectory_ / info.file, draft); })) {
                    // Voice chat reads its two keys when it starts, and the web search keys for every search.
                    key.changed = key.changed || (info.required && key.saved != draft);
                    key.saved = draft;
                    key.draft.fill('\0');
                    key.editing = key.reveal = false;
                    t.status_ = name + (key.changed ? " key saved. Restart compAInion to use it." : " key saved");
                }
            }
            c.y = endFold(fold, links + 28);
        }
        c.y += 2;
    }
    void apiKeys() {
        if (!app.website) {
            s.section("Voice chat", "Both are needed for her to answer out loud.");
            apiKey(0);
            apiKey(1);
        }
        s.section("Web search", "Optional. Without a key she searches with Exa, which is free.");
        apiKey(2);
        apiKey(3);
    }

    void behavior() {
        s.section("Expression");
        expression(s);
        s.section("Between animations", owner());
        w.voiceEdited |= s.toggle("Thinking pose", "Used while she prepares an answer.", voice->animateReplies);
        w.voiceEdited |= s.toggle("Finish the current loop first", "Smoother, but she reacts a moment later.", voice->waitForLoopEnd);
        static const std::array<std::string, 2> transitions{"Smooth", "Softer"};
        w.voiceEdited |= s.segments("Transition", {}, transitions, voice->replyTransitionPreset);
        w.voiceEdited |= s.slider("Transition motion", "Small head and upper-body movement during the change.", voice->transitionMotion, 0, 100, "%.0f%%");
    }

    void permissions() {
        s.section("What she can see", "Only when you ask. Images are sent to DeepSeek to be described, and are not kept.");
        sees(s, false);
        if (voice->desktopPermissionFile.empty()) return;
        s.section("What she can do");
        does(s);
        if (!s.listing() && (!voice->backgroundControl || voice->backgroundAnyApp)) return;
        s.section("Allowed apps");
        allowedApps(s);
    }

    void connections() {
        s.section("Phone app");
        if (bool on = w.phoneAccess; s.toggle("Allow the phone app", restart("Talk to her from your phone on your own network.", w.phoneAccess != w.phoneAccessAtStart), on))
            if (attempt(t, [&] { writeSmallFile(t.voiceDirectory_ / "remote-access.txt", on ? "on" : "off"); })) w.phoneAccess = on;
        s.when(w.phoneAccess, "token", [&] {
            if (!w.phonePaired) return s.value("Pairing token", "Created after a restart");
            if (s.button("Pairing token", "Anyone with it can control her, so share it only with your phone.", "Copy token")) {
                ImGui::SetClipboardText(readKeyFile(t.voiceDirectory_ / "remote.key").c_str());
                t.status_ = "Pairing token copied";
            }
        });
        s.section("MCP servers", "Extra tools from programs that run on this computer. Only add servers you trust.");
        servers(s);
        s.section("Scheduled tasks", "Things she does by herself while compAInion is open.");
        tasks(s);
    }

    void desktop() {
        auto& d = w.desktop;
        const std::string who = owner();
        s.section("Live mode", who.empty() ? "" : t.shareDesktopLook_ ? "The same for every character." : who);
        if (!who.empty()) {
            if (bool share = t.shareDesktopLook_; s.toggle("Same look for every character", share ? "Turn off to go back to each character's own look." : "Turn on to use the look below for all of them.", share)) {
                SettingsUi::commit(t);
                attempt(t, [&] { t.setShareDesktopLook(share); });
                d = t.desktopPresentation_;
            }
        }
        static const std::array<std::string, 3> looks{"Full figure", "Corner Peek", "Card"};
        static constexpr const char* lookHelp[]{"She stands on your desktop.", "A portrait that appears in a corner when you call her.", "A rounded card you can move and resize."};
        int look = d.card.enabled ? 2 : d.cornerPeek ? 1 : 0;
        if (s.segments("Show her as", lookHelp[look], looks, look)) {
            d.cornerPeek = look == 1;
            d.card.enabled = look == 2;
            w.desktopEdited = true;
        }
        s.when(d.cornerPeek || d.card.enabled, "corner", [&] {
            static const std::array<std::string, 4> corners{"Top left", "Top right", "Bottom left", "Bottom right"};
            w.desktopEdited |= s.select(d.card.enabled ? "Starting corner" : "Screen corner", {}, corners, d.corner);
        });
        s.when(d.cornerPeek, "size", [&] { w.desktopEdited |= s.slider("Portrait size", {}, d.size, 260, 640, "%.0f px", 440); });
        s.when(d.card.enabled, "card", [&] {
            w.desktopEdited |= s.slider("Card size", {}, d.card.size, CardSettings::minSize, CardSettings::maxSize, "%.0f px", 300);
            static const std::array<std::string, 2> behaviors{"Always on top", "Peek"};
            int behavior = d.card.peek ? 1 : 0;
            if (s.segments("Card behavior", d.card.peek ? "Appears when you call her or she replies." : "Stays in front of other windows.", behaviors, behavior)) {
                d.card.peek = behavior == 1;
                w.desktopEdited = true;
            }
        });
        w.desktopEdited |= s.toggle("Thought bubble", "Short progress messages while she thinks.", d.thoughtBubble.enabled);
        if (s.button("Framing, colors and bubble style", "Fine-tune each character with a live preview.", "Open preview")) StudioUi::go(t, Workspace::Desktop);
        if (!d.peekMode() && !s.listing()) return;
        s.section("Calling her", "The same for every character.");
        calling(s, d, w.desktopEdited, 132);
    }

    void updates() {
        using Stage = Updates::Stage;
        constexpr std::string_view label = "Updates";
        const auto status = app.updates.status();
        const std::string version = "version " + status.version;
        std::string about, action;
        switch (status.stage) {
        case Stage::Source: about = "This copy was built from source. Its updates come from Git."; break;
        case Stage::Unknown: about = "Not checked yet.", action = "Check now"; break;
        case Stage::Checking: about = "Checking for updates..."; break;
        case Stage::UpToDate: about = "You have the latest version. Checked " + dayAndTime(status.checked) + ".", action = "Check now"; break;
        case Stage::Available: about = "Version " + status.version + " is available.", action = "Update"; break;
        case Stage::Downloading: about = "Downloading " + version + ", " + std::to_string(status.percent) + "%."; break;
        case Stage::Ready:
            about = status.blocked ? forSystem("Windows blocked the installer of ", "macOS blocked the installer of ") + version + forSystem(", most likely with Smart App Control. Windows Security shows more.", ". System Settings, Privacy & Security shows more.")
                  : status.tried ? "Installing " + version + " didn't work last time. You can try again." : "Version " + status.version + " is ready to install.";
            action = "Restart to update";
            break;
        case Stage::Failed:
            about = status.version.empty() ? "Couldn't check for updates." : status.full ? "There isn't enough free disk space for " + version + "." : "Couldn't download " + version + ".";
            action = status.version.empty() ? "Check now" : "Try again";
            break;
        }
        if (action.empty()) {
            if (s.row(label, about)) rowBox(s.at(), {label, about}, 0);
        } else if (s.button(label, about, action, !status.restarting)) {
            if (status.stage == Stage::Ready) StudioUi::restartToUpdate(t);
            else if (status.stage == Stage::Available) app.updates.download();
            else {
                app.updates.check(); // Also after a failed download, whose version may have been replaced.
                if (!status.version.empty()) app.updates.download();
            }
        }
        if (!status.version.empty() && s.button("What's new", "What changed in " + version + ".", "Open release page"))
            openWithWindows(((app.website ? L"https://github.com/hindsighttt/compAInion-releases/releases/tag/v" : L"https://github.com/hindsighttt/compAInion/releases/tag/v") + std::wstring(status.version.begin(), status.version.end())).c_str());
    }

    void about() {
        using namespace ui;
        const Renderer& renderer = *t.frame_.renderer;
        s.section("compAInion");
        s.value("Version", std::string(WAIFU_VERSION) + " (new design)");
        updates();
        if (app.website) {
            if (s.button("Website", "Help, plans and your account.", "Open website")) openWithWindows(L"https://compainion.cc");
        } else if (s.button("Project page", "Guides, releases and source.", "Open GitHub")) openWithWindows(L"https://github.com/hindsighttt/compAInion");
        s.section("Graphics");
        if (s.row("Frame time")) {
            Column& c = s.at();
            static float fps = 60;
            static double next = 0;
            if (now() >= next) {
                fps = stage.fps();
                next = now() + 0.4;
            }
            const auto& settings = *t.frame_.settings;
            const std::array<std::pair<const char*, std::string>, 8> stats{{
                {"Frame rate", number("%.0f fps", fps)}, {"Frame time", number("%.1f ms", 1000 / std::max(1.0f, fps))},
                {"Memory", t.gpuMemoryLine()}, {"Triangles", std::to_string(t.frame_.avatar->triangleCount())},
                {"Viewport", std::to_string(static_cast<int>(screen().x * scale())) + " x " + std::to_string(static_cast<int>(screen().y * scale()))},
                {"MSAA", std::to_string(renderer.actualSamples()) + " / " + std::to_string(settings.aa.msaa) + " requested"},
                {"Shadow map", std::to_string(renderer.actualShadowResolution()) + " px"}, {"Shaders", renderer.shaderStatus()}}};
            const float width = (c.w - 32) / 2;
            for (std::size_t i = 0; i < stats.size(); ++i) {
                const Rect r{c.x + (i % 2 ? width + 32 : 0), c.y + 8 + 35.5f * static_cast<float>(i / 2), width, 35.5f};
                textIn(c.list, r, stats[i].first, regular13, theme.dim);
                const float name = textWidth(stats[i].first, regular13) + 12;
                textIn(c.list, {r.x + name, r.y, r.w - name, r.h}, stats[i].second, {Face::Medium, 13, 19.5f, 0, true}, theme.fg, Align::Right);
            }
            c.y += 16 + 35.5f * 4;
        }
        if (!t.gpuRenderer_.empty()) s.value("GPU", t.gpuRenderer_);
        const auto path = renderer.shaderDirectory().u8string();
        if (s.button("Reload shaders", reinterpret_cast<const char*>(path.c_str()), "Reload")) t.frame_.renderer->updateShaders(true);
        if (!renderer.shaderError().empty()) s.warning(renderer.shaderError());
    }

    void draw(SettingsPageId page) {
        s.page = page;
        const bool needsVoice = page == SettingsPageId::Microphone || page == SettingsPageId::Voice || page == SettingsPageId::Behavior ||
                                page == SettingsPageId::Permissions || page == SettingsPageId::Connections;
        if (needsVoice && !voice) return s.note("These settings belong to voice chat, which isn't running.");
        switch (page) {
        case SettingsPageId::General: general(); break;
        case SettingsPageId::Account: account(); break;
        case SettingsPageId::Appearance: appearance(); break;
        case SettingsPageId::Shortcuts: shortcuts(); break;
        case SettingsPageId::Microphone: microphone(); break;
        case SettingsPageId::Voice: voicePage(); break;
        case SettingsPageId::ApiKeys: apiKeys(); break;
        case SettingsPageId::Behavior: behavior(); break;
        case SettingsPageId::Permissions: permissions(); break;
        case SettingsPageId::Connections: connections(); break;
        case SettingsPageId::Desktop: desktop(); break;
        case SettingsPageId::About: about(); break;
        case SettingsPageId::Count: break;
        }
        s.finish();
    }
};

const std::vector<SettingsUi::Entry>& SettingsUi::entries(TuningPanel& t) {
    static std::vector<Entry> all;
    all.clear();
    Settings s(t, Settings::Mode::List, nullptr);
    s.list = &all;
    for (int i = 0; i < static_cast<int>(SettingsPageId::Count); ++i) Pages{s}.draw(static_cast<SettingsPageId>(i));
    return all;
}

// ----- The window ----------------------------------------------------------------------------------
void SettingsUi::draw(TuningPanel& t) {
    using namespace ui;
    auto& w = t.settingsWindow_;
    if (!w.speechModelAtStart && t.frame_.voice) {
        w.speechModelAtStart = t.frame_.voice->speechModel;
        w.speechOnGpuAtStart = t.frame_.voice->speechOnGpu;
    }
    if (!w.desktopEdited) w.desktop = t.desktopPresentation_;
    Modal m = beginModal("Settings", w.open, 1020, 700);
    if (m.draw) {
        if (m.dismissed && !t.editingShortcut_) close(t);
        const Rect box = m.box;
        // Page names.
        text(m.list, box.x + 28, box.y + 24, "Settings", title22, theme.fg);
        const auto before = w.search;
        searchField(id("search"), {box.x + 16, box.y + 69, 204, 40}, w.search.data(), w.search.size(), "Search settings", std::exchange(app.focusSearch, false));
        w.emptySearchFocused = ImGui::IsItemActive();
        if (w.search != before) w.scrollToTop = true;
        const bool searching = w.search[0] != '\0';
        const float top = box.y + 121;
        const Rect names{box.x + 12, top, 212, box.b() - 16 - top};
        const Scroll list = beginScroll(id("pages"), names);
        const float pill = spring(id("page"), 40 * static_cast<float>(w.page));
        const float lit = tween(id("page on"), searching ? 0.0f : 1.0f, 0.15f);
        fill(m.list, {box.x + 16, list.y + pill, 204, 40}, theme.fg.fade(lit), 12);
        for (std::size_t i = 0; i < pageInfo.size(); ++i) {
            const Rect r{box.x + 16, list.y + 40 * static_cast<float>(i), 204, 40};
            const Id key = id(pageInfo[i].name);
            const Hit h = hit(key, r, pageInfo[i].name);
            const bool active = !searching && w.page == static_cast<SettingsPageId>(i);
            const Color ink = lerp(lerp(theme.dim, theme.fg, tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.15f, swift)), theme.bg, tween(id(key, "on"), active ? 1.0f : 0.0f, 0.15f, swift));
            icon(m.list, pageInfo[i].icon, r.x + 20, r.cy(), 16, ink);
            textIn(m.list, {r.x + 40, r.y, r.w - 48, r.h}, pageInfo[i].name, medium13, ink);
            if (h.focused) focusRing(r.inset(2, 2), 10);
            if (h.clicked) {
                w.page = static_cast<SettingsPageId>(i);
                w.search.fill('\0');
                w.scrollToTop = true;
            }
        }
        endScroll(list, list.y + 40 * static_cast<float>(pageInfo.size()));

        // The page.
        const Rect body{box.x + 236, box.y, box.w - 236, box.h};
        fill(m.list, {body.x, body.y, 1, body.h}, theme.line);
        const Id column = id("page body");
        if (std::exchange(w.scrollToTop, false)) ui::scrollTo(column, 0, false);
        const Scroll scroll = beginScroll(column, {body.x + 1, body.y, body.w - 1, body.h});
        Column c{m.list, body.x + 33, scroll.y + 32, body.w - 65 - scroll.gutter, false, column};
        {
            const Swap swap(m.list, id("page swap"), searching ? -1 : static_cast<int>(w.page));
            const auto& info = pageInfo[static_cast<std::size_t>(w.page)];
            const float heading = c.y;
            text(m.list, c.x, c.y, searching ? "Search" : info.name, {Face::Medium, 26, 26, -0.025f}, theme.fg);
            c.y += 26 + 10;
            if (searching) {
                c.y += 20.5f;
                Settings s(t, Settings::Mode::Results, &c);
                s.query = trimmed(w.search.data());
                std::ranges::transform(s.query, s.query.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                for (int i = 0; i < static_cast<int>(SettingsPageId::Count); ++i) Pages{s}.draw(static_cast<SettingsPageId>(i));
                text(m.list, c.x, heading + 36, s.found ? "Change them right here." : "Nothing matches that. Try another word.", regular13, theme.dim);
            } else {
                c.y += paragraph(m.list, c.x, c.y, c.w - 48, info.about, regular13, theme.dim);
                Settings s(t, Settings::Mode::Page, &c);
                Pages{s}.draw(w.page);
            }
        }
        if (app.scrollTo) {
            ui::scrollTo(column, std::max(0.0f, *app.scrollTo - scroll.y - body.h * 0.5f));
            app.scrollTo.reset();
        }
        endScroll(scroll, c.y + 40);
        fill(m.list, {box.r() - 56, box.y + 20, 36, 36}, theme.surface, 12);
        if (iconButton(id("Close settings"), box.r() - 56, box.y + 20, Icon::X, "Close settings", {.glyph = 18, .tip = -1})) close(t);
        endModal(m);
    }
    if (!ImGui::IsAnyItemActive()) commit(t);
}

} // namespace waifu
