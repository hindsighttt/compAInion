// The Add character window: her model, and what else is known about her.

#include "new_character.hpp"
#include "capture.hpp"
#include "modal.hpp"

#include "files.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#else
#include "mac/system.hpp"
#endif

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>
#include <vector>

namespace studio {

std::optional<std::filesystem::path> chooseModel() {
#ifdef __APPLE__
    return waifu::mac::chooseFile("Choose her model", {"glb", "gltf", "vrm"});
#else
    wchar_t file[4096]{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = GetActiveWindow();
    dialog.lpstrFilter = L"3D models (GLB, glTF, VRM)\0*.glb;*.gltf;*.vrm\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = static_cast<DWORD>(std::size(file));
    dialog.lpstrTitle = L"Choose her model";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&dialog)) return std::nullopt;
    return file;
#endif
}

// A sheet with an arrow, as Lucide's file-up. Only used here, so it isn't in the icon font.
void fileIcon(ImDrawList* list, float cx, float cy, Color color) {
    const auto line = [&](std::initializer_list<ImVec2> points, ImDrawFlags flags = 0) {
        for (const ImVec2 p : points) list->PathLineTo({cx - 12 + p.x, cy - 12 + p.y});
        list->PathStroke(color.u32(), 2.0f, flags);
    };
    line({{14.5f, 2}, {6, 2}, {4.6f, 2.6f}, {4, 4}, {4, 20}, {4.6f, 21.4f}, {6, 22}, {18, 22}, {19.4f, 21.4f}, {20, 20}, {20, 7.5f}, {14.5f, 2}}, ImDrawFlags_Closed);
    line({{14, 2.5f}, {14, 8}, {19.5f, 8}});
    line({{12, 12}, {12, 18}});
    line({{9, 15}, {12, 12}, {15, 15}});
}

void dashedEdge(ImDrawList* list, const Rect& box, Color color) {
    std::vector<ImVec2> around;
    const auto corner = [&](float cx, float cy, float from) {
        for (int i = 0; i <= 12; ++i) {
            const float a = from + IM_PI * 0.5f * static_cast<float>(i) / 12;
            around.push_back({cx + 21.25f * std::cos(a), cy + 21.25f * std::sin(a)});
        }
    };
    corner(box.x + 22, box.y + 22, IM_PI);
    corner(box.r() - 22, box.y + 22, IM_PI * 1.5f);
    corner(box.r() - 22, box.b() - 22, 0);
    corner(box.x + 22, box.b() - 22, IM_PI * 0.5f);
    around.push_back(around.front());
    bool on = true;
    float left = 5;
    ImVec2 at = around.front();
    list->PathLineTo(at);
    for (std::size_t i = 1; i < around.size();) {
        const ImVec2 to = around[i];
        const float length = std::hypot(to.x - at.x, to.y - at.y);
        if (length <= left) {
            left -= length;
            at = to;
            ++i;
            if (on) list->PathLineTo(at);
            continue;
        }
        at = {at.x + (to.x - at.x) * left / length, at.y + (to.y - at.y) * left / length};
        list->PathLineTo(at);
        if (on) list->PathStroke(color.u32(), 1.5f);
        on = !on;
        left = on ? 5.0f : 4.0f;
    }
    list->PathClear();
}

} // namespace studio

namespace waifu {

using namespace studio;

namespace {

struct Draft {
    std::filesystem::path model; // Empty until one is chosen.
    ModelFacts facts;
    std::string modelError;
    std::array<char, 81> name{};
    std::array<char, 65> voice{};
    std::array<char, personalityByteLimit + 1> personality{};
    float speed = 1;
    bool voiceLeft = false; // The field was left, so a wrong ID is pointed out.
    bool focusVoice = false;
    int adding = -1; // Frames since the button was pressed. It first says so, since opening a model takes a moment.
} draft;

void take(TuningPanel& t, const std::filesystem::path& file) {
    draft.modelError.clear();
    if (!isModelFile(file)) {
        draft.modelError = utf8(file.filename()) + wrongModel;
        return;
    }
    try {
        draft.facts = readModelFacts(file);
        draft.model = file;
        t.reportCharacterCreateError({});
    } catch (const std::exception& error) {
        draft.modelError = error.what();
    }
}

std::string sizeText(std::uintmax_t bytes) {
    const double megabytes = static_cast<double>(bytes) / (1024 * 1024);
    return ui::number(megabytes < 10 ? "%.1f MB" : "%.0f MB", std::max(megabytes, 0.1));
}

} // namespace

void StudioUi::openAdd(TuningPanel& t) {
    draft = {};
    t.characterCreateError_.clear();
    app.dialog = Dialog::AddCharacter;
}

bool StudioUi::takeModel(TuningPanel& t, const std::filesystem::path& file) {
    if (app.dialog != Dialog::AddCharacter) return false;
    if (draft.adding < 0) take(t, file);
    return true;
}

void StudioUi::addCharacter(TuningPanel& t) {
    using namespace ui;
    const bool open = app.dialog == Dialog::AddCharacter;
    if (!t.characterCreateError_.empty()) draft.adding = -1;

    const std::string typed = trimmed(draft.name.data());
    const std::string suggested = draft.model.empty() ? std::string{} : freeName(t.characters_, nameForModel(draft.model));
    const std::string name = typed.empty() ? suggested : typed;
    std::string nameError;
    if (std::ranges::any_of(t.characters_, [&](const auto& c) { return lower(c.name) == lower(typed); })) nameError = "There's already a character with that name.";
    else if (typed.find("##") != std::string::npos) nameError = "A name can't have ## in it.";
    const std::string voiceId = trimmed(draft.voice.data());
    const bool voiceWrong = !voiceId.empty() && !validFishVoice(voiceId);
    const bool voiceError = voiceWrong && draft.voiceLeft;
    static const std::string voiceHelp = "Leave it empty to use " + std::string(default_character::name) + "'s voice.";
    const std::string_view voiceNote = voiceError ? "A voice ID is 32 characters, using only 0-9 and a-f. Copy it from the voice's page." : std::string_view(voiceHelp);

    constexpr float left = 248, gap = 28, width = 760, right = width - 56 - left - gap, field = 44;
    const float nameHeight = 28 + field + (nameError.empty() ? 0 : 6 + paragraph(nullptr, 0, 0, right - 8, nameError, regular12, dangerText));
    const float voiceHeight = 28 + field + 6 + paragraph(nullptr, 0, 0, right - 8, voiceNote, regular12, theme.dim);
    constexpr float space = 18, speedHeight = 40, above = 28 + 33 + 4 + 19.5f + 24, below = 24 + 40 + 28;
    const float fields = nameHeight + space + voiceHeight + space + speedHeight + space + 44 + 92;
    Modal m = beginModal("New character", open, width, above + fields + below);
    if (!m.draw) return;
    const bool busy = draft.adding >= 0;
    if (m.dismissed && !busy) app.dialog = Dialog::None;
    auto* list = m.list;
    const float x = m.box.x + 28, top = m.box.y + above, bottom = m.box.b() - below;
    text(list, x, m.box.y + 28, "Add character", title22, theme.fg);
    text(list, x, m.box.y + 65, "All she needs is a 3D model. You can change the rest later.", regular13, theme.dim);

    // Her model, and then a card for her.
    const float problem = draft.modelError.empty() ? 0 : 8 + paragraph(nullptr, 0, 0, left - 8, draft.modelError, regular12, dangerText);
    const Rect body{x, top, left, bottom - top - problem};
    bool choose = false;
    if (draft.model.empty()) {
        const Id key = id("drop");
        const Hit h = hit(key, body, "Drop her model here, or choose one");
        const float lit = tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.18f, cssEase);
        fill(list, body, theme.aSoft.fade(lit), 22);
        dashedEdge(list, body, lerp(theme.fg.fade(0.24f), theme.a, lit));
        if (h.focused) focusRing(body, 22);
        const float y = body.cy() - 51;
        fileIcon(list, body.cx(), y + 12, theme.a);
        textIn(list, {body.x, y + 36, body.w, 21}, "Drop her model here,", medium14, theme.fg, Align::Center);
        textIn(list, {body.x, y + 57, body.w, 21}, "or choose one", medium14, theme.fg, Align::Center);
        textIn(list, {body.x, y + 84, body.w, 19.5f}, "GLB, glTF or VRM", regular13, theme.dim, Align::Center);
        choose = h.clicked;
    } else {
        // The color she gets in the list, where names are in order.
        const auto place = std::ranges::count_if(t.characters_, [&](const auto& c) { return c.name < name; });
        tintFill(list, body, static_cast<int>(place), 22);
        const Rect file{body.x + 8, body.b() - 68, body.w - 16, 60};
        std::size_t letter = name.empty() ? 0 : 1;
        while (letter < name.size() && (static_cast<unsigned char>(name[letter]) & 0xC0) == 0x80) ++letter;
        textIn(list, {body.x, body.y, body.w, file.y - body.y}, std::string_view(name).substr(0, letter), {Face::SemiBold, 112, 150}, rgb(0x2a1a22), Align::Center);
        fill(list, file, theme.surface, 16);
        const float change = buttonWidth("Change", false, 12);
        const float room = file.w - 12 - 10 - change - 12;
        textIn(list, {file.x + 12, file.y + 11, room, 19.5f}, utf8(draft.model.filename()), medium13, theme.fg);
        const std::string clips = draft.facts.animations == 0 ? "no animations" : draft.facts.animations == 1 ? "1 animation" : std::to_string(draft.facts.animations) + " animations";
        textIn(list, {file.x + 12, file.y + 32, room, 16}, sizeText(draft.facts.bytes) + ", " + clips, regular12, theme.dim);
        choose = button(id("Change"), {file.r() - 12 - change, file.y + 12, change, 36}, "Change", Tone::Quiet, Icon::None, !busy);
    }
    if (problem > 0) paragraph(list, x + 4, body.b() + 8, left - 8, draft.modelError, regular12, dangerText);

    // The rest.
    const float fx = x + left + gap;
    float y = top;
    bool enter = false;
    const auto input = [&](std::string_view key, std::span<char> buffer, std::string_view placeholder, bool wrong, bool focus = false) {
        const Rect box{fx, y + 28, right, field};
        fill(list, box, theme.controlRest, 12);
        if (wrong) ring(list, box, dangerText, 12);
        enter |= inputLine(id(key), box.inset(16, 0), buffer.data(), buffer.size(), placeholder, regular14, ImGuiInputTextFlags_EnterReturnsTrue, Align::Left, focus);
        const bool active = ImGui::IsItemActive();
        if (active) outline(list, box, theme.a, 12, 2, 0);
        return active;
    };
    text(list, fx, y, "Name", medium13, theme.fg);
    input("name", draft.name, suggested.empty() ? "Taken from the model's file name" : suggested, !nameError.empty());
    if (!nameError.empty()) paragraph(list, fx + 4, y + 28 + field + 6, right - 8, nameError, regular12, dangerText);
    y += nameHeight + space;

    text(list, fx, y, "Voice ID", medium13, theme.fg);
    {
        constexpr std::string_view label = "Find one on Fish Audio";
        const Rect link{fx + right - textWidth(label, regular13), y, textWidth(label, regular13), 19.5f};
        const Hit h = hit(id("find voice"), link, label);
        const Color color = h.hovered ? theme.fg : theme.dim;
        text(list, link.x, link.y, label, regular13, color);
        fill(list, {link.x, link.b() - 2.5f, link.w, 1}, color.fade(0.6f));
        if (h.focused) focusRing(link, 4);
        if (h.clicked) openWithWindows(L"https://fish.audio");
    }
    static bool voiceActive = false;
    const bool wasActive = std::exchange(voiceActive, input("voice", draft.voice, "32-character ID", voiceError, std::exchange(draft.focusVoice, false)));
    if (wasActive && !voiceActive) draft.voiceLeft = true;
    if (voiceId.empty()) draft.voiceLeft = false;
    paragraph(list, fx + 4, y + 28 + field + 6, right - 8, voiceNote, regular12, voiceError ? dangerText : theme.dim);
    y += voiceHeight + space;

    slider(id("speed"), {fx, y, right, speedHeight}, "Speaking speed", draft.speed, 0.5f, 2.0f, {.format = "%.2fx", .reset = 1, .step = 0.01});
    y += speedHeight + space;

    static const std::array<std::string, 3> starts{personalities[0].name, personalities[1].name, personalities[2].name};
    const float startsWidth = segmentsWidth(starts);
    int start = -1;
    for (std::size_t i = 0; i < personalities.size(); ++i)
        if (std::string_view(draft.personality.data()) == personalities[i].text) start = static_cast<int>(i);
    textIn(list, {fx, y, right - startsWidth, 36}, "Personality", medium13, theme.fg);
    if (segments(id("starts"), {fx + right - startsWidth, y, startsWidth, 36}, starts, start, false, "Start from") && start >= 0) {
        draft.personality.fill('\0');
        std::ranges::copy(std::string_view(personalities[static_cast<std::size_t>(start)].text), draft.personality.begin());
    }
    const Rect area{fx, y + 44, right, std::max(40.0f, bottom - y - 44)}; // Gives way in a small window.
    fill(list, area, theme.controlRest, 12);
    inputArea(id("personality"), area, draft.personality.data(), draft.personality.size(), "Leave it empty and she starts out warm.", 14, 14);
    if (ImGui::IsItemActive()) outline(list, area, theme.a, 12, 2, 0);

    const std::string_view label = busy ? "Adding..." : "Add character";
    const float add = buttonWidth("Add character"), cancel = buttonWidth("Cancel"), by = m.box.b() - 68;
    const float room = m.box.w - 56 - add - 8 - cancel - 16;
    if (!t.characterCreateError_.empty()) paragraph(list, x + 4, by + 4, room, t.characterCreateError_, regular12, dangerText);
    if (ghostButton(id("Cancel"), {x + m.box.w - 56 - add - 8 - cancel, by, cancel, 40}, "Cancel") && !busy) app.dialog = Dialog::None;
    const bool can = open && !busy && !draft.model.empty() && nameError.empty();
    if ((button(id("Add"), {x + m.box.w - 56 - add, by, add, 40}, label, Tone::Light, Icon::None, can) || (enter && can)) && can) {
        if (voiceWrong) {
            draft.voiceLeft = draft.focusVoice = true;
        } else {
            t.characterCreateError_.clear();
            draft.adding = 0;
        }
    } else if (busy && open && ++draft.adding == 3) {
        const std::string personality = trimmed(draft.personality.data());
        CharacterRequest request{CharacterAction::Add, {}, name, "Your name is " + name + ".\n\n" + (personality.empty() ? personalities[0].text : personality), draft.model, {}};
        request.voice.fishSpeed = std::round(static_cast<double>(draft.speed) * 100) / 100;
        if (!voiceId.empty()) request.voice.fishVoiceReference = voiceId;
        t.characterRequest_ = std::move(request);
    }
    endModal(m);
    if (choose && open && !busy && !capturing())
        if (const auto file = chooseModel()) take(t, *file);
}

} // namespace waifu
