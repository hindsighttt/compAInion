// The window itself: frame, top bar, menus, the bubble over her head, messages, and what the views have in common.

#include "app.hpp"
#include "capture.hpp"
#include "first_start.hpp"
#include "modal.hpp"
#include "shell_parts.hpp"

#include "files.hpp"
#include "render_settings_fields.hpp"
#include "window_frame.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

#include <GLFW/glfw3.h>
#include <glm/gtc/type_ptr.hpp>
#include <imgui_internal.h>

#include <algorithm>
#include <fstream>

namespace studio {

App app;
float forcedScale = 0;

namespace {
std::filesystem::path optionsFile;
int toastCount = 0;
} // namespace

void toast(std::string text, Notice notice, std::function<void()> undo) {
    const double stay = undo ? 6.0 : 3.2;
    app.toast = {++toastCount, std::move(text), notice, std::move(undo), ui::now() + stay};
}

std::vector<float> fingerprint(const waifu::RenderSettings& settings) {
    std::vector<float> out;
    waifu::visitRenderSettings(settings, [](const char*) {}, [&](const char*, auto value, auto, auto) { out.push_back(static_cast<float>(value)); },
        [&](const char* key, bool value) { if (std::string_view(key) != "display.vsync") out.push_back(value ? 1.0f : 0.0f); },
        [&](const char*, const glm::vec3& v, bool = false) { out.insert(out.end(), {v.x, v.y, v.z}); },
        [&](const char*, int value, const auto&) { out.push_back(static_cast<float>(value)); });
    return out;
}
bool lookChanged(const waifu::RenderSettings& settings) { return !app.savedLook.empty() && fingerprint(settings) != app.savedLook; }
void lookSaved(const waifu::RenderSettings& settings) {
    app.savedLook = fingerprint(settings);
    app.savedSettings = settings;
}

void loadOptions(const std::filesystem::path& file) {
    optionsFile = file;
    std::ifstream in(file);
    std::string name;
    int value = 0;
    while (in >> name >> value)
        if (name == "backdrop") app.backdrop = static_cast<Backdrop>(std::clamp(value, 0, 2));
        else if (name == "updates") app.automaticUpdates = value != 0;
}
void saveOptions() {
    if (optionsFile.empty() || capturing()) return;
    try { // Whole or not at all: the thread that looks for updates reads it too.
        waifu::replaceFile(optionsFile, "Could not save Studio's options", [](auto& out) {
            out << "backdrop " << static_cast<int>(app.backdrop) << "\nupdates " << app.automaticUpdates << '\n';
        });
    } catch (const std::exception& error) {
        toast(error.what(), Notice::Warn);
    }
}

// ----- Window pieces -----------------------------------------------------------------------------
void windowBorder() {
    using namespace ui;
    const auto [W, H] = screen();
    auto* list = beginLayer("##frame", {0, 0, W, H}, false);
    for (const Rect& side : {Rect{0, 0, W, 10}, Rect{0, H - 10, W, 10}, Rect{0, 10, 10, H - 20}, Rect{W - 10, 10, 10, H - 20}}) fill(list, side, theme.bg);
    cornerOutside(list, 10, 10, 34, 0, theme.bg);
    cornerOutside(list, W - 44, 10, 34, 1, theme.bg);
    cornerOutside(list, W - 44, H - 44, 34, 2, theme.bg);
    cornerOutside(list, 10, H - 44, 34, 3, theme.bg);
    endLayer();
}
void notch(ImDrawList* list, const Rect& r, ImDrawFlags corners, bool left, bool right) {
    ui::fill(list, r, theme.bg, 24, corners);
    if (left) ui::cornerOutside(list, r.x - 21, 10, 22, 1, theme.bg);
    if (right) ui::cornerOutside(list, r.r() - 1, 10, 22, 0, theme.bg);
}
waifu::WindowFrame::Box pixelsOf(const Rect& r) {
    const float s = ui::scale();
    return {static_cast<int>(r.x * s), static_cast<int>(r.y * s), static_cast<int>(r.r() * s), static_cast<int>(r.b() * s)};
}
void windowButtons(GLFWwindow* window, waifu::WindowFrame* frame, ImDrawList* list, float x, waifu::WindowFrame::Layout& chrome) {
    using namespace ui;
    using waifu::WindowFrame;
    const bool maximized = frame ? frame->maximized() : glfwGetWindowAttrib(window, GLFW_MAXIMIZED) || capturing();
    const auto windowButton = [&](int which, Icon glyph, float size, std::string_view label, bool mirrored) {
        const Rect r{x, 12, 36, 36};
        chrome.buttons[static_cast<std::size_t>(which)] = pixelsOf(r);
        x += 40;
        const auto mine = static_cast<WindowFrame::Button>(which + 1);
        const Id key = id(label);
        Hit h = hit(key, r, label);
        if (frame) {
            h.hovered |= frame->hovered() == mine;
            h.held |= frame->pressed() == mine;
        }
        const bool closes = which == 2;
        const float on = tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.18f, cssEase);
        const Group press(list);
        fill(list, r, (closes ? rgb(0xd93a4e) : theme.controlRest).fade(on), 12);
        const int from = list->VtxBuffer.Size;
        icon(list, glyph, r.cx(), r.cy(), size, lerp(theme.dim, closes ? rgb(0xffffff) : theme.fg, on));
        if (mirrored) for (int i = from; i < list->VtxBuffer.Size; ++i) list->VtxBuffer[i].pos.x = 2 * r.cx() - list->VtxBuffer[i].pos.x;
        press.end(pressScale(key, h.held), {r.cx(), r.cy()}, {}, 1);
        if (h.focused) focusRing(r, 12);
        return h.clicked;
    };
    if (windowButton(0, Icon::Minus, 16, "Minimize", false)) glfwIconifyWindow(window);
    if (windowButton(1, maximized ? Icon::Copy : Icon::Square, 14, maximized ? "Restore" : "Maximize", maximized))
        maximized ? glfwRestoreWindow(window) : glfwMaximizeWindow(window);
    if (windowButton(2, Icon::X, 16, "Close", false)) app.dialog = Dialog::Quit;
}
std::vector<ImVec2> markOutline(ImVec2 at, float size) {
    std::vector<ImVec2> points;
    const auto add = [&](float x, float y) { points.push_back({at.x + x * size / 24, at.y + y * size / 24}); };
    const float from = -IM_PI * 0.5f, tail = std::atan2(9.4f, -4.7f), back = std::atan2(5.5f, -8.8f), end = IM_PI * 1.5f;
    for (int i = 0; i <= 72; ++i) add(12 + 10.5f * std::cos(from + (tail - from) * i / 72), 12 + 10.5f * std::sin(from + (tail - from) * i / 72));
    add(2, 22.5f);
    for (int i = 0; i < 48; ++i) add(12 + 10.5f * std::cos(back + (end - back) * i / 48), 12 + 10.5f * std::sin(back + (end - back) * i / 48));
    return points;
}
void fillBelow(ImDrawList* list, const std::vector<ImVec2>& outline, const std::function<float(float)>& surface, ui::Color color) {
    const std::size_t count = outline.size();
    std::size_t start = 0; // Begins above the waves, so every stretch below them is whole.
    while (start < count && outline[start].y > surface(outline[start].x)) ++start;
    if (start == count) {
        list->AddConcavePolyFilled(outline.data(), static_cast<int>(count), color.u32());
        return;
    }
    std::vector<ImVec2> part;
    const auto crossing = [&](ImVec2 a, ImVec2 b) {
        float low = 0, high = 1; // a is above, b below.
        for (int i = 0; i < 12; ++i) {
            const float t = (low + high) * 0.5f, x = a.x + (b.x - a.x) * t, y = a.y + (b.y - a.y) * t;
            (y > surface(x) ? high : low) = t;
        }
        return ImVec2(a.x + (b.x - a.x) * high, a.y + (b.y - a.y) * high);
    };
    for (std::size_t i = 0; i < count; ++i) {
        const ImVec2 a = outline[(start + i) % count], b = outline[(start + i + 1) % count];
        const bool below = a.y > surface(a.x), next = b.y > surface(b.x);
        if (below) part.push_back(a);
        if (!below && next) part.push_back(crossing(a, b));
        if (below && !next) {
            part.push_back(crossing(b, a));
            const float from = part.back().x, to = part.front().x;
            const int steps = std::max(1, static_cast<int>(std::abs(to - from) / 2));
            for (int k = 1; k < steps; ++k) {
                const float x = from + (to - from) * static_cast<float>(k) / static_cast<float>(steps);
                part.push_back({x, surface(x)});
            }
            if (part.size() > 2) list->AddConcavePolyFilled(part.data(), static_cast<int>(part.size()), color.u32());
            part.clear();
        }
    }
}

// ----- Dialog frame ------------------------------------------------------------------------------
Modal beginModal(const char* name, bool open, float width, float height) {
    Modal m;
    const Id key = ui::id(0u, name);
    static std::unordered_map<Id, bool> wasOpen;
    m.appeared = open && !std::exchange(wasOpen[key], open);
    m.shown = ui::presence(key, open, 0.18f);
    if (!m.shown.draw) return m;
    m.draw = true;
    const auto [w, h] = ui::screen();
    // It fades in on its own clock while the window itself springs up.
    if (m.appeared) ui::resetMotion(ui::id(key, "fade"));
    m.alpha = m.shown.leaving ? std::clamp(m.shown.amount, 0.0f, 1.0f) : ui::tween(ui::id(key, "fade"), 1, 0.3f, {0.25f, 0.1f, 0.35f, 1}, 0);
    const float t = m.alpha;
    const std::string behind = std::string("##behind") + name;
    auto* back = ui::beginLayer(behind.c_str(), {0, 0, w, h}, open);
    blurBehind(back, t, 0);
    const ui::Hit outside = ui::hit(ui::id(key, "outside"), {0, 0, w, h}, {}, true, ImGuiButtonFlags_NoNavFocus);
    if (outside.hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Arrow);
    if (outside.clicked && open) m.dismissed = true;
    ui::endLayer();

    width = std::min(width, w - 72);
    height = std::min(height, h - 72);
    m.box = {std::round((w - width) * 0.5f), std::round((h - height) * 0.5f), width, height};
    if (m.appeared) ImGui::SetNextWindowFocus();
    m.list = ui::beginLayer(name, m.box, open);
    // The darkness and the dialog fade together, as one picture that starts in the layer behind.
    const ui::Group together(back, true);
    back->PushClipRect({0, 0}, {w, h});
    back->AddRectFilled({0, 0}, {w, h}, IM_COL32(0, 0, 0, 140));
    back->PopClipRect();
    m.motion.emplace(m.list);
    m.motion->opacity = together.opacity;
    ui::panel(m.list, m.box);
    return m;
}
void endModal(Modal& m) {
    if (!m.draw) return;
    const float t = m.shown.amount;
    const float scale = m.shown.leaving ? 0.98f + 0.02f * t : 0.96f + 0.04f * t;
    m.motion->end(scale, {m.box.cx(), m.box.cy()}, {0, (m.shown.leaving ? 12.0f : 26.0f) * (1 - t)}, m.alpha);
    ui::endLayer();
}

} // namespace studio

namespace waifu {

using namespace studio;

// ----- Things to do ------------------------------------------------------------------------------
void StudioUi::go(TuningPanel& t, Workspace workspace) {
    app.workspace = workspace;
    app.dialog = Dialog::None;
    SettingsUi::close(t);
    t.visible_ = true;
    app.reframe = true;
    if (workspace != Workspace::Look && t.frame_.view) *t.frame_.view = RenderView::Final;
}
void StudioUi::goLive(TuningPanel& t) {
    app.dialog = Dialog::None;
    SettingsUi::close(t);
    if (app.workspace == Workspace::Desktop && t.desktopDraftActive_) t.saveDesktopDraft(true, true);
    else t.liveRequested_ = true;
}
void StudioUi::saveLook(TuningPanel& t) {
    try {
        if (t.activeCharacter_.empty()) {
            saveRenderSettings(t.settingsFile_, *t.frame_.settings);
            t.status_ = "Saved rendering settings";
        } else {
            t.characterRequest_ = CharacterRequest{CharacterAction::Save, t.activeCharacter_, {}, {}};
        }
        lookSaved(*t.frame_.settings);
    } catch (const std::exception& error) {
        t.status_ = error.what();
    }
}
void StudioUi::reloadLook(TuningPanel& t) {
    const auto before = *t.frame_.settings;
    if (t.activeCharacter_.empty()) t.reload(*t.frame_.settings);
    else t.characterRenderReload_ = true;
    app.reloadedFrom = before;
}
void StudioUi::openCharacter(TuningPanel& t, const std::string& id) {
    if (id != t.activeCharacter_) t.characterRequest_ = CharacterRequest{CharacterAction::Open, id, {}, {}};
}
void StudioUi::openSaveAs(TuningPanel& t) {
    t.characterNameDraft_.fill('\0');
    t.characterPromptDraft_.fill('\0');
    t.characterCreateError_.clear();
    ensurePersonality(t); // The new character starts with the personality on screen.
    std::copy(t.systemPromptDraft_.begin(), t.systemPromptDraft_.end(), t.characterPromptDraft_.begin());
    app.dialog = Dialog::SaveAs;
}
void StudioUi::resetLayout(TuningPanel& t) {
    t.visible_ = t.playbackVisible_ = true;
    app.reframe = true;
    toast("Layout reset");
}
void StudioUi::openFolder(TuningPanel& t) {
    if (!t.voiceDirectory_.empty()) openWithWindows(t.voiceDirectory_.c_str());
}
void StudioUi::saveVoice(TuningPanel& t) {
    if (!t.frame_.voice) return;
    try {
        t.frame_.voice->save();
    } catch (const std::exception& error) {
        t.status_ = error.what();
    }
}
// Read by the settings and by Talk, which never show it at the same time.
float StudioUi::microphoneLevel(TuningPanel& t, bool& live) {
    auto& w = t.settingsWindow_;
    const double now = ui::now();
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
    w.level = std::max(0.0f, w.level - ui::dt() * (live ? 1.6f : 6.0f));
    return w.level;
}
std::string StudioUi::characterName(const TuningPanel& t) {
    const auto active = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
    return active != t.characters_.end() ? active->name : default_character::name;
}
int StudioUi::characterNumber(TuningPanel& t) {
    const auto active = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
    return active != t.characters_.end() ? static_cast<int>(active - t.characters_.begin()) : 0;
}
std::filesystem::path StudioUi::characterPicture(const TuningPanel& t) {
    const auto active = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
    return active != t.characters_.end() ? active->headshot : std::filesystem::path{};
}
std::string StudioUi::binding(const TuningPanel& t, StudioAction action) {
    return shortcutName(t.desktopPresentation_.studio[static_cast<std::size_t>(action)]);
}
bool StudioUi::shortcutRow(TuningPanel& t, Column& c, int id, const RowText& text, Shortcut& binding,
                           std::span<const Shortcut> conflicts, bool optional) {
    const bool recording = t.recordingId_ == id;
    const std::string chord = binding.key == GLFW_KEY_UNKNOWN ? "" : TuningPanel::bindingText(binding);
    const float width = ui::shortcutWidth(chord, recording);
    const bool clearable = optional && !chord.empty() && !recording;
    const Rect box = rowBox(c, text, width + (clearable ? 32.0f : 0.0f), 36);
    bool cleared = false;
    const bool clicked = ui::shortcutButton(c.key(text.key.empty() ? text.label : text.key), box.r(), box.cy() - 18, chord, recording,
                                            clearable, &cleared, text.label);
    bool changed = t.recordShortcut(id, std::string(text.label).c_str(), binding, conflicts, optional, clicked);
    if (cleared) {
        binding = {};
        changed = true;
    }
    return changed;
}
void StudioUi::ensurePersonality(TuningPanel& t) {
    if (t.systemPromptFile_.empty()) {
        t.personalityLoadedFor_.clear();
        return;
    }
    if (t.personalityLoadedFor_ != t.systemPromptFile_) {
        t.loadSystemPromptDraft();
        t.personalityLoadedFor_ = t.systemPromptFile_;
    }
}
void StudioUi::savePersonality(TuningPanel& t) {
    constexpr const char* saved = "Personality saved. It takes effect on the next chat turn.";
    try {
        t.saveSystemPromptDraft();
        // The file is now what the draft says, so remember it as the unedited copy.
        t.systemPromptOriginal_ = std::string(t.systemPromptDraft_.data());
        t.systemPromptError_.clear();
        t.status_ = saved;
    } catch (const std::exception& error) {
        t.status_ = error.what();
    }
    if (t.status_ != saved) t.systemPromptError_ = t.status_;
}
bool StudioUi::personalityEdited(const TuningPanel& t) {
    return std::string_view(t.systemPromptDraft_.data()) != t.systemPromptOriginal_.value_or(std::string{});
}

// ----- Camera ------------------------------------------------------------------------------------
void StudioUi::aim(TuningPanel& t) {
    static constexpr View views[]{{0.12f, 0.03f, 0.78f, 0.7f}, {0.28f, 0.03f, 0.62f, 0.77f}, {0.35f, 0.06f, 1.52f, 0.51f}, {-0.1f, 0.02f, 0.42f, 0.85f}};
    // How much of the window the panels cover: left, right, bottom.
    static constexpr std::array<float, 3> covers[]{{0, 404, 84}, {64, 404, 0}, {312, 404, 150}, {0, 484, 0}};
    const auto [w, h] = ui::screen();
    const std::array<float, 5> now{static_cast<float>(app.workspace), t.visible_ ? 1.0f : 0.0f, t.settingsWindow_.open ? 1.0f : 0.0f, w, h};
    static std::array<float, 5> before{};
    if (now == before && !app.reframe) return;
    before = now;
    app.reframe = false;
    const bool instant = std::exchange(app.reframeInstant, false);
    if (app.workspace == Workspace::Desktop) {
        constexpr float distance = 1.3f;
        // Her feet stand on the taskbar.
        stage.aim({0.15f, 0.02f, distance, 0.5f, -404 / w + 0.3f * (1 - 404 / w), -1 + 1 / distance + 2 * 76.0f / h}, instant);
        return;
    }
    View view = views[static_cast<int>(app.workspace)];
    const auto cover = t.visible_ && !t.settingsWindow_.open ? covers[static_cast<int>(app.workspace)] : std::array<float, 3>{};
    // Wide and short windows leave her less room beside the panels.
    view.distance *= std::max(1.0f, 0.62f / ((w - cover[0] - cover[1]) / h));
    view.x = (cover[0] - cover[1]) / w;
    view.y = (cover[2] - 40) / h;
    stage.aim(view, instant);
}

// ----- Keys --------------------------------------------------------------------------------------
void StudioUi::keys(TuningPanel& t) {
    app.covered = app.dialog != Dialog::None || t.settingsWindow_.open || ui::anyPopover() || ui::typingNumber() || t.editingShortcut_;
    if (t.editingShortcut_) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ui::typingNumber()) {
        if (ui::anyPopover()) ui::returnFocus(ui::closePopover());
        else if (app.dialog != Dialog::None) app.dialog = Dialog::None;
        else if (t.settingsWindow_.open && t.settingsWindow_.search[0]) t.settingsWindow_.search.fill('\0');
        else if (t.settingsWindow_.open) SettingsUi::close(t);
    }
    // With nothing open and no field in use, Space and Tab belong to playback, not to the control clicked last.
    const auto& g = *ImGui::GetCurrentContext();
    if (!app.covered && !g.NavCursorVisible && !ImGui::IsAnyItemActive() && !ImGui::GetIO().WantTextInput && g.NavWindow) ImGui::SetWindowFocus(nullptr);
    const auto taken = [&](Shortcut chord) {
        return std::ranges::any_of(t.desktopPresentation_.studio, [&](Shortcut other) { return sameShortcut(chord, other); });
    };
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_K) && !taken({GLFW_KEY_K, GLFW_MOD_CONTROL}))
        app.dialog = app.dialog == Dialog::Palette ? Dialog::None : Dialog::Palette;
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Comma) && !taken({GLFW_KEY_COMMA, GLFW_MOD_CONTROL})) {
        if (t.settingsWindow_.open) SettingsUi::close(t);
        else {
            app.dialog = Dialog::None;
            SettingsUi::open(t);
            app.focusSearch = true; // Opened from the keyboard, so it starts there.
        }
    }
}

// ----- Top bar -----------------------------------------------------------------------------------
void StudioUi::restartToUpdate(TuningPanel& t) {
    SettingsUi::close(t);
    if (lookChanged(*t.frame_.settings) && app.dialog != Dialog::Update) {
        app.dialog = Dialog::Update; // Asks first, like quitting does.
        return;
    }
    app.dialog = Dialog::None;
    app.updates.restart();
}
void StudioUi::topBar(TuningPanel& t) {
    using namespace ui;
    const auto [W, H] = screen();
    windowBorder();
    WindowFrame::Layout chrome;
    const auto pixels = pixelsOf;

    // Her name and the main menu.
    const std::string name = characterName(t);
    const bool changed = lookChanged(*t.frame_.settings);
    const float nameWidth = std::min(128.0f, std::ceil(textWidth(name, medium13)));
    const float personWidth = 6 + 24 + 10 + nameWidth + (changed ? 16 : 0) + 10 + 16 + 8;
    float middleWidth = 24 + 8;
    std::array<float, 5> widths{};
    for (std::size_t i = 0; i < widths.size(); ++i) middleWidth += widths[i] = textWidth(workspaceNames[i], medium13) + 32;
    {
        const float before = 16 + 36 + 4 + personWidth;
        // Only there once an update is downloaded. Without room for its text it shows its picture alone.
        constexpr std::string_view updateLabel = "Restart to update";
        const auto update = app.updates.status();
        static bool restarting = false;
        if (std::exchange(restarting, update.restarting) && update.stage == Updates::Stage::Failed) toast("The update was damaged, so it has to be downloaded again.", Notice::Warn);
        const Shown updateShown = presence(id(0u, "update button"), update.stage == Updates::Stage::Ready, 0.2f);
        const float updateAmount = updateShown.draw ? std::clamp(updateShown.amount, 0.0f, 1.0f) : 0;
        const float updateText = std::ceil(buttonWidth(updateLabel, false, 14));
        const bool updateWhole = before + 8 + updateText + 12 + 44 <= (W - middleWidth) * 0.5f; // 44: the round corners up to the next part.
        const Rect updateBox{before + 8, 12, updateWhole ? updateText : 36, 36};
        const Rect box{0, 0, before + (8 + updateBox.w) * updateAmount + 12, 60}; // The bar grows and shrinks with it.
        auto* list = beginLayer("##bar left", box);
        notch(list, box, ImDrawFlags_RoundCornersBottomRight, false, true);
        cornerOutside(list, 9.5f, 60, 22, 0, theme.bg);

        const Rect logo{16, 12, 36, 36};
        const Id menu = id("Menu");
        const Hit h = hit(menu, logo, "Menu");
        {
            const Group press(list);
            const float back = tween(id(menu, "h"), h.hovered ? 1.0f : 0.0f, 0.18f, cssEase);
            fill(list, logo, theme.controlRest.fade(back), 12);
            icon(list, Icon::Logo, logo.cx(), logo.cy(), 24, theme.a);
            press.end(pressScale(menu, h.held), {logo.cx(), logo.cy()}, {}, 1);
            if (h.focused) focusRing(logo, 12);
        }
        anchorPopover(menu, logo);
        if (h.clicked) {
            if (popoverOpen(menu)) closePopover();
            else {
                TuningPanel* p = &t;
                openMenu(menu, logo, 270, {
                    {"Save look", Icon::Save, "", -1, false, !changed, 0, [p] { saveLook(*p); }},
                    {"Save as new character...", Icon::Copy, "", -1, false, false, 0, [p] { openSaveAs(*p); }},
                    {"Reload the saved look", Icon::RotateCcw, binding(t, StudioAction::Reload), -1, false, !changed, 0, [p] { reloadLook(*p); }},
                    MenuItem::line(),
                    {"Panels", Icon::PanelRight, binding(t, StudioAction::Panels), t.visible_, false, false, 0, [p] { p->toggle(); }},
                    {"Performance overlay", Icon::Gauge, binding(t, StudioAction::Performance), t.performanceOverlayVisible_, false, false, 0, [p] { p->togglePerformanceOverlay(); }},
                    {"Timeline", Icon::SquareStack, binding(t, StudioAction::Timeline), t.playbackVisible_, false, false, 0, [p] { p->togglePlayback(); }},
                    {"Reset layout", Icon::LayoutDashboard, "", -1, false, false, 0, [p] { resetLayout(*p); }},
                    MenuItem::line(),
                    {"Settings", Icon::Settings, "Ctrl+,", -1, false, false, 0, [p] { SettingsUi::open(*p); }},
                    {"Open voice chat folder", Icon::FolderOpen, "", -1, false, false, 0, [p] { openFolder(*p); }},
                    {"Quit", Icon::Power, "", -1, false, false, 0, [] { app.dialog = Dialog::Quit; }},
                });
            }
        }

        const Rect person{56, 12, personWidth, 36};
        const Id people = id("Characters");
        const Hit ph = hit(people, person, "Characters");
        {
            const Group press(list);
            fill(list, person, theme.controlRest.fade(tween(id(people, "h"), ph.hovered ? 1.0f : 0.0f, 0.18f, cssEase)), 12);
            portrait(list, person.x + 6, person.y + 6, 24, name, characterNumber(t), characterPicture(t));
            textIn(list, {person.x + 40, person.y, nameWidth + 1, 36}, name, medium13, theme.fg);
            if (changed) circle(list, person.x + 40 + nameWidth + 13, person.cy(), 3, theme.a);
            icon(list, Icon::ChevronDown, person.r() - 16, person.cy(), 16, theme.dim);
            press.end(pressScale(people, ph.held), {person.cx(), person.cy()}, {}, 1);
            if (ph.focused) focusRing(person, 12);
        }
        anchorPopover(people, person);
        if (ph.clicked) {
            if (popoverOpen(people)) closePopover();
            else {
                TuningPanel* p = &t;
                std::vector<MenuItem> items;
                for (int number = 0; const auto& entry : t.characters_)
                    items.push_back({entry.name, Icon::None, "", entry.id == t.activeCharacter_, false, false, ++number, [p, id = entry.id] { openCharacter(*p, id); }, entry.headshot});
                if (!items.empty()) items.push_back(MenuItem::line());
                items.push_back({"Save as new character...", Icon::Copy, "", -1, false, false, 0, [p] { openSaveAs(*p); }});
                openMenu(people, person, 250, std::move(items));
            }
        }
        chrome.controls = {pixels(logo), pixels(person)};
        if (updateAmount > 0) {
            const bool can = !update.restarting && !updateShown.leaving;
            const Group group(list, true);
            if (updateWhole ? button(id(updateLabel), updateBox, updateLabel, Tone::Quiet, Icon::None, can)
                            : iconButton(id(updateLabel), updateBox.x, updateBox.y, Icon::RotateCcw, updateLabel, {.enabled = can, .accent = true}))
                restartToUpdate(t);
            group.end(1, {}, {}, updateAmount);
            chrome.controls.push_back(pixels(updateBox));
        }
        endLayer();
    }

    // Workspaces.
    {
        const Rect box{(W - middleWidth) * 0.5f, 0, middleWidth, 60};
        auto* list = beginLayer("##bar middle", box);
        notch(list, box, ImDrawFlags_RoundCornersBottom, true, true);
        std::array<float, 5> at{};
        float x = box.x + 12;
        for (std::size_t i = 0; i < at.size(); ++i) {
            at[i] = x;
            x += widths[i] + 2;
        }
        const auto now = static_cast<std::size_t>(app.workspace);
        const Rect pill{spring(id("pill x"), at[now]), 12, spring(id("pill w"), widths[now]), 36};
        fill(list, pill, theme.fg, 12);
        for (std::size_t i = 0; i < at.size(); ++i) {
            const Rect tab{at[i], 12, widths[i], 36};
            const Id key = id(workspaceNames[i]);
            const Hit h = hit(key, tab, workspaceNames[i]);
            const Color rest = lerp(theme.dim, theme.fg, tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.2f, swift));
            textIn(list, tab, workspaceNames[i], medium13, lerp(rest, theme.bg, tween(id(key, "on"), i == now ? 1.0f : 0.0f, 0.2f, swift)), Align::Center);
            if (h.focused) focusRing(tab, 12);
            if (h.clicked) go(t, static_cast<Workspace>(i));
            chrome.controls.push_back(pixels(tab));
        }
        endLayer();
    }

    // Search, settings, Live and the window's own buttons.
    {
        static float liveHover = 0;
        const float split = splitWidth("Go Live"), grown = 4 * liveHover; // It widens under the pointer.
        const float width = 14 + 36 + 4 + 36 + 4 + 8 + grown + split + 8 + 4 + 36 + 4 + 36 + 4 + 36 + 14;
        const Rect box{W - width, 0, width, 60};
        auto* list = beginLayer("##bar right", box);
        notch(list, box, ImDrawFlags_RoundCornersBottomLeft, true, false);
        cornerOutside(list, W - 9.5f - 22, 60, 22, 1, theme.bg);
        float x = box.x + 14;
        if (iconButton(id("Search everything"), x, 12, Icon::Search, "Search everything")) app.dialog = Dialog::Palette;
        chrome.controls.push_back(pixels({x, 12, 36, 36}));
        x += 40;
        if (iconButton(id("Settings"), x, 12, Icon::Settings, "Settings", {.active = t.settingsWindow_.open})) SettingsUi::open(t);
        chrome.controls.push_back(pixels({x, 12, 36, 36}));
        x += 40 + 8 + grown;
        if (splitButton(id("Go Live"), {x, 12, split, 36}, "Go Live")) goLive(t);
        liveHover = motionNow(id(id("Go Live"), "h"));
        chrome.controls.push_back(pixels({x, 12, split, 36}));
        x += split + 12;

        windowButtons(t.window_, t.windowFrame_, list, x, chrome);
        endLayer();
    }
    chrome.height = static_cast<int>(60 * scale());
    chrome.covered = app.dialog != Dialog::None || t.settingsWindow_.open || anyPopover();
    if (t.windowFrame_) t.windowFrame_->setLayout(std::move(chrome));
}

// ----- What she's thinking, over her head -----------------------------------------------------------
void StudioUi::bubble(TuningPanel& t) {
    using namespace ui;
    static std::string shown;
    static double changedAt = 0;
    const bool open = !app.thought.empty() && app.workspace != Workspace::Desktop;
    const Id key = id(0u, "bubble");
    if (open && shown != app.thought) {
        shown = app.thought;
        changedAt = now();
    }
    const Shown state = presence(key, open, 0.2f, 380, 22);
    if (!state.draw) return;
    const Type type{Face::Serif, 18, 22.5f};
    const float width = std::ceil(textWidth(shown, type)) + 16 + 26 + 12 + 20;
    const Figure her = stage.figure();
    const float x = her.head.x - std::min(150.0f, her.size * 0.16f), y = std::max(126.0f, her.head.y - 34);
    const Rect pill{x - width, y - 42.5f, width, 42.5f};
    auto* list = beginLayer("##bubble", pill.grow(40), false);
    // The small dots come first, then the bubble. All three pop on their own.
    const auto pop = [&](const Rect& r, int order, auto&& draw) {
        const float since = static_cast<float>(now() - app.bubbleAt) - 0.1f * static_cast<float>(order);
        const float amount = state.leaving ? 1.0f : spring(id(key, order), since >= 0 || still ? 1.0f : 0.0f, 380, 22, 0);
        const Group group(list, true);
        draw();
        group.end(0.4f + 0.6f * amount, {r.cx(), r.cy()}, {}, std::clamp(amount, 0.0f, 1.0f) * (state.leaving ? state.amount : 1));
    };
    if (!state.leaving && !std::exchange(app.bubbleShown, true)) {
        app.bubbleAt = now();
        for (int i = 0; i < 3; ++i) resetMotion(id(key, i));
    }
    if (state.leaving) app.bubbleShown = false;
    const Color white{1, 1, 1, 1};
    pop({x + 18, y + 10, 10, 10}, 0, [&] { circle(list, x + 23, y + 15, 5, white); });
    pop({x - 8, y - 8, 20, 20}, 1, [&] { circle(list, x + 2, y + 2, 10, white); });
    pop(pill, 2, [&] {
        shadow(list, pill, 14, 36, -10, {60 / 255.0f, 10 / 255.0f, 40 / 255.0f, 0.5f}, 21.25f);
        fill(list, pill, white, 21.25f);
        for (int i = 0; i < 3; ++i) {
            const float turn = still ? 0 : std::fmod(static_cast<float>(now() - app.bubbleAt) - 0.14f * static_cast<float>(i) + 12, 1.2f) / 0.7f;
            const float lift = turn >= 1 ? 0 : turn < 0.5f ? bezier(turn * 2, 0, 0, 0.58f, 1) : 1 - bezier(turn * 2 - 1, 0, 0, 0.58f, 1);
            circle(list, pill.x + 19 + 10 * static_cast<float>(i), pill.cy() - 4 * lift, 3, theme.a);
        }
        const float arrive = still ? 1 : ease(std::min(1.0f, static_cast<float>(now() - changedAt) / 0.3f));
        textIn(list, {pill.x + 54, pill.y + 8 * (1 - arrive), pill.w, pill.h}, shown, type, Color{0, 0, 0, arrive});
    });
    endLayer();
    (void)t;
}

// ----- Performance -------------------------------------------------------------------------------
void StudioUi::performance(TuningPanel& t) {
    using namespace ui;
    const Shown state = presence(id(0u, "performance"), t.performanceOverlayVisible_, 0.3f, 500, 25);
    if (!state.draw) return;
    static float fps = 60;
    static double next = 0;
    if (now() >= next) {
        fps = stage.fps();
        next = now() + 0.3;
    }
    const std::array<std::array<std::string, 2>, 4> rows{{{"Frame rate", number("%.0f fps", fps)}, {"Frame time", number("%.1f ms", 1000 / fps)},
        {"GPU memory", t.gpuMemoryLine()}, {"Triangles", [&] {
            auto text = std::to_string(t.frame_.avatar->triangleCount());
            for (int i = static_cast<int>(text.size()) - 3; i > 0; i -= 3) text.insert(static_cast<std::size_t>(i), ",");
            return text;
        }()}}};
    const Type value{Face::Regular, 12, 16, 0, true};
    float names = 0, values = 0;
    for (const auto& [name, text] : rows) {
        names = std::max(names, textWidth(name, value));
        values = std::max(values, textWidth(text, value));
    }
    const float goal = t.visible_ && app.workspace == Workspace::Motion ? 326.0f : t.visible_ && app.workspace == Workspace::Look ? 96.0f : 32.0f;
    const float x = tween(id(0u, "performance x"), goal, 0.3f, {0.25f, 0.1f, 0.35f, 1});
    const Rect box{x, 82, 32 + names + 20 + values, 24 + 4 * 16 + 3 * 4};
    auto* list = beginLayer("##performance", box, false);
    const Group group(list, true);
    fill(list, box, rgb(0x120a0e, 0.8f), 16);
    float y = box.y + 12;
    for (const auto& [name, text] : rows) {
        ui::text(list, box.x + 16, y, name, value, {1, 1, 1, 0.6f});
        textIn(list, {box.x + 16, y, box.w - 32, 16}, text, value, {1, 1, 1, 1}, Align::Right);
        y += 20;
    }
    group.end(1, {}, {0, -10 * (1 - state.amount)}, std::clamp(state.amount, 0.0f, 1.0f));
    endLayer();
}

// ----- Messages ----------------------------------------------------------------------------------
namespace {
void drawToast(const Toast& shown, bool open, float t, float gone) {
    using namespace ui;
    const std::string undo = shown.undo ? shown.notice == Notice::Warn ? "Turn on" : "Undo" : "";
    const float mark = shown.notice == Notice::Plain ? 0.0f : 26.0f;
    const float undoWidth = undo.empty() ? 0 : textWidth(undo, medium13) + 20;
    const float width = std::min(32 + mark + std::ceil(textWidth(shown.text, medium13)) + (undo.empty() ? 0 : 10 + 4 + undoWidth - 8), screen().x - 80);
    const Rect box{(screen().x - width) * 0.5f, 76, width, 44};
    auto* list = beginLayer(open ? "##toast" : "##toast leaving", box, !undo.empty() && open);
    const Group group(list, true);
    shadow(list, box, 20, 50, -12, {0, 0, 0, 0.7f}, 16);
    fill(list, box, theme.menu, 16);
    ring(list, box, theme.line, 16);
    if (mark > 0) icon(list, shown.notice == Notice::Good ? Icon::CircleCheck : Icon::TriangleAlert, box.x + 24, box.cy(), 16, shown.notice == Notice::Good ? good : warn);
    textIn(list, {box.x + 16 + mark, box.y, box.w - 32 - mark - (undo.empty() ? 0 : undoWidth), 44}, shown.text, medium13, theme.fg);
    if (!undo.empty()) {
        const Rect r{box.r() - 8 - undoWidth, box.y + 8.25f, undoWidth, 27.5f};
        const Id key = id(undo);
        const Hit h = hit(key, r, undo, open);
        fill(list, r, theme.controlRest.fade(tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.18f, cssEase)), 8);
        textIn(list, r, undo, medium13, theme.a, Align::Center);
        if (h.clicked) {
            const auto run = shown.undo;
            app.toast.until = 0;
            run();
        }
    }
    group.end((0.92f + 0.08f * t) * (1 - 0.08f * gone), {box.cx(), box.cy()}, {0, -24 * (1 - t)}, std::clamp(t, 0.0f, 1.0f) * (1 - gone));
    endLayer();
}
} // namespace

void StudioUi::toasts() {
    using namespace ui;
    static Toast shown, leaving; // A new message takes the old one's place while that one fades.
    static double leftAt = 0;
    static float leftFrom = 1;
    const Id in = id(0u, "toast in");
    const bool open = !app.toast.text.empty() && now() < app.toast.until;
    if (!shown.text.empty() && (!open || shown.id != app.toast.id)) {
        leaving = std::exchange(shown, {});
        leftAt = now();
        leftFrom = motionNow(in);
    }
    if (open && shown.text.empty()) {
        shown = app.toast;
        resetMotion(in);
    }
    if (!leaving.text.empty()) {
        const float along = still ? 1 : static_cast<float>(now() - leftAt) / 0.15f;
        if (along >= 1) leaving = {};
        else drawToast(leaving, false, leftFrom, bezier(along, 0, 0, 0.58f, 1));
    }
    if (!shown.text.empty()) drawToast(Toast(shown), true, spring(in, 1, 420, 34, 0), 0);
}

// ----- While she loads -----------------------------------------------------------------------------
namespace {
constexpr float markSize = 128;
// The height of the little waves on the filling, 8 pixels high and 64 long, as the website draws them.
float wave(float x) {
    x = std::fmod(x, 64.0f);
    if (x < 0) x += 64;
    if (x > 32) x = 64 - x;
    float low = 0, high = 1;
    for (int i = 0; i < 12; ++i) {
        const float t = (low + high) * 0.5f;
        (48 * t * (1 - t) + 32 * t * t * t < x ? low : high) = t;
    }
    return 8 * (1 - low) * (1 - low) * (1 + 2 * low);
}
// A CSS animation: each stretch between two marks eases in and out.
struct Mark { float at, value; };
float keyframes(double time, double length, std::initializer_list<Mark> marks) {
    const float along = static_cast<float>(std::fmod(time, length) / length);
    const Mark* before = marks.begin();
    for (const Mark& mark : marks) {
        if (mark.at > along) return before->value + (mark.value - before->value) * ui::bezier((along - before->at) / (mark.at - before->at), 0.42f, 0, 0.58f, 1);
        before = &mark;
    }
    return before->value;
}
} // namespace

// The website's opening: her logo fills up while she loads, then the studio opens from the middle.
bool StudioUi::loader(TuningPanel&, bool ready, float progress) {
    using namespace ui;
    static double startedAt = now(), readyAt = -1;
    static float filled = 0;
    if (app.opened) return false;
    if (still && ready) {
        app.opened = true;
        return false;
    }
    if (!ready) readyAt = -1;
    else if (readyAt < 0) readyAt = now();
    const double since = ready ? now() - readyAt : 0, time = now() - startedAt;
    const auto [w, h] = screen();
    constexpr double fullFor = 0.8; // Long enough to see it filled.
    if (since >= fullFor) app.uncovered = true;
    auto* list = beginLayer("##loader", {0, 0, w, h}, !app.uncovered);
    if (app.uncovered) {
        const float open = bezier(std::min(1.0f, static_cast<float>(since - fullFor)), 0.76f, 0, 0.24f, 1);
        const Rect hole{w * 0.5f * (1 - open), h * 0.5f * (1 - open), w * open, h * open};
        const float round = std::min({72 * (1 - open), hole.w * 0.5f, hole.h * 0.5f});
        for (const Rect& side : {Rect{0, 0, w, hole.y}, Rect{0, hole.b(), w, h - hole.b()}, Rect{0, hole.y, hole.x, hole.h}, Rect{hole.r(), hole.y, w - hole.r(), hole.h}})
            if (side.w > 0 && side.h > 0) list->AddRectFilled(side.min(), side.max(), theme.bg.u32());
        if (round > 0.1f) {
            cornerOutside(list, hole.x, hole.y, round, 0, theme.bg);
            cornerOutside(list, hole.r() - round, hole.y, round, 1, theme.bg);
            cornerOutside(list, hole.r() - round, hole.b() - round, round, 2, theme.bg);
            cornerOutside(list, hole.x, hole.b() - round, round, 3, theme.bg);
        }
        endLayer();
        if (open >= 1) app.opened = true;
        return !app.opened;
    }
    filled += (progress - filled) * (1 - std::exp(-dt() * 9));
    list->AddRectFilled({0, 0}, {w, h}, theme.bg.u32());
    const float leave = bezier(std::clamp(static_cast<float>(since - 0.45) / 0.3f, 0.0f, 1.0f), 0.42f, 0, 1, 1);
    const Group all(list, leave > 0);
    constexpr float height = markSize + 28 + 30 + 12 + 20;
    const float top = (h - height) * 0.5f, left = (w - markSize) * 0.5f;
    const ImVec2 mark{left, top + keyframes(time, 2.4, {{0, 0}, {0.5f, -8}, {1, 0}})};
    const auto outline = markOutline(mark, markSize);
    list->AddConcavePolyFilled(outline.data(), static_cast<int>(outline.size()), IM_COL32(0x2a, 0x21, 0x27, 255));
    const float level = mark.y + markSize * (1 - 1.06f * filled), shift = static_cast<float>(std::fmod(time, 1.1) / 1.1) * 64;
    fillBelow(list, outline, [&](float x) { return level - 7 + wave(x - left + shift); }, theme.a);
    { // Her eyes look left and right, and blink.
        const float x = keyframes(time, 5, {{0, 0}, {0.22f, 0}, {0.28f, -7}, {0.46f, -7}, {0.52f, 7}, {0.72f, 7}, {0.78f, 0}, {1, 0}});
        const float y = keyframes(time, 5, {{0, 0}, {0.22f, 0}, {0.28f, -2}, {0.72f, -2}, {0.78f, 0}, {1, 0}});
        const float open = keyframes(time, 2.6, {{0, 1}, {0.9f, 1}, {0.95f, 0.1f}, {1, 1}});
        const float eyeW = markSize * 0.104f, eyeH = markSize * 0.25f;
        for (const float at : {0.317f, 0.579f}) {
            const Group blink(list);
            const Rect eye{mark.x + markSize * at + x, mark.y + markSize * 0.358f + y, eyeW, eyeH};
            list->AddRectFilled(eye.min(), eye.max(), IM_COL32_WHITE, eyeW * 0.5f);
            for (int i = blink.first; i < list->VtxBuffer.Size; ++i) list->VtxBuffer[i].pos.y = eye.cy() + (list->VtxBuffer[i].pos.y - eye.cy()) * open;
        }
    }
    textIn(list, {0, top + markSize + 28, w, 30}, "Waking her up", {Face::Serif, 30, 30}, theme.fg, Align::Center);
    textIn(list, {0, top + height - 20, w, 20}, std::to_string(static_cast<int>(std::lround(progress * 100))) + "%", {Face::Medium, 14, 20, 0, true}, theme.dim, Align::Center);
    all.end(1 - 0.1f * leave, {w * 0.5f, h * 0.5f}, {}, 1 - leave);
    endLayer();
    return true;
}

// ----- One frame ---------------------------------------------------------------------------------
void StudioUi::frame(TuningPanel& t) {
    if (ui::still || app.opened) app.uncovered = true;
    if (!app.started) {
        app.started = true;
        app.startedAt = ui::now();
        if (app.savedLook.empty()) lookSaved(*t.frame_.settings);
    }
    if (!t.status_.empty()) {
        const std::string_view text = t.status_;
        const auto has = [&](std::string_view part) { return text.find(part) != std::string_view::npos; };
        const Notice notice = text.starts_with("Saved") || text.starts_with("Applied") || text.starts_with("Personality saved") ? Notice::Good
            : has("Could not") || has("can't") || has("already in use") || has("rror") || has("ailed") || has("Use a function key") ? Notice::Warn
                                                                                                                                 : Notice::Plain;
        std::function<void()> undo;
        if (app.reloadedFrom && text.starts_with("Reloaded")) {
            undo = [settings = *std::exchange(app.reloadedFrom, std::nullopt), &t] { *t.frame_.settings = settings; };
        }
        toast(std::string(text), notice, std::move(undo));
        t.status_.clear();
    }
    if (FirstStartUi::active()) {
        FirstStartUi::frame(t);
        ui::drawPopovers();
        toasts();
        ui::drawTips();
        loader(t, app.loading < 0, app.loading < 0 ? 1 : app.loading);
        return;
    }
    keys(t);
    aim(t);
    bubble(t);
    cornerPreview(t);
    topBar(t);
    const bool ready = t.visible_ && app.uncovered; // The panels come in while the studio opens.
    talk(t, ready && app.workspace == Workspace::Talk);
    composer(t, app.uncovered && app.workspace == Workspace::Talk);
    look(t, ready && app.workspace == Workspace::Look);
    motion(t, ready && app.workspace == Workspace::Motion);
    character(t, ready && app.workspace == Workspace::Character);
    desktop(t, ready && app.workspace == Workspace::Desktop);
    performance(t);
    SettingsUi::draw(t);
    dialogs(t);
    ui::drawPopovers();
    toasts();
    ui::drawTips();
    loader(t, app.loading < 0, app.loading < 0 ? 1 : app.loading);
    t.saveViewOptions();
}

} // namespace waifu
