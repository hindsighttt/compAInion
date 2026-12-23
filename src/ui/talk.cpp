// Talk: the conversation with her, and the message box under her.

#include "app.hpp"
#include "talk.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace studio {

using namespace ui;
using waifu::StudioUi;
using waifu::TuningPanel;

Conversation talk;

namespace {

int lastId = 0;
constexpr std::array<const char*, 6> statusNames{"Ready", "Listening", "Writing down what you said", "Thinking", "Waiting for your OK", "Speaking"};

void say(TuningPanel& t, const std::string& text) {
    auto* voice = StudioUi::voice(t);
    if (!voice) return;
    voice->sendMessage(text);
    talk.messages.push_back({.id = ++lastId, .text = text, .sending = true});
}

// ----- Push to talk ------------------------------------------------------------------------------
int talkMode(const TuningPanel& t) {
    const auto* voice = StudioUi::voice(t);
    return voice ? voice->talkMode : 1;
}
void talkDown(TuningPanel& t) {
    auto* voice = StudioUi::voice(t);
    if (!voice) return;
    if (voice->talkMode == 0 || voice->muteMicrophone) { // Always listening, or muted: the button is the microphone's switch.
        voice->muteMicrophone = !voice->muteMicrophone;
        StudioUi::saveVoice(t);
    } else {
        app.talking = voice->talkMode == 1 || !app.talking;
    }
}
void talkUp(TuningPanel& t) {
    if (talkMode(t) == 1) app.talking = false;
}

bool computer = false;
void computerState(TuningPanel& t, bool on) {
    computer = on;
    if (auto* voice = StudioUi::voice(t)) {
        // The same file the shortcut writes: recording, not from a corner, from the computer.
        std::ofstream(voice->settingsFile.parent_path() / "talk.txt") << (on ? "1 0 1\n" : "0\n");
    }
}

// ----- What voice chat reports --------------------------------------------------------------------
// Everything said in this session, one "<kind><tab><text>" line each. tools/voice_chat.py writes it.
struct Line { std::string kind, text; };
std::vector<Line> newLines(const std::filesystem::path& file) {
    static std::uintmax_t read = 0;
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    if (error || size == read) return {};
    if (size < read) read = 0; // A new session.
    std::ifstream in(file, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(read));
    std::string added{std::istreambuf_iterator<char>(in), {}};
    added.resize(added.rfind('\n') + 1); // A line still being written waits for its end.
    read += added.size();
    std::vector<Line> lines;
    std::istringstream all(added);
    for (std::string line; std::getline(all, line);) {
        if (line.ends_with('\r')) line.pop_back();
        const auto tab = line.find('\t');
        lines.push_back({line.substr(0, tab), tab == std::string::npos ? "" : line.substr(tab + 1)});
    }
    return lines;
}

Message& hers() {
    if (talk.messages.empty() || !talk.messages.back().hers || talk.messages.back().done)
        talk.messages.push_back({.id = ++lastId, .hers = true, .done = false});
    return talk.messages.back();
}
void finish() {
    if (talk.messages.empty() || !talk.messages.back().hers) return;
    auto& m = talk.messages.back();
    m.done = true;
    if (m.steps.empty() && m.text.empty()) talk.messages.pop_back();
}

void follow(TuningPanel& t) {
    auto* voice = StudioUi::voice(t);
    if (!voice) return;
    for (const auto& [kind, text] : newLines(voice->settingsFile.parent_path() / "conversation.txt")) {
        if (kind == "user") {
            const auto typed = std::ranges::find_if(talk.messages, &Message::sending);
            if (typed != talk.messages.end()) typed->sending = false;
            // Spoken, or sent from the phone. What was typed here is already in the list.
            else talk.messages.push_back({.id = ++lastId, .text = text});
        } else if (kind == "reply") {
            hers().text = text;
        } else if (kind == "notice") {
            hers().steps.push_back(text);
        } else if (kind == "error") {
            finish();
            toast(text, Notice::Warn);
        } else if (kind == "stopped" || kind == "done") {
            if (kind == "stopped" && hers().text.empty()) hers().text = "Stopped.";
            finish();
        }
    }
    const std::string& status = voice->status();
    talk.voice = status == "Transcribing speech" ? Voice::Transcribing : status == "Speaking" ? Voice::Speaking
        : status == "Waiting for approval" ? Voice::Asking
        : voice->replyInProgress() || status == "Running scheduled task" ? Voice::Thinking
        : app.talking || status == "Recording" || status == "Listening to computer" ? Voice::Listening : Voice::Ready;
    const std::string thought = talk.voice == Voice::Asking ? "Waiting for your OK..." : std::string(voice->thoughtBubbleText());
    if (talk.voice == Voice::Thinking || talk.voice == Voice::Asking) {
        auto& m = hers();
        if (thought != talk.thought && !thought.empty() && status != "Waiting for DeepSeek" && status != "Generating audio" &&
            status != "Waiting to speak") {
            std::string step = thought;
            while (step.ends_with('.')) step.pop_back();
            if (std::ranges::find(m.steps, step) == m.steps.end()) m.steps.push_back(step);
        }
    } else if (talk.voice == Voice::Ready) {
        finish();
    }
    talk.thought = thought;
    constexpr std::size_t kept = 200;
    if (talk.messages.size() > kept) talk.messages.erase(talk.messages.begin());
}

// ----- Messages ----------------------------------------------------------------------------------
int mounted = 0; // Counts how often the panel came in, so its messages arrive again with it.

float bubble(ImDrawList* list, const Rect& column, float y, Message& m) {
    const float top = y;
    const Id key = id(id(id("message"), m.id), mounted);
    const float in = spring(id(key, "in"), 1, 260, 30, 0);
    const Group group(list, true);
    float gap = 0;
    for (std::size_t i = 0; i < m.steps.size(); ++i) {
        y += gap;
        const bool finished = m.done || !m.text.empty() || i + 1 < m.steps.size();
        const float arrive = spring(id(id(key, "step"), static_cast<int>(i)), 1, 500, 25, 0);
        const Group row(list);
        if (finished) icon(list, Icon::Check, column.x + 7, y + 8, 14, theme.a);
        else {
            const float start = still ? -IM_PI * 0.75f : static_cast<float>(std::fmod(now(), 1.0)) * 2 * IM_PI - IM_PI * 0.75f;
            list->PathArcTo({column.x + 7, y + 8}, 6, 0, 2 * IM_PI, 32);
            list->PathStroke(theme.controlHover.u32(), 2.0f);
            list->PathArcTo({column.x + 7, y + 8}, 6, start, start + IM_PI * 0.5f, 12);
            list->PathStroke(theme.a.u32(), 2.0f);
        }
        text(list, column.x + 22, y, m.steps[i], regular12, theme.dim);
        row.end(1, {}, {-8 * (1 - arrive), 0}, tween(id(id(key, "step in"), static_cast<int>(i)), 1, 0.3f, {0.25f, 0.1f, 0.35f, 1}, 0));
        y += 16;
        gap = 8;
    }
    if (!m.text.empty()) {
        y += gap;
        if (m.hers) {
            y += paragraph(list, column.x, y, 290, m.text, {Face::Serif, 21, 25.2f}, theme.fg);
        } else {
            const Type words{Face::Regular, 14, 21};
            const float width = std::min(290.0f, std::ceil(textWidth(m.text, words)) + 32);
            const float height = paragraph(nullptr, 0, 0, width - 32 + 0.5f, m.text, words, theme.fg);
            const Rect box{column.r() - width, y, width, height + 20};
            fill(list, box, theme.aDeep, 20, ImDrawFlags_RoundCornersTop | ImDrawFlags_RoundCornersBottomLeft);
            // The corner on her side of the tail is a little rounded too.
            cornerOutside(list, box.r() - 6, box.b() - 6, 6, 2, theme.surface);
            paragraph(list, box.x + 16, y + 10, width - 32 + 0.5f, m.text, words, theme.fg);
            y += box.h;
        }
    } else if (m.steps.empty()) {
        y += gap;
        for (int i = 0; i < 3; ++i) {
            const float phase = still ? 0 : static_cast<float>(std::fmod(now() - i * 0.13 + 7, 0.7) / 0.7);
            const float lift = phase < 0.5f ? bezier(phase * 2, 0, 0, 0.58f, 1) : 1 - bezier(phase * 2 - 1, 0, 0, 0.58f, 1);
            circle(list, column.x + 4 + 14 * static_cast<float>(i), y + 12 - 5 * lift, 4, theme.a);
        }
        y += 24;
    }
    group.end(0.97f + 0.03f * in, {m.hers ? column.x : column.r(), y}, {0, 16 * (1 - in)}, std::clamp(in, 0.0f, 1.0f));
    return y - top;
}

} // namespace
} // namespace studio

namespace waifu {

using namespace studio;

void StudioUi::talk(TuningPanel& t, bool open) {
    using namespace ui;
    auto& c = studio::talk;
    follow(t);
    app.thought = c.thought;
    const auto* voice = t.frame_.voice;

    static bool wasOpen = false;
    if (open && !std::exchange(wasOpen, open)) ++mounted;
    wasOpen = open;
    Panel p = beginPanel("Conversation", open, true, 372);
    if (!p.draw) return;
    const Rect box = p.box;
    portrait(p.list, box.x + 20, box.y + 16, 40, characterName(t), characterNumber(t), characterPicture(t));
    text(p.list, box.x + 72, box.y + 16.75f, characterName(t), {Face::Medium, 15, 22.5f}, theme.fg);
    const bool ready = c.voice == Voice::Ready;
    const float pulse = ready || still ? 1 : 0.75f + 0.25f * static_cast<float>(std::cos(now() * IM_PI));
    circle(p.list, box.x + 75, box.y + 47.25f, 3, lerp(voice ? good : theme.dim, theme.a, tween(id("status"), ready ? 0.0f : 1.0f, 0.15f, swift)).fade(pulse));
    std::string status = statusNames[static_cast<std::size_t>(c.voice)];
    if (!voice) status = "Voice chat is off";
    else if (ready) status = voice->status();
    text(p.list, box.x + 84, box.y + 39.25f, status, regular12, theme.dim);
    if (iconButton(id("Clear conversation"), box.r() - 16 - 36, box.y + 18, Icon::Trash2, "Clear conversation", {.enabled = !c.messages.empty()})) {
        const auto kept = c.messages;
        c.messages.clear();
        toast("Cleared here. She still remembers it.", Notice::Plain, [kept] { studio::talk.messages = kept; });
    }

    // Suggestions, until the conversation is going.
    static const std::array<std::string, 5> ideas{"What's on my screen?", "Run the tests", "Remind me to stretch every day", "You're cute", "What's in the news today?"};
    const float shown = tween(id("ideas"), voice && c.messages.size() < 3 ? 1.0f : 0.0f, 0.3f, {0.25f, 0.1f, 0.35f, 1});
    float ideasHeight = 0;
    std::array<Rect, 5> chips;
    if (shown > 0) {
        float x = 0, y = 0;
        for (std::size_t i = 0; i < ideas.size(); ++i) {
            const float w = std::ceil(textWidth(ideas[i], regular13)) + 28;
            if (x > 0 && x + w > box.w - 40) x = 0, y += 35.5f + 8;
            chips[i] = {box.x + 20 + x, y, w, 35.5f};
            x += w + 8;
        }
        ideasHeight = (y + 35.5f + 20) * shown;
    }

    const Rect area{box.x, box.y + 72, box.w, box.h - 72 - ideasHeight};
    const Id column = id("messages");
    const Scroll scroll = beginScroll(column, area);
    float y = scroll.y + 8;
    for (std::size_t i = 0; i < c.messages.size(); ++i) y += studio::bubble(p.list, {area.x + 20, 0, area.w - 40 - scroll.gutter, 0}, y, c.messages[i]) + (i + 1 < c.messages.size() ? 20 : 0);
    if (c.messages.empty()) {
        textIn(p.list, {area.x, y + 96, area.w, 32}, voice ? "Say something, I'm listening." : "She can't hear you yet.", {Face::Serif, 24, 32}, theme.dim, Align::Center);
        y += 128;
        if (!voice) {
            y += 12 + paragraph(p.list, area.x + 40, y + 12, area.w - 80, "Studio was opened without voice chat. Close it and start compAInion from the Start menu to talk to her.",
                                regular13, theme.dim, Align::Center);
        }
    }
    const float end = y + 32, below = end - area.b();
    static float lastEnd = 0;
    const float height = end - scroll.y;
    if (height > lastEnd + 0.5f && below < 260) ui::scrollTo(column, height - area.h);
    lastEnd = height;
    endScroll(scroll, end, 28, theme.surface);

    if (shown > 0) {
        ImGui::PushClipRect({box.x, box.b() - ideasHeight}, box.max(), true);
        const Group group(p.list, true);
        for (std::size_t i = 0; i < ideas.size(); ++i) {
            Rect r = chips[i];
            r.y += box.b() - ideasHeight;
            const Id key = id(ideas[i]);
            const Hit h = hit(key, r, ideas[i]);
            const Group press(p.list);
            fill(p.list, r, lerp(theme.controlRest, theme.controlHover, tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.18f, cssEase)), 17.75f);
            textIn(p.list, r, ideas[i], regular13, theme.fg, Align::Center);
            press.end(1 - 0.05f * tween(id(key, "press"), h.held ? 1.0f : 0.0f, 0.18f), {r.cx(), r.cy()}, {}, 1);
            if (h.focused) focusRing(r, 17.75f);
            if (h.clicked) say(t, ideas[i]);
        }
        group.end(1, {}, {}, shown);
        ImGui::PopClipRect();
    }
    endPanel(p);
}

void StudioUi::composer(TuningPanel& t, bool open) {
    using namespace ui;
    auto& c = studio::talk;
    auto* voice = t.frame_.voice;
    open = open && voice; // Nobody would answer.
    const Shown shown = presence(id(0u, "composer"), open);
    if (!shown.draw) return;
    const auto [W, H] = screen();
    const bool typing = t.promptBoxVisible_;
    const bool hearing = c.voice == Voice::Listening || c.voice == Voice::Transcribing;
    const bool busy = c.voice == Voice::Thinking || c.voice == Voice::Speaking || c.voice == Voice::Asking;
    const bool muted = voice && voice->muteMicrophone, quiet = voice && voice->muteVoice;
    const int mode = talkMode(t);
    const float left = 24, right = W - (t.visible_ ? 412.0f : 24.0f);
    float width = typing || hearing ? std::min(600.0f, right - left) : 16 + 44 + 8 + 40 + 8 + 40 + (busy ? 52.0f : 0.0f);
    width = spring(id(0u, "composer w"), width);
    const float center = spring(id(0u, "composer x"), (left + right) * 0.5f);
    const Rect box{center - width * 0.5f, H - 84, width, 60};
    auto* list = beginLayer("##composer", box, open);
    const Group all(list, true);

    ui::panel(list, box, 24);
    ImGui::PushClipRect({box.x - 24, box.y - 30}, {box.r() + 24, box.b() + 30}, false);
    { // Hold it, or press it, depending on the listening mode.
        const Rect r{box.x + 8, box.y + 8, 44, 44};
        const Id key = id("talk");
        const Hit h = hit(key, r, mode == 1 ? "Hold to talk" : hearing ? "Stop and send" : "Talk", c.voice != Voice::Transcribing);
        static bool held = false;
        if (h.held != std::exchange(held, h.held)) h.held ? talkDown(t) : talkUp(t);
        if (hearing && !still) {
            const float phase = static_cast<float>(std::fmod(now(), 1.5) / 1.5), out = bezier(phase, 0, 0, 0.58f, 1);
            fill(list, r.grow(16 * out), theme.a.fade(0.55f * (1 - out)), 16 + 16 * out);
        }
        const Group press(list);
        const float t2 = tween(id(key, "muted"), muted ? 1.0f : 0.0f, 0.18f, cssEase);
        fill(list, r, lerp(theme.a, lerp(theme.surface, theme.fg, 0.08f), t2), 16);
        icon(list, muted ? Icon::MicOff : Icon::Mic, r.cx(), r.cy(), 20, lerp(theme.onA, theme.dim, t2));
        press.end(1 - 0.05f * tween(id(key, "press"), h.held ? 1.0f : 0.0f, 0.18f), {r.cx(), r.cy()}, {}, 1);
        if (h.focused) focusRing(r, 16);
    }
    float x = box.x + 60, end = box.r() - 8;
    if (hearing) {
        const float in = tween(id("hearing"), 1, 0.3f, {0.25f, 0.1f, 0.35f, 1}, 0);
        const Group group(list, true);
        bool live = false;
        const float level = still ? 1 : microphoneLevel(t, live);
        for (int i = 0; i < 22; ++i) {
            const float middle = 1 - std::abs(static_cast<float>(i) - 10.5f) / 13;
            const double period = 0.7 + ((i * 7) % 5) * 0.11;
            const double at = still ? 1 : std::fmod((now() + std::fmod(i * 0.37, 1.1)) / period, 2.0);
            const float grow = 0.2f + (0.15f + 0.65f * level) * bezier(static_cast<float>(at < 1 ? at : 2 - at), 0.42f, 0, 0.58f, 1);
            const float h = std::round(middle * 30) * grow;
            fill(list, {x + 7.5f + 6 * static_cast<float>(i), box.cy() - h * 0.5f, 3, h}, theme.a.fade(0.35f + middle * 0.65f), 1.5f);
        }
        const std::string heard = std::string(statusNames[static_cast<std::size_t>(c.voice)]) + "...";
        const Rect heardAt{x + 156, box.y, end - x - 170, box.h};
        textIn(list, heardAt, heard, regular14, theme.dim);
        if (c.voice == Voice::Listening && (still || std::fmod(now(), 1.0) < 0.5))
            textIn(list, {std::min(heardAt.r(), heardAt.x + textWidth(heard, regular14)) + 2, box.y, 10, box.h}, "|", regular14, theme.a);
        group.end(1, {}, {}, in);
    } else {
        resetMotion(id("hearing"));
        const auto solid = [&](std::string_view label, Icon glyph, float size, bool enabled, int tipSide) {
            const Rect r{end - 44, box.y + 8, 44, 44};
            const Id key = id(label);
            const Hit h = hit(key, r, label, enabled);
            const Group press(list);
            // Off, the button fades as one picture, so what shows through its icon is the panel.
            fill(list, r, enabled ? theme.fg : theme.fg.fade(0.4f), 16);
            if (glyph == Icon::Square) fill(list, {r.cx() - 6.67f, r.cy() - 6.67f, 13.34f, 13.34f}, theme.bg, 2.5f);
            else icon(list, glyph, r.cx(), r.cy(), size, enabled ? theme.bg : lerp(theme.surface, theme.bg, 0.4f));
            press.end(1 - 0.05f * tween(id(key, "press"), h.held ? 1.0f : 0.0f, 0.18f), {r.cx(), r.cy()}, {}, 1);
            if (h.focused) focusRing(r, 16);
            if (tipSide >= 0) tip(h, key, r, label, tipSide);
            end -= 52;
            return h.clicked;
        };
        const auto trimmed = [&] {
            std::string text = t.promptDraft_.data();
            text.erase(0, text.find_first_not_of(" \t"));
            text.erase(text.find_last_not_of(" \t") + 1);
            return text;
        };
        const std::string draft = trimmed();
        bool send = false;
        if (busy) {
            if (solid("Stop her", Icon::Square, 16, true, 1)) voice->stopReply();
        } else if (typing) {
            send = solid("Send", Icon::ArrowUp, 20, !draft.empty(), -1);
        }
        if (iconButton(id("mute"), end - 40, box.y + 10, quiet ? Icon::VolumeX : Icon::Volume2, quiet ? "Unmute her voice" : "Mute her voice",
                       {.size = 40, .glyph = 18, .tip = 1, .accent = quiet}) && voice) {
            voice->muteVoice = !voice->muteVoice;
            saveVoice(t);
        }
        end -= 48;
        {
            const Rect r{end - 40, box.y + 10, 40, 40};
            const Id key = id("computer");
            const Hit h = hit(key, r, "Listen to computer audio");
            static bool held = false;
            const bool toggles = voice && voice->systemAudioMode == 1;
            if (h.held != std::exchange(held, h.held)) {
                if (h.held) computerState(t, !(toggles && computer));
                else if (!toggles && computer) computerState(t, false);
            }
            const float on = tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.18f, cssEase);
            const Group press(list);
            fill(list, r, theme.controlRest.fade(on), 12);
            icon(list, Icon::MonitorSpeaker, r.cx(), r.cy(), 18, lerp(theme.dim, theme.fg, on));
            press.end(1 - 0.05f * tween(id(key, "press"), h.held ? 1.0f : 0.0f, 0.18f), {r.cx(), r.cy()}, {}, 1);
            if (h.focused) focusRing(r, 12);
            tip(h, key, r, "Hear this computer", 1);
            end -= 48;
        }
        if (typing) {
            const Group field(list);
            static bool focused = false;
            const std::string chord = voice && mode != 0 ? shortcutName(effectiveVoiceShortcut(voice->talkShortcut, false)) : "";
            if (!focused && draft.empty() && !busy && mode != 0 && !chord.empty() && chord != "None") {
                const float keyWidth = keysWidth(chord);
                ui::keys(list, end - 4 - keyWidth, box.cy(), chord, theme.dim);
                const std::string_view how = mode == 1 ? "Hold" : "Press";
                textIn(list, {end - 12 - keyWidth - textWidth(how, regular12), box.y, 60, box.h}, how, regular12, theme.dim);
                end -= keyWidth + 12 + textWidth(how, regular12) + 8;
            }
            send |= inputLine(id("draft"), {x + 12, box.y + 8, end - x - 24, 44}, t.promptDraft_.data(), t.promptDraft_.size(), "Say something to her", regular14, ImGuiInputTextFlags_EnterReturnsTrue);
            focused = ImGui::IsItemActive();
            field.end(1, {}, {}, tween(id("typing in"), 1, 0.3f, {0.25f, 0.1f, 0.35f, 1}, 0));
            if (send && focused) ImGui::SetKeyboardFocusHere(-1); // Ready for the next message.
            if (send && !draft.empty()) {
                say(t, draft);
                t.promptDraft_.fill('\0');
                if (focused) ImGui::ClearActiveID(); // Otherwise the field puts its own copy of the text back.
            }
        }
    }
    ImGui::PopClipRect();
    all.end(1, {}, {0, 40 * (1 - shown.amount)}, std::clamp(shown.amount, 0.0f, 1.0f));
    endLayer();
}

} // namespace waifu
