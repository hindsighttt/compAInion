// Search everything, saving a new character, and quitting.

#include "capture.hpp"
#include "modal.hpp"
#include "files.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace waifu {

using namespace studio;
using ui::Face;
using ui::Type;

namespace {
struct Command {
    std::string name, kind, words;
    std::function<void()> run;
};
} // namespace

void StudioUi::palette(TuningPanel& t) {
    using namespace ui;
    static std::array<char, 128> query{};
    static int at = 0;
    static std::vector<Command> all;
    Modal m = beginModal("Search everything", app.dialog == Dialog::Palette, 600, 64 + 380);
    if (!m.draw) return;
    if (m.dismissed) app.dialog = Dialog::None;
    const Id list = id("list");
    if (m.appeared) {
        query.fill('\0');
        at = 0;
        all.clear();
        TuningPanel* p = &t;
        for (std::size_t i = 0; i < workspaceNames.size(); ++i)
            all.push_back({workspaceNames[i], "Workspace", "", [p, i] { go(*p, static_cast<Workspace>(i)); }});
        all.push_back({"Go Live", "Action", "", [p] { goLive(*p); }});
        all.push_back({"Save look", "Action", "", [p] { saveLook(*p); }});
        all.push_back({"Save as new character", "Action", "", [p] { openSaveAs(*p); }});
        all.push_back({"Add character", "Action", "new model", [p] { openAdd(*p); }});
        all.push_back({"Export character", "Action", "", [p] { askExport(*p); }});
        all.push_back({"Frame her", "Action", "", [] { app.reframe = true; }});
        for (int i = 0; i < static_cast<int>(SettingsPageId::Count); ++i)
            all.push_back({settingsPageName(static_cast<SettingsPageId>(i)) + " settings", "Settings", "", [p, i] { SettingsUi::open(*p, static_cast<SettingsPageId>(i)); }});
        for (const auto& c : t.characters_) all.push_back({c.name, "Character", "", [p, id = c.id] { openCharacter(*p, id); }});
        for (int i = 1; i <= 2; ++i)
            all.push_back({lookPresetNames[static_cast<std::size_t>(i)], "Look", "", [p, i] {
                go(*p, Workspace::Look);
                applyPreset(*p, i);
            }});
        for (std::size_t i = 0; i < t.frame_.avatar->clipCount(); ++i)
            all.push_back({clipLabel(t.frame_.avatar->clipName(i)), "Animation", "", [p, i] {
                go(*p, Workspace::Motion);
                play(*p, i);
            }});
        for (const auto& entry : SettingsUi::entries(t))
            all.push_back({entry.label, settingsPageName(entry.page), entry.section, [p, entry] {
                SettingsUi::open(*p, entry.page);
                app.spotlight = entry.label;
                app.spotlightAt = now();
                app.spotlightSeen = false;
            }});
        for (const auto& entry : lookEntries())
            all.push_back({entry.group + ": " + entry.label, "Look", "", [p, entry] {
                go(*p, Workspace::Look);
                showLookSetting(entry);
            }});
        std::vector<std::string> seen;
        std::erase_if(all, [&](const Command& c) {
            const std::string key = c.kind + "\n" + c.name;
            if (std::ranges::find(seen, key) != seen.end()) return true;
            seen.push_back(key);
            return false;
        });
    }
    icon(m.list, Icon::Search, m.box.x + 34, m.box.y + 32, 20, theme.dim);
    if (inputLine(id("query"), {m.box.x + 56, m.box.y + 20, m.box.w - 80, 24}, query.data(), query.size(),
                  "Settings, animations, characters...", {Face::Regular, 16, 24}, 0, Align::Left, m.appeared)) {
        at = 0;
        scrollTo(list, 0, false);
    }
    std::vector<std::string> words;
    for (const char* c = query.data(); *c;) {
        while (*c == ' ') ++c;
        const char* from = c;
        while (*c && *c != ' ') ++c;
        if (c > from) words.push_back(lower({from, static_cast<std::size_t>(c - from)}));
    }
    std::vector<const Command*> found;
    for (const auto& c : all) {
        const std::string text = lower(c.name + " " + c.kind + " " + c.words);
        if (std::ranges::all_of(words, [&](const auto& w) { return text.find(w) != std::string::npos; })) found.push_back(&c);
    }
    if (!words.empty())
        std::ranges::stable_sort(found, [&](const Command* a, const Command* b) {
            return lower(a->name).starts_with(words[0]) > lower(b->name).starts_with(words[0]);
        });
    if (found.size() > 40) found.resize(40);
    const int count = static_cast<int>(found.size());
    bool moved = false;
    if (count && ImGui::IsKeyPressed(ImGuiKey_DownArrow)) at = (at + 1) % count, moved = true;
    if (count && ImGui::IsKeyPressed(ImGuiKey_UpArrow)) at = (at + count - 1) % count, moved = true;
    const Command* chosen = count && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) ? found[static_cast<std::size_t>(std::min(at, count - 1))] : nullptr;

    const Rect area{m.box.x, m.box.y + 65, m.box.w, m.box.h - 65};
    fill(m.list, {m.box.x + 1, m.box.y + 64, m.box.w - 2, 1}, theme.line);
    const Scroll scroll = beginScroll(list, area);
    float y = scroll.y + 8;
    static ImVec2 pointer;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool stirred = mouse.x != pointer.x || mouse.y != pointer.y;
    pointer = mouse;
    const bool scrolls = 16 + 44 * static_cast<float>(count) > area.h;
    for (int i = 0; i < count; ++i, y += 44) {
        const Rect row{area.x + 8, y, area.w - 16 - (scrolls ? 11.0f : 0.0f), 44};
        if (moved && i == at) {
            if (row.y < area.y) scrollTo(list, row.y - scroll.y, false);
            if (row.b() > area.b()) scrollTo(list, row.b() - scroll.y - area.h, false);
        }
        if (row.b() < area.y || row.y > area.b()) continue;
        const Command& c = *found[static_cast<std::size_t>(i)];
        const Hit h = hit(id(id("row"), i), row, c.name, true, ImGuiButtonFlags_NoNavFocus);
        if (h.hovered && stirred) at = i;
        if (i == at) fill(m.list, row, theme.aDeep, 16);
        const float kind = textWidth(c.kind, regular12);
        textIn(m.list, {row.x + 16, row.y, row.w - 48 - kind, 44}, c.name, regular14, theme.fg);
        textIn(m.list, {row.x, row.y, row.w - 16, 44}, c.kind, regular12, theme.dim, Align::Right);
        if (h.clicked) chosen = &c;
    }
    if (!count) textIn(m.list, {area.x, area.y + 120, area.w, 20}, "Nothing matches that.", regular14, theme.dim, Align::Center);
    endScroll(scroll, count ? y + 8 : area.y + 20);
    endModal(m);
    if (chosen && app.dialog == Dialog::Palette) {
        const auto run = chosen->run;
        app.dialog = Dialog::None;
        run();
    }
}

void StudioUi::saveAs(TuningPanel& t) {
    using namespace ui;
    if (std::exchange(t.characterCreated_, false)) {
        app.dialog = Dialog::None;
        lookSaved(*t.frame_.settings);
    }
    const std::string name = trimmed(t.characterNameDraft_.data());
    const bool taken = std::ranges::any_of(t.characters_, [&](const auto& c) { return lower(c.name) == lower(name); });
    const std::string problem = taken ? "There's already a character with that name." : t.characterCreateError_;
    const Type small{Face::Regular, 12, 16};
    const float error = problem.empty() ? 0 : 8 + paragraph(nullptr, 0, 0, 424, problem, small, dangerText);
    constexpr float area = 6 * 21.125f + 32;
    Modal m = beginModal("Save as new character", app.dialog == Dialog::SaveAs, 480, 28 + 33 + 8 + 19.5f + 24 + 19.5f + 8 + 44 + error + 20 + 19.5f + 8 + area + 29.6f + 40 + 28);
    if (!m.draw) return;
    if (m.dismissed) app.dialog = Dialog::None;
    const float x = m.box.x + 28, w = m.box.w - 56;
    float y = m.box.y + 28;
    text(m.list, x, y, "Save as new character", title22, theme.fg);
    y += 41;
    text(m.list, x, y, "Keeps the current look, voice and personality under a new name.", regular13, theme.dim);
    y += 43.5f;
    text(m.list, x, y, "Name", regular13, theme.fg);
    y += 27.5f;
    const Rect field{x, y, w, 44};
    fill(m.list, field, theme.controlRest, 12);
    if (!problem.empty()) ring(m.list, field, dangerText, 12);
    const bool enter = inputLine(id("Name"), field.inset(16, 0), t.characterNameDraft_.data(), t.characterNameDraft_.size(), "", regular14, ImGuiInputTextFlags_EnterReturnsTrue, Align::Left, m.appeared);
    if (ImGui::IsItemActive()) outline(m.list, field, theme.a, 12, 2, 2);
    y += 44;
    if (error > 0) y += 8 + paragraph(m.list, x, y + 8, w, problem, small, dangerText);
    y += 20;
    text(m.list, x, y, "Personality", regular13, theme.fg);
    y += 27.5f;
    fill(m.list, {x, y, w, area}, theme.controlRest, 12);
    inputArea(id("Personality"), {x, y, w, area}, t.characterPromptDraft_.data(), t.characterPromptDraft_.size(), "", 13, 16);
    if (ImGui::IsItemActive()) outline(m.list, {x, y, w, area}, theme.a, 12, 2, 1);
    y += area + 29.6f;
    const float save = buttonWidth("Save character"), cancel = buttonWidth("Cancel");
    if (button(id("Cancel"), {x + w - save - 8 - cancel, y, cancel, 40}, "Cancel")) app.dialog = Dialog::None;
    const bool can = !name.empty() && !taken;
    if (button(id("Save character"), {x + w - save, y, save, 40}, "Save character", Tone::Light, Icon::None, can) || (enter && can)) {
        t.characterCreateError_.clear();
        t.characterRequest_ = CharacterRequest{CharacterAction::Create, {}, t.characterNameDraft_.data(), t.characterPromptDraft_.data()};
    }
    endModal(m);
}

void StudioUi::quit(TuningPanel& t) {
    using namespace ui;
    const bool unsaved = lookChanged(*t.frame_.settings);
    const std::string about = unsaved ? characterName(t) + "'s look has changes you haven't saved. She can also stay on your desktop instead."
                                      : "She can stay on your desktop instead, without this window.";
    const Type relaxed{Face::Regular, 14, 22.75f};
    const float height = paragraph(nullptr, 0, 0, 384, about, relaxed, theme.dim);
    Modal m = beginModal("Quit compAInion?", app.dialog == Dialog::Quit, 440, 28 + 33 + 8 + height + 28 + 40 + 28);
    if (!m.draw) return;
    if (m.dismissed) app.dialog = Dialog::None;
    const float x = m.box.x + 28;
    text(m.list, x, m.box.y + 28, "Quit compAInion?", title22, theme.fg);
    paragraph(m.list, x, m.box.y + 69, 384, about, relaxed, theme.dim);
    const std::string leave = unsaved ? "Quit without saving" : "Quit";
    const float y = m.box.b() - 68, live = splitWidth("Go Live"), out = buttonWidth(leave), stay = buttonWidth("Cancel");
    float right = m.box.r() - 28;
    if (splitButton(id("Stay Live"), {right - live, y, live, 40}, "Go Live")) goLive(t);
    right -= live + 8 + 4 * motionNow(id(id("Stay Live"), "h"));
    if (button(id(leave), {right - out, y, out, 40}, leave)) app.quit = true;
    right -= out + 8;
    if (ghostButton(id("Cancel"), {right - stay, y, stay, 40}, "Cancel")) app.dialog = Dialog::None;
    endModal(m);
}

// Only for a look that isn't saved. Otherwise the button restarts at once.
void StudioUi::confirmUpdate(TuningPanel& t) {
    using namespace ui;
    const std::string about = characterName(t) + "'s look has changes you haven't saved. Restarting discards them.";
    const Type relaxed{Face::Regular, 14, 22.75f};
    const float height = paragraph(nullptr, 0, 0, 384, about, relaxed, theme.dim);
    Modal m = beginModal("Restart to update?", app.dialog == Dialog::Update, 440, 28 + 33 + 8 + height + 28 + 40 + 28);
    if (!m.draw) return;
    if (m.dismissed) app.dialog = Dialog::None;
    text(m.list, m.box.x + 28, m.box.y + 28, "Restart to update?", title22, theme.fg);
    paragraph(m.list, m.box.x + 28, m.box.y + 69, 384, about, relaxed, theme.dim);
    const float y = m.box.b() - 68, save = buttonWidth("Save and restart"), leave = buttonWidth("Restart without saving"), stay = buttonWidth("Cancel");
    float right = m.box.r() - 28;
    if (button(id("Save and restart"), {right - save, y, save, 40}, "Save and restart", Tone::Light)) {
        saveLook(t); // The main loop writes it in this same frame, before the restart is taken.
        if (!lookChanged(*t.frame_.settings)) restartToUpdate(t); // Saving says why when it fails.
    }
    right -= save + 8;
    if (button(id("Restart without saving"), {right - leave, y, leave, 40}, "Restart without saving")) restartToUpdate(t);
    right -= leave + 8;
    if (ghostButton(id("Cancel update"), {right - stay, y, stay, 40}, "Cancel")) app.dialog = Dialog::None;
    endModal(m);
}

void StudioUi::dialogs(TuningPanel& t) {
    palette(t);
    saveAs(t);
    addCharacter(t);
    quit(t);
    confirmUpdate(t);
    characterFiles(t);
}

} // namespace waifu
