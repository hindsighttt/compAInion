// Motion: her animations, which of them she uses, and the timeline.

#include "app.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>

namespace studio {

using namespace ui;

namespace {
constexpr float frameRate = 30;
struct Known { const char *name, *label, *kind; };
constexpr Known known[]{
    {"MC_Idle_Loop", "Idle", "Standing"}, {"MC_Stand_Idle01_Loop", "Idle, relaxed", "Standing"}, {"MC_Stand_Think_Loop", "Thinking", "Standing"},
    {"Gal_Idle", "Conversation idle", "Talking"}, {"Gal_Think_Start", "Pondering", "Talking"}, {"Gal_Surprise_Start", "Surprised", "Talking"},
    {"Gal_Shy_Start", "Shy", "Talking"}, {"Gal_Sad_Start", "Sad", "Talking"}, {"Gal_Angry_Start", "Annoyed", "Talking"},
    {"Gal_Special_Start", "Special", "Talking"}, {"MC_Sit_BusLook01_Loop", "Sitting, looking around", "Resting"}, {"MC_Sleep_Loop", "Sleeping", "Resting"},
    {"MC_Kneel_Fear_Loop", "Kneeling, scared", "Resting"}, {"MC_CryingPose", "Crying", "Resting"}, {"MC_Walk_Start", "Starting to walk", "Moving"},
    {"MC_Run_Start", "Starting to run", "Moving"}, {"MC_Sprint_Loop", "Sprinting", "Moving"}};
const Known* find(std::string_view name) {
    for (const auto& k : known)
        if (name.ends_with(k.name)) return &k;
    return nullptr;
}
std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}
std::string_view kindOf(std::string_view name) {
    if (const auto* k = find(name)) return k->kind;
    const std::string n = lower(name);
    const auto has = [&](std::initializer_list<const char*> parts) { return std::ranges::any_of(parts, [&](const char* p) { return n.find(p) != std::string::npos; }); };
    if (has({"walk", "run", "sprint", "jump", "dash", "turn"})) return "Moving";
    if (has({"sit", "sleep", "kneel", "lie", "cry"})) return "Resting";
    if (has({"gal_", "talk", "speak"})) return "Talking";
    return "Standing";
}
bool facial(std::string_view name) { return name.find("_Facial_") != std::string_view::npos; }
} // namespace

std::string clipLabel(std::string_view name) {
    if (const auto* k = find(name)) return k->label;
    // Somebody else's model: its own name, only with spaces.
    std::string out;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if (c == '_' || c == '|') {
            if (!out.empty() && out.back() != ' ') out += ' ';
        } else {
            if (i && std::isupper(static_cast<unsigned char>(c)) && std::islower(static_cast<unsigned char>(name[i - 1]))) out += ' ';
            out += c;
        }
    }
    return out.empty() ? "Animation" : out;
}

} // namespace studio

namespace waifu {

using namespace studio;

void StudioUi::play(TuningPanel&, std::size_t clip) {
    if (!app.clip) return;
    *app.clip = clip;
    *app.time = 0;
    *app.paused = false;
    app.seeked = true;
}

namespace {

void clips(const Avatar& avatar, const AnimationRoles* roles, bool open) {
    using namespace ui;
    Panel p = beginPanel("Animations", open, false, 280);
    if (!p.draw) return;
    static std::array<char, 64> query{};
    static int kind = 0;
    static const std::array<std::string, 5> kinds{"All", "Standing", "Talking", "Resting", "Moving"};
    const std::string needle = lower(query.data());
    struct Entry { std::size_t clip; std::string label; };
    std::vector<Entry> found;
    for (std::size_t i = 0; i < avatar.clipCount(); ++i) {
        const auto name = avatar.clipName(i);
        if (facial(name) || (kind && kindOf(name) != kinds[static_cast<std::size_t>(kind)])) continue;
        std::string label = clipLabel(name);
        if (lower(label).find(needle) == std::string::npos && lower(name).find(needle) == std::string::npos) continue;
        found.push_back({i, std::move(label)});
    }
    const Rect box = p.box;
    const Rect title = panelTitle(p, "Animations");
    textIn(p.list, {title.x, title.y, title.w - 8, 64}, std::to_string(found.size()), {Face::Regular, 13, 19.5f, 0, true}, theme.dim, Align::Right);
    searchField(id("search"), {box.x + 16, box.y + 64, box.w - 32 - 112, 36}, query.data(), query.size(), "Search");
    select(id("kind"), {box.r() - 16 - 104, box.y + 64, 104, 36}, kinds, kind, "Kind");

    const Id column = id("clips");
    const Scroll scroll = beginScroll(column, {box.x, box.y + 112, box.w, box.h - 112});
    // Rows move to their new place when the list gets shorter, and fade when they come or go.
    struct Row { float y; std::string label; };
    static std::map<std::size_t, Row> rows;
    for (std::size_t i = 0; i < found.size(); ++i) rows[found[i].clip] = {48 * static_cast<float>(i), found[i].label};
    for (auto it = rows.begin(); it != rows.end();) {
        const std::size_t clip = it->first;
        const bool here = std::ranges::any_of(found, [&](const Entry& e) { return e.clip == clip; });
        const Id key = id(id("clip"), static_cast<int>(clip));
        const float alpha = std::clamp(spring(id(key, "in"), here ? 1.0f : 0.0f), 0.0f, 1.0f);
        if (!here && alpha < 0.01f) {
            resetMotion(id(key, "y"));
            it = rows.erase(it);
            continue;
        }
        const Rect r{box.x + 16, scroll.y + spring(id(key, "y"), it->second.y), box.w - 32 - scroll.gutter, 48};
        const Hit h = hit(key, r, it->second.label, here);
        const bool playing = *app.clip == clip;
        const Group group(p.list);
        const float over = tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.18f, cssEase), on = tween(id(key, "on"), playing ? 1.0f : 0.0f, 0.18f, cssEase);
        fill(p.list, r, lerp(theme.controlRest.fade(over), theme.aDeep, on), 16);
        const Rect tile{r.x + 8, r.y + 8, 32, 32};
        fill(p.list, tile, playing ? theme.a : theme.controlRest, 12);
        const Color glyph = playing ? theme.onA : theme.dim;
        if (playing && !*app.paused) {
            for (int i = 0; i < 3; ++i) {
                const double phase = still ? 0 : std::fmod((now() + i * 0.5) / 0.9, 2.0);
                const float wave = static_cast<float>(phase < 1 ? phase : 2 - phase);
                const float height = 12 * (0.3f + 0.7f * bezier(wave, 0.42f, 0, 0.58f, 1));
                fill(p.list, {tile.cx() - 7.5f + 6 * static_cast<float>(i), tile.cy() + 6 - height, 3, height}, glyph, 1.5f);
            }
        } else {
            icon(p.list, Icon::PlayFill, tile.cx(), tile.cy(), 14, glyph);
        }
        const std::string seconds = number("%.1fs", avatar.clipDuration(clip));
        const Type small{Face::Regular, 12, 16, 0, true};
        float end = r.r() - 8 - textWidth(seconds, small);
        text(p.list, end, r.y + 16, seconds, small, theme.dim);
        const bool idle = roles && roles->idle == clip, thinks = roles && roles->thinking == clip;
        if (idle || thinks) {
            const Type badge{Face::Regular, 11, 16.5f};
            const std::string_view role = idle ? "Idle" : "Think";
            const float w = textWidth(role, badge) + 12;
            end -= 12 + w;
            fill(p.list, {end, r.cy() - 10.25f, w, 20.5f}, theme.controlHover, 6);
            textIn(p.list, {end, r.cy() - 10.25f, w, 20.5f}, role, badge, theme.dim, Align::Center);
        }
        textIn(p.list, {r.x + 52, r.y, end - 12 - r.x - 52, 48}, it->second.label, regular13, theme.fg);
        group.end(1 - 0.05f * tween(id(key, "press"), h.held ? 1.0f : 0.0f, 0.18f), {r.cx(), r.cy()}, {}, alpha);
        if (h.focused) focusRing(r, 16);
        if (h.clicked) {
            if (playing) *app.paused = !*app.paused;
            else {
                *app.clip = clip;
                *app.time = 0;
                *app.paused = false;
                app.seeked = true;
            }
        }
        ++it;
    }
    float end = scroll.y + 48 * static_cast<float>(found.size());
    if (found.empty()) {
        textIn(p.list, {box.x + 16, scroll.y + 32, box.w - 32, 19.5f}, avatar.clipCount() ? "No animation matches that." : "This model has no animations.", regular13, theme.dim, Align::Center);
        end = scroll.y + 84;
    }
    endScroll(scroll, end + 32, 28, theme.surface);
    endPanel(p);
}

void timeline(const Avatar& avatar, bool open, bool panels) {
    using namespace ui;
    const Shown shown = presence(id(0u, "timeline"), open);
    if (!shown.draw || !avatar.clipCount()) return;
    const auto [W, H] = screen();
    const float left = spring(id(0u, "timeline left"), panels ? 320.0f : 24.0f, 260, 30);
    const float right = spring(id(0u, "timeline right"), panels ? 412.0f : 24.0f, 260, 30);
    constexpr float height = 12 + 40 + 12 + 56 + 12;
    const Rect box{left, H - 24 - height, std::max(360.0f, W - left - right), height};
    auto* list = beginLayer("##timeline", box, open);
    const Group group(list, true);
    ui::panel(list, box);
    ImGui::PushClipRect({box.x, box.y - 40}, {box.r(), box.b()}, false);

    const std::size_t clip = *app.clip;
    float& time = *app.time;
    bool& paused = *app.paused;
    const float duration = avatar.clipDuration(clip);
    const int total = std::max(1, static_cast<int>(std::lround(duration * frameRate)) + 1);
    const auto seek = [&](float to) {
        time = std::clamp(to, 0.0f, duration);
        paused = true;
        app.seeked = true;
    };
    const float row = box.y + 14;
    float x = box.x + 12;
    const auto small = [&](std::string_view label, Icon glyph, float size, bool active = false) {
        const bool pressed = iconButton(id(label), x, row, glyph, label, {.glyph = size, .active = active, .tip = 1});
        x += 40;
        return pressed;
    };
    if (small("First frame", Icon::ChevronsLeft, 18)) seek(0);
    if (small("Back one frame", Icon::StepBack, 16)) seek((std::round(time * frameRate) - 1) / frameRate);
    {
        const Rect r{x + 4, box.y + 12, 40, 40};
        const Id key = id("play");
        const Hit h = hit(key, r, paused ? "Play" : "Pause");
        const Group press(list);
        fill(list, r, theme.a, 16);
        icon(list, paused ? Icon::PlayFill : Icon::PauseFill, r.cx(), r.cy(), 16, theme.onA);
        press.end(1 - 0.05f * tween(id(key, "press"), h.held ? 1.0f : 0.0f, 0.18f), {r.cx(), r.cy()}, {}, 1);
        if (h.focused) focusRing(r, 16);
        if (h.clicked) paused = !paused;
        x += 52;
    }
    if (small("Forward one frame", Icon::StepForward, 16)) seek((std::round(time * frameRate) + 1) / frameRate);
    if (small("Last frame", Icon::ChevronsRight, 18)) seek(duration);
    if (small(*app.looping ? "Looping" : "Play once", Icon::Repeat, 16, *app.looping)) *app.looping = !*app.looping;

    // The frame, which can be typed.
    const std::string of = "/ " + std::to_string(total);
    const Type digits{Face::Regular, 13, 19.5f, 0, true};
    const float ofWidth = textWidth(of, digits);
    const float fieldX = box.r() - 12 - 4 - ofWidth - 6 - 48;
    static std::array<char, 8> typed{};
    static bool typing = false;
    const Rect field{fieldX, box.y + 16, 48, 32};
    fill(list, field, theme.controlRest, 8);
    if (!typing) std::snprintf(typed.data(), typed.size(), "%d", static_cast<int>(std::lround(time * frameRate)));
    const bool entered = inputLine(id("Frame"), field.inset(4, 0), typed.data(), typed.size(), "", {Face::Medium, 13, 19.5f, 0, true},
                                   ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll, Align::Center);
    const bool was = std::exchange(typing, ImGui::IsItemActive());
    if (typing && !was) paused = true;
    if (typing || was) focusRing(field, 8);
    if (entered) seek(static_cast<float>(std::atoi(typed.data())) / frameRate);
    textIn(list, {fieldX + 54, box.y + 16, ofWidth + 2, 32}, of, digits, theme.dim);
    textIn(list, {x + 8, box.y + 12, fieldX - x - 16 - 4, 40}, clipLabel(avatar.clipName(clip)), medium13, theme.fg);

    const Rect track{box.x + 24, box.y + 64, box.w - 48, 56};
    const Id key = id("Playhead");
    const Hit h = hit(key, track, "Playhead", duration > 0);
    if (h.hovered || h.held) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (h.held) seek(std::clamp((ImGui::GetIO().MousePos.x - track.x) / track.w, 0.0f, 1.0f) * duration);
    if (h.focused) {
        focusRing(track.grow(4), 10);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) seek(time - 1 / frameRate);
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) seek(time + 1 / frameRate);
    }
    int every = 120;
    for (const int n : {90, 60, 30, 15, 10, 5})
        if (static_cast<float>(total) / static_cast<float>(n) <= 9) every = n;
    {
        const Swap swap(list, id("ticks"), static_cast<int>(clip));
        const Type tick{Face::Regular, 11, 16.5f, 0, true};
        for (int f = 0; f <= total; f += every) {
            const float at = track.x + track.w * static_cast<float>(f) / static_cast<float>(total);
            textIn(list, {at - 30, track.y, 60, 16.5f}, std::to_string(f), tick, theme.dim, Align::Center);
        }
    }
    static std::size_t grown = static_cast<std::size_t>(-1);
    if (std::exchange(grown, clip) != clip) resetMotion(id("bar"));
    const float grow = spring(id("bar"), 1, 260, 30, 0);
    fill(list, {track.x, track.b() - 32, track.w * std::clamp(grow, 0.0f, 1.05f), 32}, theme.aDeep, 12);
    const float at = track.x + track.w * (duration > 0 ? std::clamp(time / duration, 0.0f, 1.0f) : 0.0f);
    fill(list, {at - 1.5f, track.y + 16, 3, 43}, theme.fg, 1.5f);
    circle(list, at, track.y + 20, 6, theme.fg);
    ImGui::PopClipRect();
    group.end(1, {}, {0, 60 * (1 - shown.amount)}, std::clamp(shown.amount, 0.0f, 1.0f));
    endLayer();
}

} // namespace

void StudioUi::motion(TuningPanel& t, bool open) {
    using namespace ui;
    const Avatar& avatar = *t.frame_.avatar;
    auto* voice = t.frame_.voice;
    clips(avatar, t.frame_.roles, open);
    timeline(avatar, app.workspace == Workspace::Motion && t.playbackVisible_ && t.visible_, t.visible_);
    Panel p = beginPanel("Motion", open, true, 372);
    if (!p.draw) return;
    panelTitle(p, "Motion");
    const Id column = id("motion");
    const Scroll scroll = beginScroll(column, {p.box.x, p.box.y + 64, p.box.w, p.box.h - 64});
    Column c{p.list, p.box.x + 16, scroll.y, p.box.w - 32 - scroll.gutter, true, column};

    if (t.frame_.roles && avatar.clipCount()) {
        Backing card(p.list, c.x, c.y, c.w, theme.panel, 20);
        Column rows{p.list, c.x + 16, c.y + 8, c.w - 32, true, column};
        text(p.list, rows.x, rows.y + 8, "What she plays", medium13, theme.fg);
        rows.y += 35.5f;
        std::vector<std::size_t> indices;
        std::vector<std::string> names{"None"};
        for (std::size_t i = 0; i < avatar.clipCount(); ++i) {
            if (facial(avatar.clipName(i))) continue;
            indices.push_back(i);
            names.push_back(clipLabel(avatar.clipName(i)));
        }
        const auto role = [&](std::string_view label, std::string_view help, std::optional<std::size_t>& value) {
            // Its own row: closer together than the settings below it.
            const float room = rows.w - 160 - 12, about = paragraph(nullptr, 0, 0, room, help, {Face::Regular, 12, 16}, theme.dim), tall = std::max(36.0f, 21.5f + about);
            const Rect r{rows.x + rows.w - 160, rows.y + 8, 160, tall};
            const float at = r.y + (tall - 21.5f - about) * 0.5f;
            text(p.list, rows.x, at, label, regular13, theme.fg);
            paragraph(p.list, rows.x, at + 21.5f, room, help, {Face::Regular, 12, 16}, theme.dim);
            rows.y += tall + 16;
            int index = 0;
            for (std::size_t i = 0; i < indices.size(); ++i)
                if (value == indices[i]) index = static_cast<int>(i) + 1;
            if (!select(rows.key(label), r.middle(36), names, index, label)) return;
            if (index == 0) value.reset();
            else {
                value = indices[static_cast<std::size_t>(index) - 1];
                play(t, *value);
            }
            toast(std::string(label) + ": " + names[static_cast<std::size_t>(index)], Notice::Good);
        };
        role("Idle", "While nothing happens", t.frame_.roles->idle);
        role("Thinking", "While she prepares a reply", t.frame_.roles->thinking);
        card.finish(rows.y + 8);
        c.y = rows.y + 8 + 12;
    }
    if (voice) {
        bool changed = false;
        Card card = beginCard(c, "While she talks", true, &voice->animateReplies, &changed);
        if (card.visible) {
            changed |= rowToggle(card.inner, {"Finish the current loop first"}, voice->waitForLoopEnd);
            static const std::array<std::string, 2> transitions{"Smooth", "Softer"};
            changed |= rowSegments(card.inner, {"Transition"}, transitions, voice->replyTransitionPreset);
            changed |= rowSlider(card.inner, {"Transition motion"}, voice->transitionMotion, 0, 100, {.format = "%.0f%%", .reset = 50});
        }
        endCard(c, card);
        if (changed) saveVoice(t);
    }
    if (avatar.hasHairMotion(t.frame_.clip)) renderSettingCards(c, *t.frame_.settings, 3, avatar.hasClothPhysics() ? "Cloth & hair physics" : "Hair motion");
    endColumn(scroll, c.y - 12 + 32);
    endPanel(p);
}

} // namespace waifu
