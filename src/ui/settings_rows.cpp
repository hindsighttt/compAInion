// The list of settings behind every page and panel, and the groups that appear in more than one of them.

#include "settings_rows.hpp"
#include "capture.hpp"
#include "files.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#else
#include "mac/system.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <span>
#include <imgui_internal.h>

namespace studio {

using namespace ui;
using waifu::StudioUi;
using waifu::lower;

namespace {
constexpr Type help12{Face::Regular, 12, 19.5f};

} // namespace

#ifdef __APPLE__
void openWithWindows(const char* target) {
    if (!capturing()) waifu::mac::open(target);
}
void openWithWindows(const wchar_t* target) {
    const std::wstring_view address(target); // Web addresses, which are ASCII.
    std::string narrow;
    for (const wchar_t c : address) narrow += static_cast<char>(c);
    openWithWindows(narrow.c_str());
}
#else
void openWithWindows(const wchar_t* target) {
    if (!capturing()) ShellExecuteW(nullptr, L"open", target, nullptr, nullptr, SW_SHOWNORMAL);
}
#endif

// ----- The list ----------------------------------------------------------------------------------
void Settings::section(std::string_view title, std::string_view help, bool* toggle, bool* toggled, bool startsOpen) {
    finish();
    title_ = title;
    help_ = help;
    if (mode == Mode::Cards) {
        card_.emplace(beginCard(*column, title, startsOpen, toggle, toggled));
        inner_ = card_->inner;
        open_ = true;
        hidden_ = !card_->visible;
        if (!help.empty() && card_->visible) {
            inner_.y += paragraph(inner_.list, inner_.x, inner_.y, inner_.w, help, help12, theme.dim) + 4;
        }
    }
}
void Settings::finish() {
    if (card_) {
        card_->inner.y = inner_.y;
        endCard(*column, *card_);
        card_.reset();
    }
    if (back_) {
        column->y = inner_.y + 4;
        back_->finish(column->y);
        back_.reset();
    }
    open_ = hidden_ = false;
}
void Settings::open() {
    if (open_) return;
    open_ = true;
    Column& c = *column;
    c.y += 28;
    if (mode == Mode::Results) {
        const std::string name = settingsPageName(page);
        const Rect r{c.x, c.y, textWidth(name, medium13), 19.5f};
        const Id key = id(c.key(name), "heading");
        const Hit h = hit(key, r, name + " page");
        text(c.list, r.x, r.y, name, medium13, theme.a);
        if (h.hovered) fill(c.list, {r.x, r.b() - 2, r.w, 1}, theme.a);
        if (h.focused) focusRing(r, 4);
        if (h.clicked) waifu::SettingsUi::open(t, page);
        c.y += 27.5f;
    } else {
        text(c.list, c.x, c.y, title_, medium13, theme.fg);
        c.y += 19.5f;
        if (!help_.empty()) c.y += 4 + paragraph(c.list, c.x, c.y + 4, c.w, help_, help12, theme.dim);
        c.y += 10;
    }
    back_.emplace(c.list, c.x, c.y, c.w, theme.panel, 20.0f);
    inner_ = {c.list, c.x + 20, c.y + 4, c.w - 40, false, c.id};
}
bool Settings::row(std::string_view label, std::string_view help) {
    if (mode == Mode::List) {
        if (list) list->push_back({page, title_, std::string(label)});
        return false;
    }
    if (mode == Mode::Cards) return !hidden_;
    if (mode == Mode::Results) {
        const std::string all = lower(settingsPageName(page) + " " + title_ + " " + std::string(label) + " " + std::string(help));
        if (all.find(query) == std::string::npos) return false;
        ++found;
    }
    open();
    return true;
}

bool Settings::toggle(std::string_view label, std::string_view help, bool& value, std::string_view caution, bool enabled) {
    return row(label, help) && rowToggle(inner_, {label, help}, value, caution, enabled);
}
bool Settings::slider(std::string_view label, std::string_view help, int& value, int min, int max, const char* format, std::optional<double> reset) {
    return row(label, help) && rowSlider(inner_, {label, help}, value, min, max, {.format = format, .reset = reset});
}
bool Settings::slider(std::string_view label, std::string_view help, float& value, float min, float max, const char* format, std::optional<double> reset) {
    return row(label, help) && rowSlider(inner_, {label, help}, value, min, max, {.format = format, .reset = reset});
}
bool Settings::segments(std::string_view label, std::string_view help, Names names, int& value) {
    return row(label, help) && rowSegments(inner_, {label, help}, names, value);
}
bool Settings::select(std::string_view label, std::string_view help, Names names, int& value) {
    return row(label, help) && rowSelect(inner_, {label, help}, names, value);
}
bool Settings::color(std::string_view label, std::string_view help, std::array<float, 3>& gamma) {
    return row(label, help) && rowColor(inner_, {label, help}, gamma);
}
bool Settings::linearColor(std::string_view label, std::string_view help, std::array<float, 3>& value) {
    return row(label, help) && rowLinearColor(inner_, {label, help}, value.data());
}
bool Settings::button(std::string_view label, std::string_view help, std::string_view text, bool enabled) {
    return row(label, help) && rowButton(inner_, {label, help}, text, Tone::Quiet, enabled);
}
void Settings::value(std::string_view label, std::string_view text) {
    if (row(label)) rowValue(inner_, {label}, text);
}
bool Settings::shortcut(int number, std::string_view label, std::string_view help, waifu::Shortcut& binding,
                        std::span<const waifu::Shortcut> conflicts, bool optional) {
    // The same shortcut can be on two pages, so each place records under its own number.
    return row(label, help) && StudioUi::shortcutRow(t, inner_, number, {label, help}, binding, conflicts, optional);
}
void Settings::note(std::string_view text) {
    if (mode != Mode::Page && mode != Mode::Cards) return;
    if (hidden_) return;
    open();
    rowNote(inner_, text);
}
void Settings::warning(std::string_view text) {
    if ((mode != Mode::Page && mode != Mode::Cards) || hidden_) return;
    open();
    rowWarning(inner_, text);
    inner_.y += 10;
}
void Settings::when(bool on, std::string_view name, const std::function<void()>& rows) {
    if (mode == Mode::List || mode == Mode::Results) {
        if (on || mode == Mode::List) rows();
        return;
    }
    if (hidden_) return;
    open();
    const Fold fold = beginFold(id(inner_.key(title_), name), inner_.y, on, inner_.w + 16, inner_.x - 8);
    if (!fold.visible) return;
    rows();
    inner_.y = endFold(fold, inner_.y);
}

// ----- Shared groups -------------------------------------------------------------------------------
namespace {
// A button that can't be taken back asks once more, in place.
std::string armed;
double armedAt = 0;
bool confirmIcon(const std::string& name, float right, float cy, std::string_view label, std::string_view word) {
    const Id key = id(name);
    if (armed != name) {
        if (iconButton(key, right - 36, cy - 18, Icon::Trash2, label, {.tip = -1})) {
            armed = name;
            armedAt = now();
        }
        return false;
    }
    const float w = buttonWidth(word);
    const Rect r{right - w, cy - 18, w, 36};
    const bool pressed = button(id(key, "sure"), r, word, Tone::Danger);
    // The second half of a double-click isn't a confirmation.
    if (pressed && now() - armedAt > 0.4) {
        armed.clear();
        return true;
    }
    if (!pressed && now() - armedAt > 0.1 && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !pointerIn(r)) armed.clear();
    return false;
}

std::string plural(int count, std::string_view word) { return std::to_string(count) + " " + std::string(word) + (count == 1 ? "" : "s"); }
} // namespace

bool confirmDelete(const std::string& name, float right, float cy, std::string_view label, std::string_view word) {
    return confirmIcon(name, right, cy, label, word);
}

void voicePlayback(Settings& s) {
    auto* voice = StudioUi::voice(s.t);
    auto& edited = StudioUi::edits(s.t);
    edited.voiceEdited |= s.slider("Volume", {}, voice->volume, 0, 100, "%.0f%%");
    edited.voiceEdited |= s.toggle("Mute her voice", "Replies still play her animations and lip sync.", voice->muteVoice);
    if (bool on = voice->duckApps; s.toggle("Lower other apps while she speaks", "They return to their own volume afterwards.", on))
        attempt(s.t, [&] { voice->setDuckApps(on); });
    s.when(voice->duckApps, "duck", [&] { edited.duckEdited |= s.slider("Lower by", {}, voice->duckAmount, 0, 100, "%.0f%%", 75); });
}
void voiceModel(Settings& s) {
    auto* voice = StudioUi::voice(s.t);
    auto& edited = StudioUi::edits(s.t);
    static const std::vector<std::string> models(std::begin(waifu::fishModels), std::end(waifu::fishModels));
    static const std::vector<std::string> qualities(std::begin(waifu::fishQualities), std::end(waifu::fishQualities));
    static constexpr const char* help[]{"Best sound, slowest to start.", "A mix of sound and speed.", "Quickest to start speaking."};
    if (app.website) {
        // What each plan has, its own first. The server uses that one when another is saved.
        static constexpr std::array all{6, 0, 5, 1, 3};
        const auto plan = app.account.status().plan;
        const auto included = !plan ? std::span<const int>(all) : plan->id == "free" ? std::span<const int>(all).first(2) : std::span<const int>(all).last(3);
        std::vector<std::string> names;
        for (const int model : included) names.push_back(models[static_cast<std::size_t>(model)]);
        for (auto& name : names) name = name.substr(0, name.find(" (")); // Nothing here costs extra.
        const auto saved = std::ranges::find(included, voice->fishModel);
        int chosen = saved == included.end() ? 0 : static_cast<int>(saved - included.begin());
        if (s.select("Voice model", "The ones your plan includes.", names, chosen)) {
            voice->fishModel = included[static_cast<std::size_t>(chosen)];
            edited.voiceEdited = true;
        }
    } else edited.voiceEdited |= s.select("Voice model", "The free ones cost nothing. The others use Fish Audio credits.", models, voice->fishModel);
    edited.voiceEdited |= s.segments("Quality", help[std::clamp(voice->fishQuality, 0, 2)], qualities, voice->fishQuality);
}
void herVoice(Settings& s) {
    auto* voice = StudioUi::voice(s.t);
    auto& edited = StudioUi::edits(s.t);
    float speed = static_cast<float>(voice->fishSpeed);
    if (s.slider("Speaking speed", "1.0 is normal.", speed, 0.5f, 2.0f, "%.2fx", 1)) {
        voice->fishSpeed = std::round(static_cast<double>(speed) * 100.0) / 100.0;
        edited.voiceEdited = true;
    }
    static const std::string defaultVoice = std::string(waifu::default_character::name) + "'s voice";
    const bool usesDefault = voice->fishVoiceReference == waifu::default_character::voice;
    const std::string help = usesDefault ? "Using " + defaultVoice + "." : "The 32-character ID from a Fish Audio voice page.";
    if (!s.row("Voice ID", help)) return;
    const std::string draft = waifu::trimmed(voice->fishVoiceDraft.data());
    const bool changed = draft != voice->fishVoiceReference;
    const auto before = voice->fishVoiceDraft;
    Column& c = s.at();
    const float apply = buttonWidth("Apply");
    const auto keep = c.w;
    bool enter = false;
    if (c.compact) {
        enter = rowField(c, {"Voice ID", help}, voice->fishVoiceDraft.data(), voice->fishVoiceDraft.size(), "32-character ID", ImGuiInputTextFlags_EnterReturnsTrue);
    } else {
        const Rect box = rowBox(c, {"Voice ID", help}, 280, 36);
        enter = textField(c.key("Voice ID"), box.middle(36), voice->fishVoiceDraft.data(), voice->fishVoiceDraft.size(), "32-character ID", ImGuiInputTextFlags_EnterReturnsTrue);
    }
    c.w = keep;
    edited.voiceIdTyped |= voice->fishVoiceDraft != before;
    const bool wrong = changed && !draft.empty() && !waifu::validFishVoice(draft);
    s.when(changed || !usesDefault, "voice id", [&] {
        Column& row = s.at();
        const float y = row.y + 2;
        float x = row.x + row.w;
        if (changed) {
            x -= apply;
            enter |= button(row.key("Apply voice"), {x, y, apply, 36}, "Apply", Tone::Light, Icon::None, !draft.empty());
            x -= 8;
        }
        if (!usesDefault) {
            const float w = buttonWidth("Use " + defaultVoice);
            if (button(row.key("default voice"), {x - w, y, w, 36}, "Use " + defaultVoice)) {
                voice->fishVoiceReference = waifu::default_character::voice;
                voice->fishVoiceDraft.fill('\0');
                std::ranges::copy(std::string_view(waifu::default_character::voice), voice->fishVoiceDraft.begin());
                edited.voiceEdited = true;
                s.t.reportStatus("Using " + defaultVoice);
            }
        }
        row.y += 46;
    });
    if (enter && changed) {
        if (wrong || draft.empty()) {
            s.t.reportStatus("A voice ID is 32 characters, using 0-9 and a-f.");
        } else {
            voice->fishVoiceReference = draft;
            edited.voiceEdited = true;
            edited.voiceIdTyped = false;
            s.t.reportStatus("Voice changed");
        }
    }
}
void voiceTiming(Settings& s) {
    auto* voice = StudioUi::voice(s.t);
    auto& edited = StudioUi::edits(s.t);
    edited.voiceEdited |= s.toggle("Prepare the whole reply first", "Avoids gaps mid-sentence. Off: she starts sooner.", voice->bufferReply);
    edited.voiceEdited |= s.slider("Reply delay", voice->bufferReply ? "Pause between the audio being ready and her speaking." : "How much audio to collect before she starts.",
                                   voice->replyDelayMs, 0, 3000, "%.0f ms");
}
void expression(Settings& s) {
    auto* voice = StudioUi::voice(s.t);
    auto& edited = StudioUi::edits(s.t);
    edited.voiceEdited |= s.toggle("Emotions", "Her voice carries emotion and her face shows it.", voice->emotions);
    edited.voiceEdited |= s.toggle("Choose her own animations", "She can sit, sleep or react when it fits.", voice->animationControl);
    const bool gestures = voice->emotions && voice->animationControl;
    if (bool on = voice->speechGestures; s.toggle("Gestures while speaking", gestures ? "Plays a matching gesture when she sounds surprised or shy." : "Needs the two settings above.", on, {}, gestures))
        attempt(s.t, [&] { voice->setSpeechGestures(on); });
    if (bool on = voice->holdGestures; s.toggle("Hold gestures until she finishes", "Off: each gesture plays once, then she returns to idle.", on, {}, voice->animationControl))
        attempt(s.t, [&] { voice->setHoldGestures(on); });
}
void sees(Settings& s, bool inPanel) {
    auto* voice = StudioUi::voice(s.t);
    auto& edited = StudioUi::edits(s.t);
    edited.voiceEdited |= s.toggle(inPanel ? "See your screen" : "Screen", "Your screen, one window, or where the pointer is.", voice->screenAccess);
    edited.voiceEdited |= s.toggle(inPanel ? "Read your clipboard" : "Clipboard", "Text, images and files you copied.", voice->clipboardAccess);
}
void does(Settings& s) {
    auto* voice = StudioUi::voice(s.t);
    static const std::array<std::string, 2> modes{"Ask first", "Automatic"};
    int mode = voice->desktopPermissions;
    if (s.segments("Approvals", mode == 0 ? "She asks before editing files, running commands or starting coding agents." : "She edits files, runs commands and starts coding agents without asking.", modes, mode))
        attempt(s.t, [&] { voice->setDesktopPermissions(mode); });
    if (bool on = voice->fullDiskAccess; s.toggle("Files on the whole computer", "Off: only the workspace folder. Coding agents always stay there.", on, "Her file tools can read and edit files anywhere on this computer."))
        attempt(s.t, [&] { voice->setFullDiskAccess(on); });
    if (bool on = voice->backgroundControl; s.toggle("Use apps in the background", "She can read, click and type in permitted app windows while you work.", on))
        attempt(s.t, [&] { voice->setBackgroundControl(on); });
    s.when(voice->backgroundControl, "every app", [&] {
        if (bool on = voice->backgroundAnyApp; s.toggle("Allow every app", "She can use any supported app you open. Turn this off to use your saved app list.", on, "Pages and documents can contain text meant to steer her."))
            attempt(s.t, [&] { voice->setBackgroundAnyApp(on); });
    });
    s.when(voice->desktopPermissions == 1 && (voice->fullDiskAccess || voice->backgroundControl), "automatic", [&] {
        s.warning("Approvals are automatic, so she uses these without asking. Pages and documents can contain text meant to steer her.");
    });
}

namespace {
// A row of a list: something on the left, two lines, and controls at its right end.
Rect listRow(Column& c, float left, std::string_view title, std::string_view detail, float controls) {
    const Rect r{c.x, c.y, c.w, detail.empty() ? 48.0f : 47.5f};
    const float x = r.x + left, w = r.w - left - controls - 12;
    if (detail.empty()) textIn(c.list, {x, r.y, w, r.h}, title, regular13, theme.fg);
    else {
        textIn(c.list, {x, r.y + 6, w, 19.5f}, title, regular13, theme.fg);
        textIn(c.list, {x, r.y + 25.5f, w, 16}, detail, regular12, theme.dim);
    }
    c.y += r.h;
    return r;
}

// Draws a list whose rows rise in when added and slide out when removed, while the rest close the gap.
template<class T, class Name, class Draw>
void movingRows(Settings& s, std::string_view list, const std::vector<T>& items, Name&& name, Draw&& draw) {
    struct Row { T item; bool here; };
    struct List { std::vector<Row> rows; int seen = -10; };
    static std::map<Id, List> lists;
    if (s.mode != Settings::Mode::Page && s.mode != Settings::Mode::Cards) return;
    const Id key = id(id(s.mode == Settings::Mode::Page ? std::string_view{"page rows"} : "card rows"), list);
    auto& kept = lists[key];
    auto& rows = kept.rows;
    // A page that just opened shows its rows in place.
    const bool fresh = kept.seen < ImGui::GetFrameCount() - 2;
    if (fresh) rows.clear();
    kept.seen = ImGui::GetFrameCount();
    for (auto& row : rows) row.here = false;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto old = std::ranges::find_if(rows, [&](const Row& row) { return name(row.item) == name(items[i]); });
        if (old != rows.end()) *old = {items[i], true};
        else rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(std::min(i, rows.size())), {items[i], true});
    }
    std::erase_if(rows, [&](const Row& row) {
        const Id motion = id(key, name(row.item));
        const float amount = std::clamp(spring(motion, row.here ? 1.0f : 0.0f, 420, 34, fresh ? 1.0f : 0.0f), 0.0f, 1.0f);
        if (!row.here && amount < 0.01f) {
            resetMotion(motion);
            return true;
        }
        if (!s.row(name(row.item))) return false;
        Column& c = s.at();
        const float top = c.y;
        const Group group(c.list, true);
        draw(row.item, row.here);
        c.y = top + (c.y - top) * amount;
        group.end(1, {}, {row.here ? 0 : 24 * (1 - amount), row.here ? 8 * (1 - amount) : 0}, amount);
        return false;
    });
}
} // namespace

void allowedApps(Settings& s) {
    auto* voice = StudioUi::voice(s.t);
    if (!s.listing()) voice->refreshRunningApps(now());
    if (s.mode == Settings::Mode::Page || s.mode == Settings::Mode::Cards) {
        const auto allowed = voice->backgroundApps;
        movingRows(s, "apps", allowed, [](const std::string& name) { return name; }, [&](const std::string& name, bool here) {
            Column& c = s.at();
            const Rect r = listRow(c, 44, name, {}, 40);
            const Rect tile{r.x, r.cy() - 16, 32, 32};
            fill(c.list, tile, theme.controlHover, 8);
            textIn(c.list, tile, std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])))), medium13, theme.fg, Align::Center);
            if (iconButton(c.key("remove " + name), r.r() - 36, r.cy() - 18, Icon::Trash2, "Remove " + name, {.tip = -1}) && here) {
                attempt(s.t, [&] {
                    auto apps = voice->backgroundApps;
                    std::erase(apps, name);
                    voice->setBackgroundApps(std::move(apps));
                });
                toast(name + " removed", Notice::Plain, [voice, allowed] {
                    try {
                        voice->setBackgroundApps(allowed);
                    } catch (const std::exception&) {
                    }
                });
            }
        });
        if (allowed.empty()) s.note("No apps allowed yet. Open the app, then pick it below.");
    }
    std::vector<std::string> choices{"Choose an open app"};
    choices.insert(choices.end(), voice->runningApps.begin(), voice->runningApps.end());
    int choice = 0;
    if (s.select("Add an app", "Open it first, then pick it here.", choices, choice) && choice > 0)
        attempt(s.t, [&] {
            auto apps = voice->backgroundApps;
            apps.push_back(voice->runningApps[static_cast<std::size_t>(choice) - 1]);
            voice->setBackgroundApps(std::move(apps));
        });
}

void servers(Settings& s) {
    auto* voice = StudioUi::voice(s.t);
    if (bool on = voice->mcpEnabled; s.toggle("Use MCP servers", "She can also add or remove servers, and always asks first.", on))
        attempt(s.t, [&] { voice->setMcpEnabled(on); });
    s.when(voice->mcpEnabled, "servers", [&] {
        if (!s.listing()) voice->refreshMcp(now());
        static const std::array<std::string, 3> uses{"Off", "Ask first", "Automatic"};
        if (s.mode == Settings::Mode::Page || s.mode == Settings::Mode::Cards)
        {
            const auto all = voice->mcpServers;
            movingRows(s, "servers", all, [](const auto& server) { return server.name; }, [&](const auto& server, bool) {
                if (server.name.empty() || server.name[0] == '!') return;
                Column& c = s.at();
                std::string state = server.state == "ready" ? "Running, " + plural(server.tools, "tool") : server.state == "failed" ? "Failed" : server.state == "starting" ? "Starting" : "Off";
                if (!server.message.empty()) state += ": " + server.message;
                const Rect r = listRow(c, 20, server.name, state, 128);
                const float pulse = server.state == "starting" && !still ? 0.75f + 0.25f * static_cast<float>(std::cos(now() * IM_PI)) : 1.0f;
                circle(c.list, r.x + 4, r.cy(), 4, (server.state == "ready" ? good : server.state == "failed" || server.state == "starting" ? warn : theme.controlHover).fade(pulse));
                int use = !server.enabled ? 0 : server.autoApprove ? 2 : 1;
                if (select(c.key("use " + server.name), {r.r() - 128, r.cy() - 18, 128, 36}, uses, use, server.name + " use"))
                    attempt(s.t, [&] {
                        const auto at = std::ranges::find(voice->mcpServers, server.name, [](const auto& entry) { return entry.name; });
                        if (at != voice->mcpServers.end())
                            voice->setMcpServer(static_cast<std::size_t>(at - voice->mcpServers.begin()), use != 0, use == 2 || (use == 0 && server.autoApprove));
                    });
            });
        }
        if (s.button("Server list", voice->mcpServers.empty() ? "No servers yet. Ask her to add one, or edit the file." : "Stored in mcp.json.", "Open file"))
            attempt(s.t, [&] {
                const auto path = voice->mcpConfigPath();
                std::filesystem::create_directories(path.parent_path());
                if (!std::filesystem::exists(path)) std::ofstream(path) << "{\n  \"mcpServers\": {}\n}\n";
                openWithWindows(path.c_str());
            });
    });
}

void tasks(Settings& s) {
    auto* voice = StudioUi::voice(s.t);
    if (s.mode != Settings::Mode::Page && s.mode != Settings::Mode::Cards) return;
    voice->refreshScheduled(now());
    const auto all = voice->scheduledTasks;
    movingRows(s, "tasks", all, [](const auto& task) { return task.id; }, [&](const auto& task, bool) {
        Column& c = s.at();
        const std::string next = !task.enabled ? "Paused" : task.nextRun.empty() ? "Finished" : "Next: " + task.nextRun;
        const Rect r = listRow(c, 48, task.name, task.when + ". " + next, 40);
        fill(c.list, {r.x, r.cy() - 18, 36, 36}, theme.controlRest, 12);
        if (iconButton(c.key("pause" + task.id), r.x, r.cy() - 18, task.enabled ? Icon::Pause : Icon::Play, (task.enabled ? "Pause " : "Resume ") + task.name, {.tip = -1}))
            attempt(s.t, [&] { voice->requestScheduled(task.enabled ? "pause" : "resume", task.id); });
        if (confirmIcon("task" + task.id, r.r(), r.cy(), "Delete " + task.name, "Delete"))
            attempt(s.t, [&] { voice->requestScheduled("delete", task.id); });
    });
    if (all.empty()) s.note("No tasks yet. Ask her for one, such as \"every morning at nine, tell me the news\".");
}

void calling(Settings& s, waifu::DesktopPresentation& d, bool& edited, int shortcutId) {
    using waifu::PeekActivation;
    static const std::array<std::string, 3> names{"Press to toggle", "Hold shortcut", "Hold and hover"};
    static constexpr std::array activations{PeekActivation::ToggleShortcut, PeekActivation::HoldShortcut, PeekActivation::HoldAndHover};
    int activation = static_cast<int>(std::ranges::find(activations, d.activation) - activations.begin());
    const std::string shortcut = waifu::shortcutName(d.peek);
    const std::string how = d.activation == PeekActivation::HoldAndHover
            ? "In Live, hold " + shortcut + (d.card.enabled ? " and move the pointer over the card." : " and move the pointer into the chosen corner.")
        : d.activation == PeekActivation::HoldShortcut ? "In Live, hold " + shortcut + " to show her. Release to hide her."
                                                       : "In Live, press " + shortcut + " to show or hide her.";
    if (s.select("How to call her", how, names, activation)) {
        d.activation = activations[static_cast<std::size_t>(activation)];
        edited = true;
    }
    const auto* voice = StudioUi::voice(s.t);
    const std::array conflicts{d.openStudio, voice ? waifu::effectiveVoiceShortcut(voice->talkShortcut, true) : waifu::Shortcut{},
                               voice ? waifu::effectiveVoiceShortcut(voice->muteShortcut, true) : waifu::Shortcut{},
                               voice ? voice->systemAudioShortcut : waifu::Shortcut{}, voice ? voice->dictationShortcut : waifu::Shortcut{}};
    edited |= s.shortcut(shortcutId, "Peek", "Shows or hides the corner portrait or card.", d.peek, conflicts);
    edited |= s.toggle("Listen while she is showing", "Records until you hide her, then sends what you said.", d.listenWithPeek);
}

} // namespace studio
