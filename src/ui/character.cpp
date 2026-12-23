// Character: who she is, how she sounds and what she can do.

#include "settings_rows.hpp"

#include <imgui_internal.h>

#include <cstring>

namespace waifu {

using namespace studio;

void StudioUi::character(TuningPanel& t, bool open) {
    using namespace ui;
    Panel p = beginPanel("Character", open, true, 452);
    if (!p.draw) return;
    const Rect box = p.box;
    const Rect title = panelTitle(p, "Character");
    const float copy = buttonWidth("Save as new");
    if (button(id("Save as new"), {title.r() - copy, box.y + 14, copy, 36}, "Save as new")) openSaveAs(t);

    // Everyone, side by side.
    ImVec2 size;
    artTexture(1, &size);
    const Rect people{box.x + 1, box.y + 64, box.w - 2, 4 + 96 + 8 + 19.5f + 20};
    ImGui::PushClipRect({people.x, people.y - 2}, people.max(), true); // The ring around the chosen one reaches out.
    const std::size_t count = std::max<std::size_t>(1, t.characters_.size());
    const float content = 48 + 96 * static_cast<float>(count) + 12 * static_cast<float>(count - 1);
    static float slide = 0;
    if (pointerIn(people)) {
        slide -= (ImGui::GetIO().MouseWheel + ImGui::GetIO().MouseWheelH) * 60;
        if (content > people.w) ImGui::GetIO().MouseWheel = 0;
    }
    slide = std::clamp(slide, 0.0f, std::max(0.0f, content - people.w));
    const float shift = tween(id("slide"), slide, 0.2f);
    for (std::size_t i = 0; i < count; ++i) {
        const bool unnamed = t.characters_.empty();
        const std::string name = unnamed ? *t.frame_.modelName : t.characters_[i].name;
        const bool active = unnamed || t.characters_[i].id == t.activeCharacter_;
        const Rect r{box.x + 24 + 108 * static_cast<float>(i) - shift, box.y + 68, 96, 96};
        const Id key = id(id("person"), static_cast<int>(i));
        const Hit h = hit(key, {r.x, r.y, 96, 123.5f}, name);
        const float over = tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.5f, swift);
        const Group press(p.list);
        tintFill(p.list, r, static_cast<int>(i), 24);
        if (hasPicture(name)) {
            // The picture is wider than its tile. Only the part inside is drawn.
            const float w = 144 * (1 + 0.05f * over), tall = w * size.y / size.x;
            const float x = r.cx() - w * 0.5f, y = r.y + 8 - (tall - tall / (1 + 0.05f * over)) * 0.5f;
            const float top = std::max(y, r.y), bottom = std::min(y + tall, r.b());
            ui::image(p.list, artTexture(1, nullptr, w), {r.x, top, r.w, bottom - top}, {(r.x - x) / w, (top - y) / tall}, {(r.r() - x) / w, (bottom - y) / tall}, 24);
        } else {
            initial(p.list, r, name);
        }
        outline(p.list, r, theme.a.fade(tween(id(key, "on"), active ? 1.0f : 0.0f, 0.3f, swift)), 24, 2, 3);
        textIn(p.list, {r.x, r.b() + 8, 96, 19.5f}, name, regular13, active ? theme.fg : theme.dim, Align::Center);
        press.end(1 - 0.05f * tween(id(key, "press"), h.held ? 1.0f : 0.0f, 0.18f), {r.cx(), r.y + 62}, {}, 1);
        if (h.focused) focusRing({r.x - 3, r.y - 3, 102, 102}, 27);
        if (h.clicked && !unnamed) openCharacter(t, t.characters_[i].id);
    }
    ImGui::PopClipRect();

    static int tab = 0;
    static const std::array<std::string, 3> tabs{"Personality", "Voice", "Abilities"};
    const float under = people.b();
    segments(id("section"), {box.x + 16, under, box.w - 32, 36}, tabs, tab, true, "Character section");
    const float top = under + 52;

    if (tab == 0) {
        const Swap swap(p.list, id("swap"), tab);
        const Rect card{box.x + 16, top, box.w - 32, box.b() - 16 - top};
        fill(p.list, card, theme.panel, 20);
        if (t.systemPromptFile_.empty()) {
            paragraph(p.list, card.x + 20, card.y + 20, card.w - 40, "Save this model as a character to edit its personality.", regular14, theme.dim);
        } else {
            ensurePersonality(t);
            if (inputArea(id("personality"), {card.x, card.y, card.w, card.h - 56}, t.systemPromptDraft_.data(), t.systemPromptDraft_.size(), "Who is she? How does she talk?"))
                t.systemPromptError_.clear();
            if (ImGui::IsItemActive()) outline(p.list, card, theme.a, 20, 2, 0);
            const bool edited = personalityEdited(t);
            const float save = buttonWidth("Save"), discard = buttonWidth("Discard"), y = card.b() - 46;
            const std::string used = std::to_string(std::strlen(t.systemPromptDraft_.data())) + " / " + std::to_string(personalityByteLimit) + " bytes";
            textIn(p.list, {card.x + 20, card.b() - 56, card.w - save - discard - 56, 56}, t.systemPromptError_.empty() ? used : t.systemPromptError_,
                   {Face::Regular, 12, 16, 0, true}, t.systemPromptError_.empty() ? theme.dim : warnText);
            if (button(id("discard"), {card.r() - 12 - save - 8 - discard, y, discard, 36}, "Discard", Tone::Quiet, Icon::None, edited)) {
                ImGui::ClearActiveID();
                t.loadSystemPromptDraft();
                t.status_ = "Reloaded the personality from disk";
            }
            if (button(id("save"), {card.r() - 12 - save, y, save, 36}, "Save", Tone::Light, Icon::None, edited)) savePersonality(t);
        }
    } else {
        const Id column = id(id("rows"), tab);
        const Scroll scroll = beginScroll(id("column"), {box.x, top, box.w, box.b() - top});
        Column c{p.list, box.x + 16, scroll.y, box.w - 32 - scroll.gutter, true, column};
        {
            const Swap swap(p.list, id("swap"), tab);
            Settings s(t, Settings::Mode::Cards, &c);
            if (!t.frame_.voice) {
                s.section("Voice chat");
                s.note("These settings belong to voice chat, which isn't running.");
            } else if (tab == 1) {
                s.section("Her voice");
                voiceModel(s);
                herVoice(s);
                s.section("Playback");
                voicePlayback(s);
                s.section("Timing", {}, nullptr, nullptr, false);
                voiceTiming(s);
            } else {
                s.section("Expression");
                expression(s);
                s.section("What she can see");
                sees(s, true);
                if (!t.frame_.voice->desktopPermissionFile.empty()) {
                    s.section("What she can do");
                    does(s);
                }
                s.section("Scheduled tasks");
                tasks(s);
                s.section("MCP servers");
                servers(s);
            }
        }
        endColumn(scroll, c.y - 12 + 32);
    }
    endPanel(p);
}

} // namespace waifu
