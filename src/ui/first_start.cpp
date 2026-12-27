#include "first_start.hpp"

#include "capture.hpp"
#include "modal.hpp"
#include "settings_rows.hpp"
#include "shell_parts.hpp"

#include "../first_start.hpp"
#include "files.hpp"
#include "microphone_meter.hpp"
#include "startup_entry.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>

#include <GLFW/glfw3.h>
#include <glad/gl.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <random>

namespace waifu {

using namespace studio;
namespace fs = std::filesystem;

namespace {

enum class Step { Hello, Connect, You, Parts, Keys, Body, Ears, Hands, Home, Ready };
constexpr std::array accountSteps{Step::Hello, Step::Connect, Step::You, Step::Ears, Step::Hands, Step::Home, Step::Ready};
constexpr std::array ownSteps{Step::Hello, Step::Parts, Step::Keys, Step::Body, Step::Ears, Step::Hands, Step::Home, Step::Ready};
constexpr std::array websiteSteps{Step::Hello, Step::Connect, Step::Parts, Step::Body, Step::Ears, Step::Hands, Step::Home, Step::Ready};
constexpr std::array signInSteps{Step::Connect};
constexpr const char* tabNames[]{nullptr, "Account", "You", "Parts", "Keys", "Character", "Hearing", "Permissions", "Desktop", nullptr};

enum class Body { None, Loading, File, Sample };
enum class Place { Room, Figure, Portrait };
enum class Mood { Open, Shut, Sad };

struct Personality { const char *name, *text; };
constexpr std::array<Personality, 3> personalities{{
    {"Warm", "You are kind and easy to talk to. You remember the small things, you're honest when something looks wrong, and you never lecture."},
    {"Dry", "You are quick, dry and a little sarcastic, but always on the user's side. You keep it short and get to the point."},
    {"Curious", "You find everything interesting and ask good questions. You get excited about odd details and share what you find."}}};
// The app's own character comes first when she is there.
const std::array<std::string, 4> personalityNames{default_character::name, personalities[0].name, personalities[1].name, personalities[2].name};
const std::array<std::string, 3> looks{"Full figure", "Corner Peek", "Card"};
const std::array<std::string, 4> corners{"Top left", "Top right", "Bottom left", "Bottom right"};
constexpr float speechMegabytes = 650;

struct KeyState {
    std::array<char, 257> text{};
    std::string saved;
    KeyCheck check;
    double askAt = -1; // Set while the person is still typing.
    bool environment = false, shown = false, focus = false;
};

struct State {
    FirstStartUi::Options options;
    bool active = false, preview = false, installed = false;
    Step step = Step::Hello, shown = Step::Hello;
    std::size_t reached = 0;
    double steppedAt = 0; // When the shown step came in.
    double leftAt = -1;
    std::array<float, 10> heights{};
    bool enter = false;      // Enter presses the main button.
    bool writing = false;    // In the personality, where Enter is a new line.
    bool focusField = false; // The step's first field takes the keyboard.

    bool connected = false; // Whether she was woken up for it.
    bool signedIn = false;  // For signing in alone: done.
    double copiedAt = -10;
    std::array<char, 97> you{}, her{};
    std::array<char, 4001> prompt{};
    int personality = 0;
    std::string characterError, character;
    bool saving = false;

    std::unique_ptr<FirstStartHelper> helper;
    std::shared_ptr<PartsCheck> parts;
    std::optional<bool> packages;
    bool packagesBlocked = false; // Windows refused to load one.
    int checked = 0;
    double checkedAt = 0;
    std::array<bool, 4> partOk{};

    std::array<KeyState, 3> keys;
    bool search = false;

    Body body = Body::None;
    fs::path model, wanted;
    std::string herText; // The personality of the character the app comes with. Empty when she isn't there.
    std::string wrongFile, wrongWhy;
    int loadingFrames = 0;
    bool dropping = false;

    float download = 0;
    bool downloading = false;
    std::string downloadError;

    MicrophoneMeter meter;
    bool listening = false, heard = false, earsOpen = false;
    std::string heardText, blocked;
    std::vector<std::string> microphoneNames;

    bool screen = true, clipboard = false, apps = false, disk = false, automatic = false, handsLoaded = false;
    int asked = 0; // 1 yes, 2 no.
    double handsAt = 0;
    bool startup = true;

    bool later = false;
    FirstStartUi::End end = FirstStartUi::End::None;
    bool live = false;
    std::optional<FirstStartUi::Cue> cue;
    double restAt = -1;

    FirstScene scene;
    Place place = Place::Room;
    std::optional<View> aimed;
    double endedAt = -1;
};
State s;

std::span<const Step> steps() {
    if (s.options.flow == FirstStartUi::Flow::Account) return accountSteps;
    if (s.options.signIn) return signInSteps;
    return s.options.website ? std::span<const Step>(websiteSteps) : std::span<const Step>(ownSteps);
}
std::size_t indexOf(Step step) {
    const auto all = steps();
    return static_cast<std::size_t>(std::ranges::find(all, step) - all.begin());
}
bool own() { return s.options.flow == FirstStartUi::Flow::Own; }
bool awake() { return own() ? s.body == Body::File || s.body == Body::Sample : app.account.status().stage == Account::Stage::Connected; }
// The app's own character is there from the beginning, but sleeps until she is woken up.
bool asleep() { return own() ? awake() && !s.connected : !awake(); }
bool keyGood(std::size_t i) {
    const auto& key = s.keys[i];
    const auto result = key.check.result();
    return key.environment || (key.askAt < 0 && (result == KeyCheck::Result::Good || result == KeyCheck::Result::Unknown));
}
bool signedIn() { return app.account.status().stage == Account::Stage::Connected; }
bool hasKeys() { return !own() || (s.options.website ? signedIn() : keyGood(0) && keyGood(1)); }
std::string yourName() { return trimmed(s.you.data()); }
std::string herName() { return trimmed(s.her.data()); }
void put(auto& buffer, std::string_view text) {
    buffer.fill('\0');
    // Not through the middle of a letter.
    std::size_t size = std::min(text.size(), buffer.size() - 1);
    while (size && size < text.size() && (static_cast<unsigned char>(text[size]) & 0xC0) == 0x80) --size;
    std::copy_n(text.begin(), size, buffer.begin());
}
void tell(std::string_view command) {
    if (s.helper) s.helper->tell(command);
}
bool hersShown() { return !s.options.hers.empty() && s.model == s.options.hers; }
// The names to start a personality from, and which of them the text on screen is.
ui::Names starts() { return ui::Names(personalityNames).subspan(s.herText.empty() ? 1 : 0); }
std::string startText(int index) {
    if (!s.herText.empty() && index-- == 0) return s.herText;
    return personalities[static_cast<std::size_t>(index)].text;
}
int startOf(std::string_view text) {
    for (int i = 0; i < static_cast<int>(starts().size()); ++i)
        if (startText(i) == text) return i;
    return -1;
}
// Her name and personality come with her body, unless the person already wrote something else.
void introduce() {
    if (s.herText.empty()) return;
    const std::string_view from = hersShown() ? personalities[0].text : std::string_view(s.herText);
    if (s.prompt.data() == from) put(s.prompt, hersShown() ? std::string_view(s.herText) : personalities[0].text);
    if (herName() == (hersShown() ? "" : default_character::name)) put(s.her, hersShown() ? default_character::name : "");
    s.personality = startOf(s.prompt.data());
}
// What is saved as her personality. The app's own character is written with her name in it.
std::string personalityFor(const std::string& name) {
    std::string text = trimmed(s.prompt.data());
    if (s.herText.empty() || text != s.herText) return "Your name is " + name + ".\n\n" + text;
    const std::string_view own = default_character::name;
    for (std::size_t at = 0; (at = text.find(own, at)) != std::string::npos; at += name.size()) text.replace(at, own.size(), name);
    return text;
}
bool partsReady() { return s.checked >= 4 && std::ranges::all_of(s.partOk, std::identity{}) && s.parts && s.parts->voice.state == PartsCheck::State::Good; }

void remember() {
    if (s.preview || s.options.signIn) return; // For signing in alone the setup was finished before.
    FirstStartProgress p;
    p.step = static_cast<int>(indexOf(s.step));
    p.reached = static_cast<int>(s.reached);
    p.you = yourName();
    p.her = herName();
    p.personality = s.prompt.data();
    p.character = s.character;
    p.model = s.model;
    p.sample = s.body == Body::Sample;
    p.save(s.options.progress);
}
void rememberQuietly(TuningPanel& t) {
    studio::attempt(t, [] { remember(); });
}

void startParts() {
    s.checked = 0;
    s.checkedAt = ui::now();
    s.packages.reset();
    s.packagesBlocked = false;
    s.helper.reset(); // Setup.cmd may have changed what it can use.
    s.parts = checkParts(s.options.project);
    s.helper = std::make_unique<FirstStartHelper>(s.options.project, s.options.voice);
    if (!s.helper->running()) s.packages = false;
}
void startDownload() {
    if (s.download >= 1 || s.downloading) return;
    s.downloading = true;
    s.downloadError.clear();
    tell("download");
}

// What she says next to her head. Everything needed to go on is in the panel.
std::string line() {
    const std::string name = yourName(), her = herName();
    const bool fetching = s.download < 1;
    switch (s.step) {
    case Step::Hello: return !own() || asleep() ? "Zzz" : s.installed ? "So you're the one who called me" : "So you're the one who built me";
    case Step::Connect: return awake() && !asleep() ? "Mm... morning already?" : app.account.status().stage == Account::Stage::Waiting ? "Five more minutes" : "Zzz";
    case Step::You: return name.empty() ? "And you are?" : name + ". I like that";
    case Step::Parts: return s.checked >= 4 && !partsReady() ? "I think a piece is missing" : "Let me count my pieces";
    case Step::Keys: return hasKeys() ? "I have so much to say" : "I can't talk without those";
    case Step::Body: return s.body == Body::None ? "What will I look like?" : s.body == Body::Loading ? "Hold still..." : her.empty() ? "Oh! I have hands" : her + ". That's me";
    case Step::Ears:
        return !s.blocked.empty() ? "Hello? Is this on?" : s.heard && fetching ? "Oh, there you are"
            : s.heard ? (name.empty() ? "Loud and clear" : "Loud and clear, " + name) : fetching ? "Still learning to listen" : "Say something?";
    case Step::Hands: return s.automatic ? "I'll just get on with it" : s.asked == 1 ? "On it" : s.asked == 2 ? "Okay, I won't" : "Can I open Spotify?";
    case Step::Home: return "";
    case Step::Ready: return hasKeys() ? "So, what are we doing today?" : "Bring me those keys sometime";
    }
    return {};
}

// ----- Building blocks -----------------------------------------------------------------------------
constexpr ui::Type title42{ui::Face::Serif, 42, 44.1f};
constexpr ui::Type body14{ui::Face::Regular, 14, 22.75f};
constexpr ui::Type label14{ui::Face::Medium, 14, 21};
constexpr ui::Type hint12{ui::Face::Regular, 12.5f, 17.2f};
constexpr ui::Type relaxed13{ui::Face::Regular, 13, 21.1f};
constexpr float full = 368; // The panel without its padding.

void spinner(ImDrawList* list, float cx, float cy, float size, Color color) {
    const float at = ui::still ? 0 : static_cast<float>(std::fmod(ui::now(), 1.0)) * 2 * IM_PI;
    list->PathArcTo({cx, cy}, size * 9 / 24, at, at + IM_PI * 1.5f, 24);
    list->PathStroke(color.u32(), size / 12);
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

float balanced(std::string_view words, const ui::Type& type, float width) { // The narrowest box with as few lines.
    const std::size_t lines = ui::wrap(words, type, width).size();
    float low = width / 2, high = width;
    while (lines > 1 && high - low > 2) {
        const float middle = (low + high) / 2;
        (ui::wrap(words, type, middle).size() > lines ? low : high) = middle;
    }
    return high;
}

struct Page {
    TuningPanel& t;
    ImDrawList* list;
    float x, y;

    void heading(std::string_view title, std::string_view about) {
        y += ui::paragraph(list, x, y, balanced(title, title42, full), title, title42, theme.fg) + 12;
        y += ui::paragraph(list, x, y, full, about, body14, theme.dim) + 24;
    }
    bool link(Id key, float at, float top, std::string_view label, const ui::Type& type = ui::regular13, std::string_view name = {}) const {
        const Rect r{at, top, ui::textWidth(label, type), type.lineHeight()};
        const ui::Hit h = ui::hit(key, r, name.empty() ? label : name);
        ui::text(list, r.x, r.y, label, type, theme.a);
        if (h.hovered) ui::fill(list, {r.x, r.b() - 2.5f, r.w, 1}, theme.a);
        if (h.focused) ui::focusRing(r, 4);
        return h.clicked;
    }
    // The buttons under a step, from the left.
    float footer = 0;
    void beginFooter(bool back = true);
    bool main(std::string_view label, bool enabled = true) {
        const float w = ui::splitWidth(label, ui::medium14, 24);
        const bool pressed = ui::splitButton(ui::id(label), {footer, y, w, 44}, label, ui::medium14, 24, enabled);
        footer += w + 10;
        return pressed || (enabled && std::exchange(s.enter, false));
    }
    bool quiet(std::string_view label, bool enabled = true, Icon icon = Icon::None) {
        const float w = ui::textWidth(label, ui::medium14) + (icon == Icon::None ? 40.0f : 64.0f);
        const bool pressed = ui::button(ui::id(label), {footer, y, w, 44}, label, Tone::Quiet, icon, enabled, ui::medium14);
        footer += w + 10;
        return pressed;
    }
    void problem(std::string_view title, std::string_view about, std::string_view action = {}, const std::function<void()>& run = {});
    float fieldLabel(std::string_view label, float at) const {
        ui::text(list, at + 4, y, label, ui::medium13, theme.fg);
        return y + 25.5f;
    }
    // Returns whether it is being typed in.
    bool field(Id key, const Rect& r, std::span<char> text, std::string_view placeholder, float room = 0, ImGuiInputTextFlags flags = 0, bool focus = false, bool bad = false) const {
        static Id active = 0;
        const bool over = ui::pointerIn(r);
        const float lit = ui::tween(ui::id(key, "lit"), active == key ? 1.0f : 0.0f, 0.18f, ui::cssEase);
        const float hover = ui::tween(ui::id(key, "over"), over ? 1.0f : 0.0f, 0.18f, ui::cssEase);
        ui::fill(list, r, lerp(theme.controlRest, theme.controlHover, std::max(lit, hover)), 14);
        if (bad) ui::ring(list, r, ui::dangerText, 14, 1.5f);
        else ui::ring(list, r, theme.a.fade(lit), 14, 1.5f);
        ui::inputLine(key, {r.x + 14, r.y, r.w - 28 - room, r.h}, text.data(), text.size(), placeholder, ui::regular14, flags, ui::Align::Left, focus);
        const bool typing = ImGui::IsItemActive();
        if (typing) active = key;
        else if (active == key) active = 0;
        return typing;
    }
};

void go(TuningPanel& t, Step step);
void leave(TuningPanel& t);
void next(TuningPanel& t) { go(t, steps()[std::min(indexOf(s.step) + 1, steps().size() - 1)]); }
void back(TuningPanel& t) { go(t, steps()[indexOf(s.step) ? indexOf(s.step) - 1 : 0]); }

void Page::beginFooter(bool goesBack) {
    y += 24;
    footer = x;
    if (!goesBack) return;
    const Rect r{x, y, 44, 44};
    const Id key = ui::id("Back");
    const ui::Hit h = ui::hit(key, r, "Back");
    const ui::Group press(list);
    ui::fill(list, r, lerp(theme.controlRest, theme.controlHover, ui::tween(ui::id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.18f, ui::cssEase)), 12);
    ui::icon(list, Icon::ArrowLeft, r.cx(), r.cy(), 16, theme.fg);
    press.end(ui::pressScale(key, h.held), {r.cx(), r.cy()}, {}, 1);
    if (h.focused) ui::focusRing(r, 12);
    footer += 54;
    if (h.clicked) back(t);
}
void Page::problem(std::string_view title, std::string_view about, std::string_view action, const std::function<void()>& run) {
    const float height = ui::paragraph(nullptr, 0, 0, full - 32, about, relaxed13, theme.fg);
    const Rect box{x, y, full, 16 + 21 + 6 + height + (action.empty() ? 0 : 12 + 36.0f) + 16};
    ui::fill(list, box, ui::rgb(0x3a141c), 20);
    ui::icon(list, Icon::TriangleAlert, box.x + 24, box.y + 26.5f, 16, ui::rgb(0xffb3bd));
    ui::text(list, box.x + 40, box.y + 16, title, label14, ui::rgb(0xffb3bd));
    ui::paragraph(list, box.x + 16, box.y + 43, full - 32, about, relaxed13, ui::rgb(0xffd9de, 0.8f));
    if (!action.empty() && ui::button(ui::id(action), {box.x + 16, box.b() - 52, ui::buttonWidth(action), 36}, action)) run();
    y = box.b();
}

// A card with rows and thin lines between them.
class Rows {
public:
    explicit Rows(Page& page) : p_(page), back_(page.list, page.x, page.y, full, theme.panel, 20) {}
    void divide() {
        if (!first_) ui::fill(p_.list, {p_.x, p_.y - 0.5f, full, 1}, theme.line);
        first_ = false;
    }
    Rect row(std::string_view label, std::string_view hint, float width = 0, float height = 0) {
        divide();
        const float room = full - 32 - (width > 0 ? width + 16 : 0);
        const float words = 21 + (hint.empty() ? 0 : 2 + ui::paragraph(nullptr, 0, 0, room, hint, hint12, theme.dim));
        const float h = std::max({58.0f, words + 20, height + 20});
        const float top = p_.y + (h - words) * 0.5f;
        ui::textIn(p_.list, {p_.x + 16, top, room, 21}, label, label14, theme.fg);
        if (!hint.empty()) ui::paragraph(p_.list, p_.x + 16, top + 23, room, hint, hint12, theme.dim);
        const Rect control{p_.x + full - 16 - width, p_.y + (h - height) * 0.5f, width, height};
        p_.y += h;
        return control;
    }
    bool toggle(std::string_view label, std::string_view hint, bool& on) {
        const Rect r = row(label, hint, ui::switchWidth, ui::switchHeight);
        return ui::toggle(ui::id(label), r.x, r.y, on, label);
    }
    void download(bool brief) {
        divide();
        const bool done = s.download >= 1, failed = !s.downloadError.empty();
        ui::text(p_.list, p_.x + 16, p_.y + 12, "Speech recognition", ui::medium13, theme.fg);
        const std::string state = done ? "Ready" : failed ? "Stopped" : s.download >= 0.99f ? "Unpacking"
            : std::to_string(std::lround(s.download * speechMegabytes)) + " of " + std::to_string(static_cast<int>(speechMegabytes)) + " MB";
        ui::textIn(p_.list, {p_.x + 16, p_.y + 12, full - 32, 19.5f}, state, {ui::Face::Regular, 13, 19.5f, 0, true}, failed ? ui::dangerText : theme.dim, ui::Align::Right);
        const float top = p_.y + 31.5f;
        const ui::Fold fold = ui::beginFold(ui::id("download"), top, !done, full, p_.x);
        float bottom = top;
        if (fold.visible) {
            const Rect bar{p_.x + 16, top + 10, full - 32, 4};
            ui::fill(p_.list, bar, theme.controlHover, 2);
            const float along = ui::tween(ui::id("downloaded"), s.download, 0.5f);
            if (along > 0.005f) ui::fill(p_.list, {bar.x, bar.y, std::max(4.0f, bar.w * along), 4}, theme.a, 2);
            bottom = bar.b();
            if (failed) {
                bottom += 8 + ui::paragraph(p_.list, p_.x + 16, bottom + 8, full - 32, "It carries on where it stopped.", hint12, theme.dim);
                if (p_.link(ui::id("retry download"), p_.x + full - 16 - ui::textWidth("Try again", ui::regular13), bar.b() + 6, "Try again", ui::regular13, "Try the download again")) startDownload();
            } else if (!brief) {
                bottom += 8 + ui::paragraph(p_.list, p_.x + 16, bottom + 8, full - 32, "Downloads once, while you carry on.", hint12, theme.dim);
            }
        }
        p_.y = ui::endFold(fold, bottom) + 12;
    }
    void end() { back_.finish(p_.y); }

private:
    Page& p_;
    Backing back_;
    bool first_ = true;
};

// ----- Steps ---------------------------------------------------------------------------------------
void hello(Page& p) {
    if (s.options.website) {
        static const std::string about = std::string(default_character::name) + " comes with compAInion. Sign in with your compAInion account to wake her up. It takes a minute, and the Free plan costs nothing.";
        p.heading("She's still asleep", about);
    } else if (own() && asleep()) {
        static const std::string about = std::string(default_character::name) + " comes with compAInion and runs on your own keys. Wake her up, then we'll check that the parts are in place.";
        p.heading("She's still asleep", about);
    } else if (own()) p.heading(s.installed ? "Let's bring her to life" : "You built it. Bring her to life", "This copy runs on your own keys and your own character. First a quick check that the parts are in place.");
    else p.heading("She's still asleep", "Connect your account to wake her up. After that you choose how to talk, what she may do and where she sits.");
    p.beginFooter(false);
    if (p.main(s.options.website ? "Sign in" : own() && !asleep() ? "Check the parts" : "Wake her up")) next(p.t);
}

void connect(Page& p) {
    using Stage = Account::Stage;
    using Problem = Account::Problem;
    auto& account = app.account;
    const auto status = account.status();
    const bool connected = status.stage == Stage::Connected;
    if (s.options.website && status.stage == Stage::Off) {
        // It isn't known yet.
    } else if (connected && !std::exchange(s.connected, true)) {
        s.cue = FirstStartUi::Cue{FirstStartUi::Pose::Wake, 0.7f};
        s.restAt = ui::now() + 3.1;
    } else if (!connected && std::exchange(s.connected, false)) s.cue = FirstStartUi::Cue{FirstStartUi::Pose::Sleep, 0.8f};
    if (connected) {
        account.refresh();
        p.heading("You're connected", "This PC stays signed in until you disconnect it, here or on the website.");
        Rows rows(p);
        const float width = ui::buttonWidth("Sign out");
        std::string plan = status.plan ? status.plan->id + " plan" : status.problem == Problem::Offline ? "Can't reach the server right now" : "Looking up your plan";
        plan[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(plan[0])));
        const Rect r = rows.row("Your account", plan, width, 36);
        if (ui::button(ui::id("Sign out"), r, "Sign out")) studio::attempt(p.t, [&] { account.signOut(); });
        const auto value = [&](std::string_view label, std::string_view hint, const std::string& amount) {
            const float w = ui::textWidth(amount, label14);
            ui::textIn(p.list, rows.row(label, hint, w, 21), amount, label14, theme.fg);
        };
        if (status.plan) {
            value("Her voice", "When it runs out, she answers in text", std::to_string(status.plan->voiceSeconds / 60) + " min a month");
        }
        rows.end();
        p.y += 12;
        if (p.link(ui::id("plans"), p.x + 4, p.y, "Compare plans")) openWithWindows(L"https://compainion.cc/#pricing");
        p.y += 19.5f;
        p.beginFooter(own() && !s.options.signIn);
        if (p.main("Continue")) {
            if (s.options.signIn) s.signedIn = true; // Nothing else to choose.
            else next(p.t);
        }
        return;
    }
    if (status.stage == Stage::Waiting) {
        p.heading("Over to your browser", "Sign in there, check that it shows this code, and approve this PC.");
        ui::codeBoxes(p.list, p.x, p.y, status.code);
        p.y += 56 + 16;
        spinner(p.list, p.x + 12, p.y + 9.75f, 16, theme.dim);
        ui::text(p.list, p.x + 28, p.y, "Waiting for your approval", ui::regular13, theme.dim);
        p.y += 19.5f;
        p.beginFooter(false);
        if (p.quiet("Cancel")) account.cancel();
        const bool copied = ui::now() - s.copiedAt < 1.8;
        if (p.quiet(copied ? "Copied" : "Copy the link", true, copied ? Icon::Check : Icon::Copy)) {
            ImGui::SetClipboardText(Account::pageFor(status.code).c_str());
            s.copiedAt = ui::now();
        }
        return;
    }
    p.heading(s.options.website ? "Sign in" : "Connect your account", s.options.website ? "Your compAInion account is how she thinks and speaks. You sign in or make one on our website, so the app never sees your email code."
                                                                     : "Your account is how she thinks and speaks. You sign in on our website, so the app never sees your email code.");
    if (s.options.website && status.stage == Stage::Off && s.shown == s.step) p.problem("Not available right now", "Close compAInion and open it again.");
    if (status.problem == Problem::Offline) p.problem("Can't reach the server", "Check your internet connection, then try again.");
    if (status.problem == Problem::Busy) p.problem("Too many tries", "Too many codes were asked for. Wait ten minutes, then try again.");
    if (status.problem == Problem::Expired) p.problem("The code ran out", "Codes work for ten minutes. Get a new one and approve it in your browser.");
    if (status.problem == Problem::Removed) p.problem("This PC was signed out", "Someone signed it out on the website. Connect it again if that was a mistake.");
    if (status.problem == Problem::NotSaved) p.problem("The sign-in couldn't be saved", "compAInion can't write to its own folder. Check that the disk isn't full, then try again.");
    if (status.problem == Problem::StillListed) p.problem("The website couldn't be told", "You're signed out here. If this PC is still in the list on the website, sign it out there too.");
    p.beginFooter(!s.options.signIn);
    if (p.main(status.problem == Problem::Offline ? "Try again" : status.problem == Problem::Expired ? "Get a new code" : "Open browser", status.stage == Stage::SignedOut)) account.connect();
}
void you(Page& p) {
    p.heading("She's up. Say hi", "What should she call you?");
    const float top = p.fieldLabel("Your name", p.x);
    p.field(ui::id("your name"), {p.x, top, full, 44}, std::span(s.you).first(25), "Or a nickname", 0, 0, std::exchange(s.focusField, false));
    p.y = top + 44 + 12;
    p.y += ui::paragraph(p.list, p.x + 4, p.y, full - 8, "You can change her personality, her look or the whole character later in Studio.", relaxed13, theme.dim);
    p.beginFooter();
    if (p.main(yourName().empty() ? "Skip" : "Continue")) next(p.t);
}

void parts(Page& p) {
    struct Part { const char *name, *need; };
    static constexpr std::array<Part, 4> all{{{"Graphics", "OpenGL 3.3"}, {"Python", "3.10 or newer"}, {"Voice packages", "Installed by Setup.cmd"}, {"Node.js", "20 or newer"}}};
    if (!s.parts) startParts();
    // One at a time, but never before the answer is there.
    using Part_ = PartsCheck::State;
    const auto answer = [&](int i) -> std::optional<bool> {
        const auto known = [](const PartsCheck::Part& part) { return part.state == Part_::Waiting ? std::nullopt : std::optional(part.state == Part_::Good); };
        if (i == 0) return true; // This window is drawn with it.
        if (i == 1) return known(s.parts->python);
        return i == 2 ? s.packages : known(s.parts->node);
    };
    if (s.checked < 4 && ui::now() - s.checkedAt > (ui::still ? 0 : 0.42)) {
        if (const auto ok = answer(s.checked)) {
            s.partOk[static_cast<std::size_t>(s.checked)] = *ok;
            ui::resetMotion(ui::id(ui::id("part"), s.checked));
            ++s.checked;
            s.checkedAt = ui::now();
            if (s.checked == 4 && s.partOk[2]) startDownload();
        }
    }
    p.heading("Is everything here?", s.installed ? "What she runs on. It all came with the app." : "What she runs on, besides the app you just built.");
    Rows rows(p);
    for (int i = 0; i < 4; ++i) {
        rows.divide();
        const Rect r{p.x, p.y, full, 46};
        const bool bad = i < s.checked && !s.partOk[static_cast<std::size_t>(i)];
        const float cx = r.x + 26;
        if (i < s.checked) {
            const ui::Group pop(p.list);
            ui::icon(p.list, bad ? Icon::TriangleAlert : Icon::Check, cx, r.cy(), 16, bad ? ui::dangerText : theme.a);
            pop.end(ui::spring(ui::id(ui::id("part"), i), 1, 420, 20, 0), {cx, r.cy()}, {}, 1);
        } else if (i == s.checked) spinner(p.list, cx, r.cy(), 16, theme.dim);
        ui::textIn(p.list, {r.x + 48, r.y, 200, r.h}, all[static_cast<std::size_t>(i)].name, label14, theme.fg);
        std::string need = all[static_cast<std::size_t>(i)].need;
        if (i == 2 && s.installed) need = "Included";
        if (bad) need = i == 1 ? s.parts->python.found : i == 3 ? s.parts->node.found : s.packagesBlocked ? "Blocked" : "Not found";
        ui::textIn(p.list, {r.x, r.y, r.w - 16, r.h}, need, ui::regular13, bad ? ui::dangerText : theme.dim, ui::Align::Right);
        p.y += 46;
    }
    rows.download(false);
    rows.end();
    const bool done = s.checked >= 4, fine = partsReady();
    const auto folder = [] { openWithWindows(s.options.project.c_str()); };
    if (done && !fine) {
        p.y += 12;
        if (s.packagesBlocked || s.parts->python.blocked || s.parts->node.blocked)
            p.problem("Windows blocked some of her files", "Most likely with Smart App Control. Windows Security shows which ones. Installing again doesn't change that.");
        else if (s.installed) p.problem("Some of the app's files are missing", "Run the compAInion installer again and choose Repair, then check again.");
        else if (!s.partOk[1]) p.problem("Python is missing", "She listens with it. Install version 3.10 or newer from python.org, then run Setup.cmd in the compAInion folder.", "Open python.org", [] { openWithWindows(L"https://www.python.org/downloads/windows/"); });
        else if (!s.partOk[3]) p.problem("Node.js is missing", "Her replies run on it. Install version 20 or newer from nodejs.org, then check again.", "Open nodejs.org", [] { openWithWindows(L"https://nodejs.org/en/download"); });
        else if (!s.partOk[2]) p.problem("The voice packages are missing", "Run Setup.cmd in the compAInion folder. It can take a few minutes. Then check again.", "Open the folder", folder);
        else p.problem("The Release build is missing", "Her voice runs from build\\Release. Build compAInion with --config Release, then check again.");
    }
    p.beginFooter();
    if (done && !fine) {
        if (p.main("Check again")) startParts();
    } else if (p.main("Continue", done)) next(p.t);
}

void saveKey(TuningPanel& t, std::size_t i) {
    auto& key = s.keys[i];
    const std::string value = trimmed(key.text.data());
    if (s.preview || key.environment || value == key.saved) return;
    if (studio::attempt(t, [&] { writeSmallFile(s.options.voice / keyInfo[i].file, value); })) key.saved = value;
}
void watchKeys(TuningPanel& t) {
    for (std::size_t i = 0; i < s.keys.size(); ++i) {
        auto& key = s.keys[i];
        if (key.askAt >= 0 && ui::now() >= key.askAt) {
            key.askAt = -1;
            const std::string value = trimmed(key.text.data());
            if (studio::capturing()) key.check.show(value.starts_with("good") ? KeyCheck::Result::Good : KeyCheck::Result::Bad); // Scripts ask nobody.
            else key.check.start(i, value);
        }
        const auto result = key.check.result();
        if (key.askAt < 0 && (result == KeyCheck::Result::Good || result == KeyCheck::Result::Unknown)) saveKey(t, i);
    }
}
void keyField(Page& p, std::size_t i, std::string_view purpose, float width, float x) {
    const auto& info = keyInfo[i];
    auto& key = s.keys[i];
    const Id base = ui::id(info.name);
    const std::string name = info.name;
    const float end = ui::text(p.list, x + 4, p.y, name, ui::medium13, theme.fg);
    ui::text(p.list, end + ui::textWidth(" ", ui::regular13), p.y, purpose, ui::regular13, theme.dim);
    const Rect box{x, p.y + 25.5f, width, 44};
    if (key.environment) {
        ui::fill(p.list, box, theme.controlRest, 14);
        ui::icon(p.list, Icon::Check, box.x + 22, box.cy(), 16, theme.a);
        ui::textIn(p.list, {box.x + 38, box.y, box.w - 52, box.h}, std::string("Found in ") + info.variable, ui::regular13, theme.fg);
        p.y = box.b();
        return;
    }
    if (p.link(ui::id(base, "link"), x + width - 4 - ui::textWidth("Get a key", ui::regular13), p.y, "Get a key", ui::regular13, "Get a " + name + " key")) openWithWindows(info.url);
    const bool filled = key.text[0] != 0;
    const auto result = key.check.result();
    const bool checking = filled && (key.askAt >= 0 || result == KeyCheck::Result::Checking);
    const bool bad = filled && !checking && result == KeyCheck::Result::Bad;
    const bool works = filled && !checking && result == KeyCheck::Result::Good;
    const std::string before = key.text.data();
    const float room = 24 + (checking ? 80.0f : works ? 64.0f : 0.0f);
    p.field(ui::id(base, "field"), box, key.text, "Paste it here", room, ImGuiInputTextFlags_CharsNoBlank | (key.shown ? 0 : ImGuiInputTextFlags_Password), std::exchange(key.focus, false), bad);
    if (checking || works) {
        const float w = ui::textWidth(checking ? "Checking" : "Works", ui::regular13), right = box.r() - 46;
        ui::textIn(p.list, {right - w, box.y, w + 1, box.h}, checking ? "Checking" : "Works", ui::regular13, theme.dim);
        if (checking) spinner(p.list, right - w - 14, box.cy(), 16, theme.dim);
        else ui::icon(p.list, Icon::Check, right - w - 14, box.cy(), 16, theme.a);
    }
    ui::IconOptions options;
    options.size = 32;
    options.radius = 10;
    options.tip = -1;
    if (filled) {
        if (ui::iconButton(ui::id(base, "show"), box.r() - 38, box.y + 6, key.shown ? Icon::EyeOff : Icon::Eye, (key.shown ? "Hide the " : "Show the ") + name + " key", options)) key.shown = !key.shown;
    } else if (ui::iconButton(ui::id(base, "paste"), box.r() - 38, box.y + 6, Icon::ClipboardPaste, "Paste the " + name + " key", options)) {
        if (const char* copied = ImGui::GetClipboardText()) {
            std::string value(copied);
            std::erase_if(value, [](unsigned char c) { return c <= ' '; });
            put(key.text, value);
        }
        key.focus = true;
    }
    if (before != key.text.data()) {
        key.check.clear();
        key.askAt = key.text[0] ? ui::now() + 0.5 : -1;
        if (!key.text[0]) saveKey(p.t, i); // Emptied on purpose.
    }
    p.y = box.b();
    const std::string note = bad ? name + " rejected this key. Copy the whole key again, or make a new one."
        : filled && !checking && result == KeyCheck::Result::Unknown ? "Saved, but " + name + " couldn't be reached to check it." : "";
    if (!note.empty()) p.y += 6 + ui::paragraph(p.list, x + 4, p.y + 6, width - 8, note, ui::regular13, bad ? ui::dangerText : theme.dim);
}
void keysStep(Page& p) {
    p.heading("Give her a voice", "Two services do the work, and each bills you directly. Your keys are saved on this PC only.");
    keyField(p, 0, "writes her replies", full, p.x);
    p.y += 16;
    keyField(p, 1, "speaks them", full, p.x);
    p.y += 16;
    Rows rows(p);
    rows.toggle("Let her search the web", "Optional, needs one more key", s.search);
    const ui::Fold fold = ui::beginFold(ui::id("search key"), p.y, s.search, full, p.x);
    if (fold.visible) {
        keyField(p, 2, "finds pages", full - 32, p.x + 16);
        p.y += 16;
    }
    p.y = ui::endFold(fold, p.y);
    rows.end();
    p.beginFooter();
    const bool ready = hasKeys();
    if (p.main("Continue", ready)) next(p.t);
    if (!ready && p.quiet("Add them later")) next(p.t);
}

void take(const fs::path& file) {
    const std::string ending = lower(utf8(file.extension()));
    s.wrongFile.clear();
    if (ending != ".glb" && ending != ".gltf" && ending != ".vrm") {
        s.wrongFile = utf8(file.filename());
        s.wrongWhy = " isn't a GLB, glTF or VRM model. Export it as one of those and try again.";
        return;
    }
    s.wanted = file;
    s.body = Body::Loading;
    s.loadingFrames = 0;
}
void choose() {
    if (studio::capturing()) return;
    wchar_t file[4096]{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = GetActiveWindow();
    dialog.lpstrFilter = L"3D models (GLB, glTF, VRM)\0*.glb;*.gltf;*.vrm\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = static_cast<DWORD>(std::size(file));
    dialog.lpstrTitle = L"Choose her model";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_HIDEREADONLY;
    if (GetOpenFileNameW(&dialog)) take(file);
}
void who(Page& p) {
    p.heading("Who is she?", "A name and a few lines are enough. She fills in the rest.");
    constexpr float half = (full - 12) / 2;
    const float top = p.fieldLabel("Her name", p.x);
    p.fieldLabel("Your name", p.x + half + 12);
    const std::string before = herName();
    p.field(ui::id("her name"), {p.x, top, half, 44}, std::span(s.her).first(25), "Nova", 0, 0, std::exchange(s.focusField, false), !s.characterError.empty());
    p.field(ui::id("your name"), {p.x + half + 12, top, half, 44}, std::span(s.you).first(25), "Or a nickname");
    if (before != herName()) s.characterError.clear();
    p.y = top + 44;
    if (!s.characterError.empty()) p.y += 6 + ui::paragraph(p.list, p.x + 4, p.y + 6, full - 8, s.characterError, ui::regular13, ui::dangerText);
    p.y += 16;
    const float width = ui::segmentsWidth(starts());
    ui::textIn(p.list, {p.x + 4, p.y, 120, 36}, "Personality", ui::medium13, theme.fg);
    if (ui::segments(ui::id("Start from"), {p.x + full - 4 - width, p.y, width, 36}, starts(), s.personality, false, "Start from") && s.personality >= 0)
        put(s.prompt, startText(s.personality));
    p.y += 44;
    const Rect area{p.x, p.y, full, 98};
    const Id key = ui::id("personality");
    ui::fill(p.list, area, lerp(theme.controlRest, theme.controlHover, ui::tween(ui::id(key, "lit"), s.writing || ui::pointerIn(area) ? 1.0f : 0.0f, 0.18f, ui::cssEase)), 14);
    ui::ring(p.list, area, theme.a.fade(ui::tween(ui::id(key, "ring"), s.writing ? 1.0f : 0.0f, 0.18f, ui::cssEase)), 14, 1.5f);
    if (ui::inputArea(key, area, s.prompt.data(), s.prompt.size(), "How she talks and what she cares about", 14, 12)) s.personality = startOf(s.prompt.data());
    s.writing = ImGui::IsItemActive();
    p.y = area.b() + 16;
    Rows rows(p);
    const bool sample = s.body == Body::Sample;
    const float change = ui::buttonWidth("Change");
    const Rect r = rows.row(sample ? "Sample figure" : hersShown() ? std::string(default_character::name) + "'s own look" : utf8(s.model.filename()),
                             sample || hersShown() ? "Swap it for your own model any time" : "Her model", change, 36);
    if (ui::button(ui::id("Change"), r, "Change")) s.body = Body::None;
    rows.end();
    p.beginFooter();
    if (p.main("Continue", !s.saving && !trimmed(s.prompt.data()).empty())) {
        s.characterError.clear();
        s.saving = true; // Goes on when she is saved.
    }
}
void bodyStep(Page& p) {
    if (awake()) return who(p);
    const bool loading = s.body == Body::Loading;
    p.heading("Give her a body", !s.options.hers.empty() ? "Use your own 3D model, or keep the one she came with." : s.installed ? "compAInion comes without a character, so bring your own 3D model." : "The code comes without a character, so bring your own 3D model.");
    const Rect box{p.x, p.y, full, 176};
    const Id key = ui::id("drop");
    const ui::Hit h = ui::hit(key, box, "Drop a model here, or choose one", !loading);
    const float lit = ui::tween(ui::id(key, "h"), h.hovered || s.dropping ? 1.0f : 0.0f, 0.18f, ui::cssEase);
    ui::fill(p.list, box, theme.aSoft.fade(lit), 22);
    { // A dashed line around the box.
        const Color edge = lerp(theme.fg.fade(0.24f), theme.a, lit);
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
        p.list->PathLineTo(at);
        for (std::size_t i = 1; i < around.size();) {
            const ImVec2 to = around[i];
            const float length = std::hypot(to.x - at.x, to.y - at.y);
            if (length <= left) {
                left -= length;
                at = to;
                ++i;
                if (on) p.list->PathLineTo(at);
                continue;
            }
            at = {at.x + (to.x - at.x) * left / length, at.y + (to.y - at.y) * left / length};
            p.list->PathLineTo(at);
            if (on) p.list->PathStroke(edge.u32(), 1.5f);
            on = !on;
            left = on ? 5.0f : 4.0f;
        }
        p.list->PathClear();
    }
    if (h.focused) ui::focusRing(box, 22);
    const float top = box.cy() - 41;
    if (loading) spinner(p.list, box.cx(), top + 12, 24, theme.a);
    else fileIcon(p.list, box.cx(), top + 12, theme.a);
    const std::string label = loading ? "Loading " + utf8(s.wanted.filename()) : "Drop a model here, or choose one";
    const float room = std::min(340.0f, ui::textWidth(label, label14) + 1);
    ui::textIn(p.list, {box.cx() - room / 2, top + 36, room, 21}, label, label14, theme.fg);
    ui::textIn(p.list, {box.x, top + 65, box.w, 19.5f}, "GLB, glTF or VRM", ui::regular13, theme.dim, ui::Align::Center);
    p.y = box.b();
    if (!s.wrongFile.empty()) {
        p.y += 12;
        p.problem("That file won't work", s.wrongFile + s.wrongWhy);
    }
    p.beginFooter();
    static const std::string keep = std::string("Keep ") + default_character::name;
    if (p.quiet(s.options.hers.empty() ? "Use the sample figure" : keep.c_str(), !loading)) take(s.options.hers.empty() ? s.options.sample : s.options.hers);
    if (!loading && (h.clicked || std::exchange(s.enter, false))) choose();
}

void meter(ImDrawList* list, const Rect& r) {
    s.meter.advance(ui::dt());
    const float spacing = (r.w - 12) / 31;
    const Color quietDot = ui::rgb(0xfaf8f9);
    for (int c = 0; c < MicrophoneMeter::columns; ++c) {
        const float side = std::clamp(static_cast<float>(std::min(c, 31 - c)) / 7, 0.0f, 1.0f), edge = 0.25f + 0.75f * side * side * (3 - 2 * side);
        const float reach = 0.16f + 3.18f * std::clamp(s.meter.level(c), 0.0f, 1.0f) * edge;
        for (int row = -3; row <= 3; ++row) {
            const float light = std::clamp(reach - static_cast<float>(std::abs(row)), 0.0f, 1.0f);
            ui::circle(list, r.x + 6 + spacing * static_cast<float>(c), r.cy() + 11 * static_cast<float>(row), 2 + 1.7f * light, (light > 0.02f ? theme.a : quietDot).fade(edge * (0.16f + 0.84f * light)));
        }
    }
}

} // namespace

// Parts of the steps that change Studio's own settings.
struct FirstStartSteps {
    static VoiceControls* voice(TuningPanel& t) { return t.frame_.voice; }
    static DesktopPresentation& desktop(TuningPanel& t) { return t.desktopDraft_; }
    static std::string talkKey(TuningPanel& t) { return voice(t) ? TuningPanel::bindingText(voice(t)->talkShortcut) : "V"; }

    static void ears(Page& p) {
        TuningPanel& t = p.t;
        VoiceControls* v = voice(t);
        p.heading("Let her hear you", "Your voice is turned into text here, on this PC.");
        if (!v) return;
        const bool always = v->talkMode == 0;
        const std::string chord = talkKey(t), here = chord.substr(0, chord.find(" / ")); // The default has another one for Live.
        app.talking = false;
        if (!s.blocked.empty()) {
            const auto again = [] {
                s.blocked.clear();
                tell("ears 0");
                tell("ears 1");
            };
            if (s.blocked == "privacy") p.problem("Windows is blocking the microphone", "In Windows, open Settings, Privacy & security, Microphone, and turn on “Let desktop apps access your microphone”.", "Check again", again);
            else p.problem("The microphone didn't open", "It may be unplugged or used by another app. Plug it in or choose another one below, then check again.", "Check again", again);
        } else {
            const Rect box{p.x, p.y, full, 12 + 84 + 4 + 20 + 14};
            const ui::Hit h = ui::hit(ui::id("try the microphone"), box, "Hold to test the microphone", !always);
            ui::fill(p.list, box, theme.panel, 20);
            if (h.focused) ui::focusRing(box, 20);
            app.talking = h.held && !always;
            meter(p.list, {box.x + 16, box.y + 12, box.w - 32, 84});
            const Rect status{box.x + 16, box.y + 100, box.w - 32, 20};
            std::string says;
            if (s.listening && !(always && s.heard)) says = "Listening";
            else if (s.heard) says = s.heardText.empty() ? s.download < 1 ? "Your microphone works. She'll understand words after the download." : "Your microphone works" : "She heard: “" + s.heardText + "”";
            else if (always || (!s.preview && (!s.helper || !s.helper->running()))) says = always ? "Say something" : "She needs the voice packages to hear you";
            if (!says.empty()) ui::textIn(p.list, status, says, ui::regular13, theme.dim, ui::textWidth(says, ui::regular13) > status.w ? ui::Align::Left : ui::Align::Center);
            else {
                const std::string_view from = "Hold ", to = " or press here, and say something";
                const float a = ui::textWidth(from, ui::regular13) + 2, b = ui::keysWidth(here), c = ui::textWidth(to, ui::regular13);
                const float left = status.cx() - (a + b + 2 + c) / 2;
                ui::textIn(p.list, {left, status.y, a, status.h}, from, ui::regular13, theme.dim);
                ui::keys(p.list, left + a, status.cy(), here);
                ui::textIn(p.list, {left + a + b + 2, status.y, c + 1, status.h}, to, ui::regular13, theme.dim);
            }
            p.y = box.b();
        }
        p.y += 12;
        Rows rows(p);
        {
            s.microphoneNames.clear();
            int chosen = 0;
            for (const auto& [index, name] : v->microphones) {
                if (index == v->microphone) chosen = static_cast<int>(s.microphoneNames.size());
                s.microphoneNames.push_back(name);
            }
            const Rect r = rows.row("Microphone", {}, 210, 36);
            if (ui::select(ui::id("Microphone"), r, s.microphoneNames, chosen, "Microphone")) {
                v->microphone = v->microphones[static_cast<std::size_t>(chosen)].first;
                changed(t);
            }
        }
        {
            static const std::array<std::string, 2> names{"While I hold a key", "Always"};
            const float width = ui::segmentsWidth(names);
            int mode = always ? 1 : 0;
            if (ui::segments(ui::id("She listens"), rows.row("She listens", {}, width, 36), names, mode, false, "She listens")) {
                v->talkMode = mode ? 0 : 1;
                changed(t);
            }
        }
        const ui::Fold fold = ui::beginFold(ui::id("talk key"), p.y, !always, full, p.x);
        if (fold.visible) {
            constexpr int recording = 9001;
            const bool now = t.recordingId_ == recording;
            const float width = ui::shortcutWidth(chord, now);
            const Rect r = rows.row("Talk key", "Works in every app", width, 36);
            bool cleared = false;
            const bool clicked = ui::shortcutButton(ui::id("Talk key"), r.r(), r.y, chord, now, false, &cleared, "Talk key");
            if (t.recordShortcut(recording, "Talk key", v->talkShortcut, t.voiceConflicts(1), false, clicked)) changed(t);
        }
        p.y = ui::endFold(fold, p.y);
        if (s.download < 1) rows.download(true);
        rows.end();
        p.beginFooter();
        if (p.main("Continue")) next(t);
    }
    static void changed(TuningPanel& t) {
        s.heard = false;
        s.heardText.clear();
        s.blocked.clear();
        if (!s.preview) StudioUi::saveVoice(t);
    }

    static void hands(Page& p) {
        if (VoiceControls* v = voice(p.t); v && !std::exchange(s.handsLoaded, true) && !s.preview && s.reached > indexOf(Step::Hands)) {
            s.screen = v->screenAccess;
            s.clipboard = v->clipboardAccess;
            s.apps = v->backgroundControl;
            s.disk = v->fullDiskAccess;
            s.automatic = v->desktopPermissions == 1;
        }
        p.heading("What may she do?", "Start small if you like. All of this is in Settings, under Permissions.");
        Rows rows(p);
        rows.toggle("See your screen", "Only when you ask her to look", s.screen);
        rows.toggle("Read your clipboard", "Text, images and files you copied", s.clipboard);
        rows.toggle("Use your apps", "Click and type in windows you allow", s.apps);
        rows.toggle("Files on the whole computer", s.disk ? "She can read and change files anywhere" : "Off: only her own workspace folder", s.disk);
        rows.end();
        p.y += 12;
        Rows more(p);
        static const std::array<std::string, 2> names{"Ask me", "Just do it"};
        int mode = s.automatic ? 1 : 0;
        const float width = ui::segmentsWidth(names);
        if (ui::segments(ui::id("Before she acts"), more.row("Before she acts", s.automatic ? "She edits files and runs commands without asking" : "She shows you what she wants to do first", width, 36), names, mode, false, "Before she acts")) {
            s.automatic = mode == 1;
            s.asked = 0;
        }
        more.end();
        p.beginFooter();
        if (p.main("Continue")) next(p.t);
    }
    static void saveHands(TuningPanel& t) {
        VoiceControls* v = voice(t);
        if (!v || s.preview) return;
        v->screenAccess = s.screen;
        v->clipboardAccess = s.clipboard;
        StudioUi::saveVoice(t);
        studio::attempt(t, [&] {
            if (v->backgroundControl != s.apps) v->setBackgroundControl(s.apps);
            if (v->fullDiskAccess != s.disk) v->setFullDiskAccess(s.disk);
            v->setDesktopPermissions(s.automatic ? 1 : 0);
        });
    }

    static int look(TuningPanel& t) { return desktop(t).card.enabled ? 2 : desktop(t).cornerPeek ? 1 : 0; }
    static void home(Page& p) {
        static constexpr const char* notes[]{"She stands on your taskbar.", "Her portrait sits in a corner, with no window around it.", "A small framed window you can drag anywhere."};
        auto& d = desktop(p.t);
        int now = look(p.t);
        p.heading("Where should she live?", notes[now]);
        if (ui::segments(ui::id("Show her as"), {p.x, p.y, full, 36}, looks, now, true, "Show her as")) {
            d.cornerPeek = now == 1;
            d.card.enabled = now == 2;
        }
        p.y += 48;
        Rows rows(p);
        const ui::Fold fold = ui::beginFold(ui::id("corner"), p.y, now > 0, full, p.x);
        if (fold.visible) {
            const Rect r = rows.row("Corner", corners[static_cast<std::size_t>(std::clamp(d.corner, 0, 3))], 84, 52);
            ui::fill(p.list, r, theme.controlRest, 12);
            for (int i = 0; i < 4; ++i) {
                const Rect cell{r.x + 4 + 40 * static_cast<float>(i % 2), r.y + 4 + 24 * static_cast<float>(i / 2), 36, 20};
                const Id key = ui::id(corners[static_cast<std::size_t>(i)]);
                const ui::Hit h = ui::hit(key, cell, corners[static_cast<std::size_t>(i)]);
                const Color rest = theme.controlHover.fade(ui::tween(ui::id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.18f, ui::cssEase));
                ui::fill(p.list, cell, rest, 8);
                ui::fill(p.list, cell, theme.a.fade(ui::tween(ui::id(key, "on"), d.corner == i ? 1.0f : 0.0f, 0.18f, ui::cssEase)), 8);
                if (h.focused) ui::focusRing(cell, 8);
                if (h.clicked) d.corner = i;
            }
        }
        p.y = ui::endFold(fold, p.y);
        rows.toggle("Start with Windows", "She's there when you sign in", s.startup);
        rows.end();
        p.beginFooter();
        if (p.main("Continue")) next(p.t);
    }
    static void saveHome(TuningPanel& t) {
        if (s.preview) return;
        t.saveDesktopDraft(false, true);
        if (!t.desktopSettingsError_.empty()) t.reportStatus(std::exchange(t.desktopSettingsError_, {}));
        if (!s.options.trial) studio::attempt(t, [] { if (startupRegistered(true) != s.startup) setStartupRegistered(s.startup); });
    }

    static void ready(Page& p) {
        const bool keys = hasKeys();
        p.heading(keys ? "She's all yours" : "Almost there", keys ? "Three things worth remembering." : s.options.website ? "She can't answer until you sign in." : "She can move around, but she can't answer until you add your DeepSeek and Fish Audio keys.");
        Rows rows(p);
        const auto shortcut = [&](std::string_view label, std::string_view hint, Shortcut chord) {
            const std::string text = shortcutName(chord);
            const float width = ui::keysWidth(text);
            const Rect r = rows.row(label, hint, width, 24);
            ui::keys(p.list, r.x, r.cy(), text);
        };
        VoiceControls* v = voice(p.t);
        if (v && v->talkMode == 0) rows.row("Just talk", "She's always listening");
        else {
            const std::string text = talkKey(p.t);
            const Rect r = rows.row("Talk to her", "Hold it while you speak", ui::keysWidth(text), 24);
            ui::keys(p.list, r.x, r.cy(), text);
        }
        shortcut("Back to Studio", "From anywhere, while she's on your desktop", desktop(p.t).openStudio);
        if (look(p.t) == 1 || desktop(p.t).peekMode()) shortcut("Hide or show her", {}, desktop(p.t).peek);
        else rows.row("Change your mind", "Every choice you made is in Settings");
        if (s.download < 1) rows.download(false);
        rows.end();
        p.beginFooter();
        if (keys) {
            if (p.main("Go Live")) finish(p.t, true);
            if (p.quiet("Open Studio")) finish(p.t, false);
        } else {
            if (p.main(s.options.website ? "Sign in" : "Add keys")) go(p.t, s.options.website ? Step::Connect : Step::Keys);
            if (!s.options.website && p.quiet("Go Live anyway")) finish(p.t, true);
        }
    }
    static void finish(TuningPanel& t, bool live) {
        leave(t);
        if (!s.preview) {
            FirstStartProgress done;
            done.done = true;
            studio::attempt(t, [&] { done.save(s.options.progress); });
        }
        end(live);
    }
    static void end(bool live) {
        const bool session = hasKeys() && fs::is_regular_file(projectPython(s.options.project));
        s.end = s.options.trial ? FirstStartUi::End::Quit : session ? FirstStartUi::End::Session : FirstStartUi::End::Studio;
        s.live = live;
        s.endedAt = ui::now();
    }

    // ----- Her side of the window --------------------------------------------------------------------
    struct Shot { Place place; Rect canvas; View view; };
    static Rect screenFor(float W, float H) {
        const Rect room{0, 0, W - 520, H};
        if (s.step != Step::Home) return room;
        const float w = std::min(room.w - 110, (H - 190) * 1.6f), h = w / 1.6f;
        return {(room.w - w) / 2 + 8, (H - h) / 2 + 18, w, h};
    }
    static void stageHer(TuningPanel& t, bool& portrait) {
        const auto [W, H] = ui::screen();
        const Rect want = screenFor(W, H);
        const Id key = ui::id(0u, "first stage");
        const auto follow = [&](std::string_view part, float to) { return ui::tween(ui::id(key, part), to, 0.45f); };
        s.scene.screen = {follow("x", want.x), follow("y", want.y), follow("w", want.w), follow("h", want.h)};
        const bool home = s.step == Step::Home;
        s.scene.desk = ui::tween(ui::id(key, "desk"), home ? 1.0f : 0.0f, 0.4f);
        s.scene.awake = ui::tween(ui::id(key, "awake"), awake() && !asleep() ? 1.0f : 0.0f, 1.6f);
        const float light = ui::tween(ui::id(key, "light"), awake() && !asleep() ? 1.0f : 0.0f, 1.6f, ui::cssEase);
        s.scene.brightness = own() ? 1 : 0.42f + 0.58f * light;
        s.scene.saturation = own() ? 1 : 0.6f + 0.4f * light;

        const Place place = !home ? Place::Room : look(t) == 0 ? Place::Figure : Place::Portrait;
        // Another place is only shown once she has faded out of this one.
        const bool cut = place != s.place, body = own() ? awake() : true;
        const float there = ui::tween(ui::id(key, "her"), cut || !body ? 0.0f : 1.0f, cut ? 0.24f : 0.22f);
        const bool swapped = cut && (there <= 0.001f || ui::still);
        if (swapped) s.place = place;
        s.scene.shown = there;
        portrait = s.place == Place::Portrait;
        s.scene.canvas = s.place == Place::Room ? Rect{0, 0, W - 520, H} : s.scene.screen;
        const float m = want.w / 1440;
        const View view = s.place == Place::Figure ? View{0.15f, 0.02f, 1.3f, 0.5f, 0.55f, -1 + 1 / 1.3f + 2 * 58 * m / want.h}
            : View{0.18f, 0.03f, 0.82f, 0.69f, 0.02f, 0};
        const auto same = [](const View& a, const View& b) { return a.yaw == b.yaw && a.pitch == b.pitch && a.distance == b.distance && a.height == b.height && a.x == b.x && a.y == b.y; };
        if (!s.aimed || !same(*s.aimed, view)) {
            stage.aim(view, swapped || !s.aimed || (own() && there <= 0.01f));
            s.aimed = view;
        }
    }
    static Rect portraitBox(TuningPanel& t, float& headroom) {
        auto& d = desktop(t);
        const Rect& screen = s.scene.screen;
        const float m = screen.w / 1440;
        const bool card = d.card.enabled;
        const float margin = card ? static_cast<float>(DesktopOverlay::cardMargin(d.card)) * m : 0;
        const float across = card ? static_cast<float>(d.card.size) * m + 2 * margin : static_cast<float>(d.size) * m;
        const float gap = 24 * m - margin;
        const auto layout = DesktopOverlay::previewLayout(t.window_, d);
        headroom = across * static_cast<float>(layout.headroom) / static_cast<float>(std::max(1, layout.size));
        const bool right = d.corner % 2 == 1, bottom = d.corner >= 2;
        return {right ? screen.r() - across - gap : screen.x + gap, bottom ? screen.b() - 52 * m - across - (card ? gap : 0) : screen.y + gap, across, across};
    }
    static void monitor(TuningPanel& t, bool portrait) {
        const float desk = s.scene.desk;
        if (desk <= 0) return;
        const Rect& r = s.scene.screen;
        const float m = r.w / 1440;
        auto* list = ui::beginLayer("##first monitor", r.grow(12), false);
        for (int i = 0; i < 3; ++i) {
            const float size = 24 * m, x = r.cx() - (3 * size + 24 * m) / 2 + static_cast<float>(i) * (size + 12 * m);
            ui::fill(list, {x, r.b() - 26 * m - size / 2, size, size}, ui::rgb(std::array{0xff7aa8u, 0xffe08au, 0x5fb98au}[static_cast<std::size_t>(i)]).fade(desk), 7 * m);
        }
        if (portrait && t.cornerPreviewTexture_) {
            auto shownAs = desktop(t);
            shownAs.thoughtBubble.enabled = false; // Her line here is the setup's own.
            const auto layout = DesktopOverlay::previewLayout(t.window_, shownAs);
            t.cornerPreviewRequest_.emplace(TuningPanel::CornerPreviewRequest{shownAs, layout.size, layout.headroom});
            float headroom = 0;
            const Rect box = portraitBox(t, headroom);
            const auto a = static_cast<int>(std::lround(255 * s.scene.shown));
            list->AddCallback([](const ImDrawList*, const ImDrawCmd*) { glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }, nullptr);
            list->AddImage(static_cast<ImTextureID>(t.cornerPreviewTexture_), {box.x, box.y - box.w * static_cast<float>(layout.headroom) / static_cast<float>(layout.size)}, box.max(), {0, 1}, {1, 0}, IM_COL32(a, a, a, a));
            list->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
        }
        const Color black = theme.bg.fade(desk);
        ui::cornerOutside(list, r.x, r.y, 26, 0, black);
        ui::cornerOutside(list, r.r() - 26, r.y, 26, 1, black);
        ui::cornerOutside(list, r.r() - 26, r.b() - 26, 26, 2, black);
        ui::cornerOutside(list, r.x, r.b() - 26, 26, 3, black);
        ui::outline(list, r, black, 26, 10, 0);
        ui::endLayer();
    }
    static void logo();
    static void bubble(TuningPanel& t, bool portrait);
    static void topBar(TuningPanel& t);
    static void panel(TuningPanel& t);
    static void askCard();
    static void later(TuningPanel& t);
    static void hear(TuningPanel& t);
};

namespace {

void go(TuningPanel& t, Step step) {
    if (step == s.step) return;
    leave(t);
    s.step = step;
    s.reached = std::max(s.reached, indexOf(step));
    if (step == Step::Parts && s.checked >= 4 && !partsReady()) startParts();
    if (step == Step::Hands) s.handsAt = ui::now();
    if (step == Step::Ears && !s.preview && s.checked == 0 && !s.helper) startParts();
    if (own() && awake() && !(s.options.website && step == Step::Connect) && !std::exchange(s.connected, true)) { // Signing in wakes her itself.
        s.cue = FirstStartUi::Cue{FirstStartUi::Pose::Wake, 0.7f};
        s.restAt = ui::now() + 3.1;
    }
    if (awake() && step == Step::Ears) s.cue = FirstStartUi::Cue{FirstStartUi::Pose::Listen, 0.8f};
    if (awake() && step == Step::Ready) s.cue = FirstStartUi::Cue{FirstStartUi::Pose::Rest, 0.8f};
    rememberQuietly(t);
}
// Saves what was chosen on the step that is being left.
void leave(TuningPanel& t) {
    if (s.step == Step::Connect) app.account.cancel(); // Unless it is connected.
    if (s.step == Step::Ears) app.talking = false;
    if (s.step == Step::Hands) FirstStartSteps::saveHands(t);
    if (s.step == Step::Home) FirstStartSteps::saveHome(t);
    if ((s.step == Step::You || s.step == Step::Body) && !s.preview) tell("name " + yourName());
}

// ----- The logo, before she has a body -------------------------------------------------------------
struct Mascot {
    float x = 0, y = 0, fill = 0, squash = 0, speed = 0;
    std::array<float, 7> eye{0, -1.75f, 0, 0, 0, 1.75f, 2.5f};
    Mood mood = Mood::Open;
    double blinkAt = 3;
};
Mascot mascot;

} // namespace

void FirstStartSteps::logo() {
    const bool blank = own() && !awake();
    const Id key = ui::id(0u, "first logo");
    const float there = ui::tween(key, blank ? 1.0f : 0.0f, blank ? 0.25f : 0.45f, {}, 1);
    if (there <= 0) return;
    const auto [W, H] = ui::screen();
    const bool small = s.step == Step::Home;
    const float size = small ? 120 * s.scene.screen.w / 1440 + 40 : 230.0f;
    const float cx = small ? s.scene.screen.cx() : (W - 520) / 2, top = small ? s.scene.screen.cy() - 60 : H / 2 - 96;
    const bool broken = s.step == Step::Parts && s.checked >= 4 && !partsReady();
    const bool refused = s.step == Step::Keys && std::ranges::any_of(s.keys, [](const KeyState& k) { return k.text[0] && k.askAt < 0 && k.check.result() == KeyCheck::Result::Bad; });
    const Mood mood = s.body == Body::Loading ? Mood::Shut : broken || refused ? Mood::Sad : Mood::Open;
    const float level = s.body == Body::Loading ? 1.0f : s.step == Step::Hello ? 0.12f : s.step == Step::Parts ? 0.12f + 0.09f * static_cast<float>(s.checked) : s.step == Step::Keys ? 0.55f : 0.8f;
    Mascot& it = mascot;
    const float dt = ui::dt();
    const double now = ui::now();
    const auto ease = [&](float rate) { return ui::still ? 1.0f : 1 - std::exp(-rate * dt); };
    if (mood != it.mood) {
        it.mood = mood;
        it.speed += 1.8f;
    }
    for (int i = 0; i < 4; ++i) {
        it.speed += (-it.squash * 190 - it.speed * 11) * dt / 4;
        it.squash += it.speed * dt / 4;
    }
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float dx = mouse.x - cx, dy = mouse.y - (top + size / 2), gap = std::max(std::hypot(dx, dy), 1.0f), reach = mouse.x < -500 ? 0 : std::min(1.0f, gap / 180);
    it.x += (dx / gap * reach * 2.1f - it.x) * ease(9);
    it.y += (dy / gap * reach * 1.7f - it.y) * ease(9);
    it.fill += (level - it.fill) * ease(7);
    static std::minstd_rand random{7};
    if (now > it.blinkAt + 0.17) it.blinkAt = now + std::uniform_real_distribution(2.2, 5.4)(random);
    const float lid = !ui::still && mood == Mood::Open && now > it.blinkAt ? static_cast<float>(std::abs(std::cos((now - it.blinkAt) / 0.17 * IM_PI))) : 1;
    static constexpr std::array<float, 7> openEye{0, -1.75f, 0, 0, 0, 1.75f, 2.5f}, shutEye{-1.9f, -0.4f, 0, 1.9f, 1.9f, -0.4f, 1.4f}, sadEye{-1.5f, 0.9f, 0, 0.1f, 1.5f, -0.8f, 1.8f};
    const auto& eyeTo = mood == Mood::Shut ? shutEye : mood == Mood::Sad ? sadEye : openEye;
    for (std::size_t i = 0; i < it.eye.size(); ++i) it.eye[i] += (eyeTo[i] - it.eye[i]) * ease(16);

    auto* list = ui::beginLayer("##first logo", {cx - size, top - size / 2, size * 2, size * 2}, false);
    const ui::Group all(list, there < 1);
    const float unit = size / 24, left = cx - size / 2, time = ui::still ? 0 : static_cast<float>(std::fmod(now, 1000.0));
    const float squash = ui::still ? 0 : std::clamp(it.squash, -0.16f, 0.16f), wide = 1 - squash * 0.7f, tall = 1 + squash;
    const float ground = 22.5f + std::sin(time * 2.1f) * 0.22f - std::max(0.0f, squash) * 14;
    const auto at = [&](float qx, float qy) { return ImVec2(left + ((qx - 12) * wide + 12) * unit, top + ((qy - 22.5f) * tall + ground) * unit); };
    auto outline = markOutline({0, 0}, 24);
    for (ImVec2& p : outline) p = at(p.x, p.y);
    list->AddConcavePolyFilled(outline.data(), static_cast<int>(outline.size()), ui::rgb(0x3a2430).u32());
    const float surface = 23.4f - it.fill * 23, swell = 0.55f * std::clamp(std::min(it.fill * 12, (1 - it.fill) * 12), 0.0f, 1.0f);
    fillBelow(list, outline, [&](float px) {
        const float qx = ((px - left) / unit - 12) / wide + 12;
        return at(qx, surface + std::sin(qx * 0.62f + time * 5.2f) * swell).y;
    }, theme.a);
    for (int i = 0; i < 2; ++i) {
        const float side = i ? -1.0f : 1.0f, ex = (i ? 15.15f : 8.85f) + it.x, ey = 11.6f + it.y, thick = it.eye[6] * unit;
        const auto point = [&](std::size_t n) { return at(ex + it.eye[n] * side, ey + it.eye[n + 1] * lid); };
        const ImVec2 a = point(0), b = point(2), c = point(4);
        list->PathLineTo(a);
        for (int k = 1; k <= 12; ++k) {
            const float f = static_cast<float>(k) / 12, u = 1 - f;
            list->PathLineTo({u * u * a.x + 2 * u * f * b.x + f * f * c.x, u * u * a.y + 2 * u * f * b.y + f * f * c.y});
        }
        list->PathStroke(IM_COL32_WHITE, thick);
        for (const ImVec2 end : {a, c}) list->AddCircleFilled(end, thick / 2, IM_COL32_WHITE, 32);
    }
    all.end(blank ? 1 : 1 + 0.25f * (1 - there), {cx, top + size / 2}, {}, there);
    ui::endLayer();
}

// ----- What she says -------------------------------------------------------------------------------
void FirstStartSteps::bubble(TuningPanel& t, bool portrait) {
    static std::string shown;
    static double changedAt = 0, openedAt = 0;
    static bool wasOpen = false;
    std::string words = s.step == Step::Home ? std::array{"Room to stretch", "Cosy in here", "Do I look framed?"}[static_cast<std::size_t>(look(t))] : line();
    const bool settled = s.scene.shown > 0.99f || (own() && !awake());
    const bool open = app.uncovered && settled && !words.empty() && s.end == FirstStartUi::End::None;
    const Id key = ui::id(0u, "first bubble");
    if (open && shown != words) {
        shown = words;
        changedAt = ui::now();
    }
    if (open && !wasOpen) {
        openedAt = ui::now();
        for (int i = 0; i < 3; ++i) ui::resetMotion(ui::id(key, i));
    }
    wasOpen = open;
    const ui::Shown state = ui::presence(key, open, 0.2f, 380, 22);
    if (!state.draw || shown.empty()) return;
    const auto [W, H] = ui::screen();
    const bool blank = own() && !awake();
    const Rect& canvas = s.scene.canvas;
    const Figure her = stage.figure();
    ImVec2 at = her.head;
    float away = s.place == Place::Figure ? 34.0f : s.body == Body::Sample ? 128.0f : 74.0f; // The sample's head is a ball.
    if (blank) {
        at = {canvas.cx(), canvas.y + (s.step == Step::Home ? canvas.h / 2 - 100 : canvas.h / 2 - 130)};
        away = 92;
    } else if (portrait) {
        float headroom = 0;
        const Rect box = portraitBox(t, headroom);
        at = {box.cx(), box.y + 0.12f * box.h};
        away = 0.36f * box.w;
    }
    const bool left = at.x >= 330;
    float x = std::min(W - 60, at.x + (left ? -away : away));
    const float y = std::max(136.0f, at.y + (s.place == Place::Figure && !blank ? 4.0f : 26.0f));
    const ui::Type type{ui::Face::Serif, 21, 26.25f};
    const float width = std::ceil(ui::textWidth(shown, type)) + 40;
    if (left) x = std::max(x, canvas.x + 16 + width); // A long line stays inside the scene.
    const Rect pill{left ? x - width : x, y - 46.25f, width, 46.25f};
    auto* list = ui::beginLayer("##first bubble", pill.grow(40), false);
    const auto pop = [&](const Rect& r, int order, auto&& draw) {
        const float since = static_cast<float>(ui::now() - openedAt) - 0.1f * static_cast<float>(order);
        const float amount = state.leaving ? 1.0f : ui::spring(ui::id(key, order), since >= 0 || ui::still ? 1.0f : 0.0f, 380, 22, 0);
        const float alpha = std::clamp(amount, 0.0f, 1.0f) * (state.leaving ? state.amount : 1);
        const ui::Group group(list, alpha < 0.98f);
        draw();
        group.end(0.4f + 0.6f * amount, {r.cx(), r.cy()}, {}, alpha < 0.98f ? alpha : 1);
    };
    const Color white{1, 1, 1, 1};
    const Rect tiny{left ? x + 18 : x - 28, y + 10, 10, 10}, dot{left ? x - 8 : x - 12, y - 8, 20, 20};
    pop(tiny, 0, [&] { ui::circle(list, tiny.cx(), tiny.cy(), 5, white); });
    pop(dot, 1, [&] { ui::circle(list, dot.cx(), dot.cy(), 10, white); });
    pop(pill, 2, [&] {
        ui::fill(list, pill, white, pill.h / 2);
        const float arrive = ui::still ? 1 : ui::ease(std::min(1.0f, static_cast<float>(ui::now() - changedAt) / 0.3f));
        ui::textIn(list, {pill.x + 20, pill.y + 8 * (1 - arrive), pill.w, pill.h}, shown, type, Color{0, 0, 0, arrive});
    });
    ui::endLayer();
}

// ----- Frame ---------------------------------------------------------------------------------------
void FirstStartSteps::topBar(TuningPanel& t) {
    const auto [W, H] = ui::screen();
    windowBorder();
    WindowFrame::Layout chrome;
    {
        const Rect box{0, 0, 24 + 24 + 10 + ui::textWidth("compAInion", ui::medium14) + 20, 60};
        auto* list = ui::beginLayer("##bar left", box, false);
        notch(list, box, ImDrawFlags_RoundCornersBottomRight, false, true);
        ui::cornerOutside(list, 9.5f, 60, 22, 0, theme.bg);
        ui::icon(list, Icon::Logo, 36, 30, 24, theme.a);
        ui::textIn(list, {58, 0, 200, 60}, "compAInion", ui::medium14, theme.fg);
        ui::endLayer();
    }
    {
        std::vector<Step> tabs;
        float width = 24;
        for (const Step step : steps())
            if (const char* name = tabNames[static_cast<std::size_t>(step)]) {
                tabs.push_back(step);
                width += ui::textWidth(name, ui::medium13) + 28;
            }
        const Rect box{(W - width) / 2, 0, width, 60};
        auto* list = ui::beginLayer("##bar middle", box);
        notch(list, box, ImDrawFlags_RoundCornersBottom, true, true);
        float x = box.x + 12;
        std::vector<Rect> boxes;
        for (const Step step : tabs) {
            const float w = ui::textWidth(tabNames[static_cast<std::size_t>(step)], ui::medium13) + 28;
            boxes.push_back({x, 12, w, 36});
            x += w;
        }
        const Id pill = ui::id("step pill");
        const auto here = std::ranges::find(tabs, s.step);
        const ui::Shown on = ui::presence(pill, here != tabs.end(), 0.15f);
        if (here != tabs.end()) {
            const Rect& to = boxes[static_cast<std::size_t>(here - tabs.begin())];
            const Rect now{ui::spring(ui::id(pill, "x"), to.x), 12, ui::spring(ui::id(pill, "w"), to.w), 36};
            ui::fill(list, now, theme.fg.fade(std::clamp(on.amount, 0.0f, 1.0f)), 12);
        } else {
            ui::resetMotion(ui::id(pill, "x"));
            ui::resetMotion(ui::id(pill, "w"));
        }
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            const char* name = tabNames[static_cast<std::size_t>(tabs[i])];
            const std::size_t at = indexOf(tabs[i]);
            const bool open = at <= s.reached && (!own() || awake() || at <= indexOf(Step::Body)) && (!s.options.website || signedIn() || at <= indexOf(Step::Connect)) && s.body != Body::Loading;
            const Id key = ui::id(name);
            const ui::Hit h = ui::hit(key, boxes[i], name, open);
            const Color rest = open ? theme.fg : theme.dim.fade(0.7f);
            ui::textIn(list, boxes[i], name, ui::medium13, lerp(rest, theme.bg, ui::tween(ui::id(key, "on"), tabs[i] == s.step ? 1.0f : 0.0f, 0.2f, ui::swift)), ui::Align::Center);
            if (h.focused) ui::focusRing(boxes[i], 12);
            if (h.clicked) go(t, tabs[i]);
            chrome.controls.push_back(pixelsOf(boxes[i]));
        }
        ui::endLayer();
    }
    {
        const float finish = ui::textWidth("Finish later", ui::medium13) + 24, width = 12 + finish + 8 + 116 + 14;
        const Rect box{W - width, 0, width, 60}, r{box.x + 12, 12, finish, 36};
        auto* list = ui::beginLayer("##bar right", box);
        notch(list, box, ImDrawFlags_RoundCornersBottomLeft, true, false);
        ui::cornerOutside(list, W - 9.5f - 22, 60, 22, 1, theme.bg);
        const Id key = ui::id("Finish later");
        const ui::Hit h = ui::hit(key, r, "Finish later", s.body != Body::Loading);
        const float on = ui::tween(ui::id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.18f, ui::cssEase);
        ui::fill(list, r, theme.controlRest.fade(on), 12);
        ui::textIn(list, r, "Finish later", ui::medium13, lerp(theme.dim, theme.fg, on), ui::Align::Center);
        if (h.focused) ui::focusRing(r, 12);
        if (h.clicked) s.later = true;
        chrome.controls.push_back(pixelsOf(r));
        windowButtons(t.window_, t.windowFrame_, list, r.r() + 8, chrome);
        ui::endLayer();
    }
    chrome.height = static_cast<int>(60 * ui::scale());
    chrome.covered = s.later || ui::anyPopover();
    if (t.windowFrame_) t.windowFrame_->setLayout(std::move(chrome));
}

void FirstStartSteps::panel(TuningPanel& t) {
    const auto [W, H] = ui::screen();
    const bool open = app.uncovered && s.end == FirstStartUi::End::None;
    const float there = ui::tween(ui::id(0u, "first panel"), open ? 1.0f : 0.0f, 0.5f, {}, 0);
    if (there <= 0) return;
    const Rect box{W - 58 - 440, 76, 440, H - 100};
    auto* list = ui::beginLayer("##first panel", box, open);
    const ui::Group all(list, there < 1);
    ui::panel(list, box);
    // The old step fades out before the new one comes in.
    const double now = ui::now();
    if (s.shown != s.step && s.leftAt < 0) s.leftAt = now;
    if (s.leftAt >= 0 && (now - s.leftAt >= 0.12 || ui::still)) {
        s.shown = s.step;
        s.steppedAt = now;
        s.leftAt = -1;
        s.enter = s.writing = false;
        s.focusField = true;
    }
    const float out = s.leftAt >= 0 ? static_cast<float>((now - s.leftAt) / 0.12) : 0;
    const float in = ui::still ? 1 : ui::ease(std::min(1.0f, static_cast<float>(now - s.steppedAt) / 0.35f));
    float& height = s.heights[static_cast<std::size_t>(s.shown)];
    const bool measured = height > 0;
    const float top = std::round(box.y + 32 + std::max(0.0f, (box.h - 64 - height) / 2));
    const float alpha = measured ? in * (1 - out) : 0;
    const ui::Group step(list);
    ImGui::PushID(static_cast<int>(s.shown));
    Page p{t, list, box.x + 36, top};
    switch (s.shown) {
    case Step::Hello: hello(p); break;
    case Step::Connect: connect(p); break;
    case Step::You: you(p); break;
    case Step::Parts: parts(p); break;
    case Step::Keys: keysStep(p); break;
    case Step::Body: bodyStep(p); break;
    case Step::Ears: ears(p); break;
    case Step::Hands: hands(p); break;
    case Step::Home: home(p); break;
    case Step::Ready: ready(p); break;
    }
    ImGui::PopID();
    height = p.y + 44 - top;
    step.end(1, {}, {0, 14 * (1 - in) - 8 * out}, alpha);
    all.end(1, {}, {(open ? 40.0f : 60.0f) * (1 - there), 0}, there);
    ui::endLayer();
    s.enter = false; // Nothing took it.
}

// How she asks before doing something. Only for trying it.
void FirstStartSteps::askCard() {
    const bool open = s.step == Step::Hands && !s.automatic && !s.asked && ui::now() - s.handsAt > 0.35 && app.uncovered && s.end == FirstStartUi::End::None;
    const ui::Shown state = ui::presence(ui::id(0u, "ask card"), open, 0.18f);
    if (!state.draw) return;
    const auto [W, H] = ui::screen();
    const float words = 21 + 2 + 18.75f;
    const Rect box{(W - 520 - 380) / 2, H - 48 - words - 32, 380, words + 32};
    auto* list = ui::beginLayer("##ask card", box, open);
    const ui::Group all(list, state.amount < 0.99f);
    ui::panel(list, box, 22);
    ui::text(list, box.x + 16, box.y + 16, "Open Spotify", label14, theme.fg);
    ui::text(list, box.x + 16, box.y + 39, "This is how she asks. Try it.", hint12, theme.dim);
    const float allow = ui::buttonWidth("Allow"), deny = ui::buttonWidth("Deny"), y = box.cy() - 18;
    if (ui::button(ui::id("Allow"), {box.r() - 16 - allow, y, allow, 36}, "Allow", Tone::Accent)) s.asked = 1;
    if (ui::button(ui::id("Deny"), {box.r() - 16 - allow - 12 - deny, y, deny, 36}, "Deny")) s.asked = 2;
    all.end(1, {}, {0, (state.leaving ? 12.0f : 20.0f) * (1 - state.amount)}, state.amount < 0.99f ? std::clamp(state.amount, 0.0f, 1.0f) : 1);
    ui::endLayer();
}

void FirstStartSteps::later(TuningPanel& t) {
    const bool closes = s.options.website && !signedIn(); // Studio needs the account too.
    const std::string_view about = s.options.signIn ? "She needs your account to talk. You can sign in the next time you open the app."
        : "Your choices so far are saved. Setup continues from this step the next time you open the app.";
    const std::string_view stop = closes ? "Close compAInion" : "Go to Studio";
    const ui::Type title{ui::Face::Serif, 32, 40};
    const float words = ui::paragraph(nullptr, 0, 0, 336, about, body14, theme.dim);
    Modal m = beginModal("Finish later", s.later, 400, 32 + 40 + 10 + words + 24 + 44 + 32);
    if (!m.draw) return;
    if (m.dismissed) s.later = false;
    const float x = m.box.x + 32, y = m.box.b() - 76;
    ui::text(m.list, x, m.box.y + 32, "Stop here for now?", title, theme.fg);
    ui::paragraph(m.list, x, m.box.y + 82, 336, about, body14, theme.dim);
    const float studioWidth = ui::textWidth(stop, ui::medium14) + 40, keep = ui::splitWidth("Keep going", ui::medium14, 24);
    if (ui::button(ui::id(stop), {x, y, studioWidth, 44}, stop, Tone::Quiet, Icon::None, true, ui::medium14)) {
        s.later = false;
        leave(t);
        rememberQuietly(t);
        if (closes) app.quit = true;
        else end(false);
    }
    if (ui::splitButton(ui::id("Keep going"), {x + studioWidth + 10, y, keep, 44}, "Keep going", ui::medium14, 24)) s.later = false;
    endModal(m);
}

// What the helper says.
void FirstStartSteps::hear(TuningPanel& t) {
    if (s.preview) {
        if (s.step != Step::Hello && s.step != Step::Connect) s.download = std::min(1.0f, s.download + ui::dt() * 0.05f);
        return;
    }
    const bool open = s.shown == Step::Ears && s.step == Step::Ears && s.end == FirstStartUi::End::None;
    if (s.helper && s.earsOpen != open && s.packages.value_or(false)) {
        s.earsOpen = open;
        // Before it listens: until the file is there, the helper takes it that she always does.
        if (const VoiceControls* v = voice(t); open && v && !fs::exists(v->settingsFile)) StudioUi::saveVoice(t);
        tell(open ? "ears 1" : "ears 0");
        s.listening = s.heard = false;
        s.blocked.clear();
        s.meter.clear();
    }
    if (!s.helper) return;
    for (const auto& said : s.helper->read()) {
        const std::string& what = said[0];
        const std::string value = said.size() > 1 ? said[1] : "";
        if (what == "packages") {
            s.packages = value == "ok";
            s.packagesBlocked = value == "blocked";
        }
        else if (what == "download") {
            s.download = std::clamp(static_cast<float>(std::atof(value.c_str())), s.download, 1.0f);
            if (s.download >= 1) s.downloading = false;
        } else if (what == "download failed") {
            s.downloadError = value;
            s.downloading = false;
        } else if (what == "microphones") {
            if (VoiceControls* v = voice(t)) {
                v->microphones.resize(std::min<std::size_t>(v->microphones.size(), 1)); // Keeps the Windows default.
                for (std::size_t i = 1; i < said.size(); ++i)
                    if (const auto at = said[i].find('='); at != std::string::npos) v->microphones.emplace_back(std::atoi(said[i].c_str()), said[i].substr(at + 1));
            }
        } else if (what == "level") {
            const float level = static_cast<float>(std::atof(value.c_str()));
            level < 0 ? s.meter.silence() : s.meter.add(level);
        } else if (what == "status") {
            s.listening = value == "Listening" || value == "Recording";
            if (s.listening && value == "Recording") s.heard = false;
        } else if (what == "heard" && open) {
            s.heard = true;
            s.heardText = value;
        } else if (what == "blocked" && open) {
            s.blocked = value;
            s.listening = false;
        } else if (what == "error") t.reportStatus(value);
    }
    if (!s.helper->running() && !s.packages) s.packages = false;
    // Resumed after the parts were already checked: the download carries on by itself.
    if (s.packages.value_or(false) && s.reached > indexOf(Step::Parts) && s.download < 1 && !s.downloading && s.downloadError.empty()) startDownload();
}

// ----- From outside --------------------------------------------------------------------------------
void FirstStartUi::begin(TuningPanel& t, const Options& options) {
    s = State{};
    s.options = options;
    s.active = true;
    s.preview = options.flow == Flow::Account;
    s.installed = fs::is_regular_file(options.project / "runtime" / "python" / "python.exe");
    s.steppedAt = ui::now();
    s.focusField = true;
    ui::smallest = {1240, 780};
    put(s.prompt, personalities[0].text);
    if (!options.hers.empty()) {
        std::error_code unreadable;
        const auto text = options.project / "tools" / "default-personality.txt";
        if (fs::is_regular_file(text, unreadable)) s.herText = trimmed(readPersonality(text).value_or(""));
        std::erase(s.herText, '\r');
        if (s.herText.size() >= s.prompt.size()) s.herText.clear(); // It wouldn't fit in the field.
    }
    t.desktopDraft_ = t.desktopPresentation_;
    // Push to talk is the calmer start. Someone who chose already keeps it.
    if (VoiceControls* v = t.frame_.voice; v && (s.preview || !fs::exists(v->settingsFile))) v->talkMode = 1;
    if (s.preview) {
        s.cue = Cue{Pose::Sleep, 0};
        s.body = Body::File;
        return;
    }
    if (!options.trial && (s.installed || startupRegistered(true))) s.startup = startupRegistered(true); // The installer already asked.
    for (std::size_t i = 0; i < s.keys.size() && !options.website; ++i) {
        auto& key = s.keys[i];
        key.environment = keyFromEnvironment(keyInfo[i]);
        key.saved = readKeyFile(options.voice / keyInfo[i].file);
        if (key.environment || key.saved.empty()) continue;
        put(key.text, key.saved);
        key.askAt = ui::now();
    }
    s.search = s.keys[2].text[0] != 0;
    if (!options.hers.empty()) { // She is already there, and can be swapped later.
        s.model = options.hers;
        s.body = Body::File;
        introduce();
        s.cue = Cue{Pose::Sleep, 0};
    }
    if (const auto saved = FirstStartProgress::load(options.progress); saved && !saved->done) {
        put(s.you, saved->you);
        put(s.her, saved->her);
        if (!saved->personality.empty()) put(s.prompt, saved->personality);
        s.character = saved->character;
        std::error_code ignored;
        if (!saved->model.empty() && fs::is_regular_file(saved->model, ignored)) {
            s.model = saved->model;
            s.body = saved->sample ? Body::Sample : Body::File;
        }
        introduce();
        s.personality = startOf(s.prompt.data());
        const std::size_t last = awake() ? steps().size() - 1 : indexOf(Step::Body);
        s.reached = std::min(static_cast<std::size_t>(saved->reached), last);
        s.step = s.shown = steps()[std::min(static_cast<std::size_t>(saved->step), last)];
        s.connected = awake() && s.reached > 0;
        if (options.website && loadAccountToken(options.voice / "account.key").empty()) { // Signed out in the meantime.
            s.step = s.shown = steps()[std::min(indexOf(s.step), indexOf(Step::Connect))];
            s.connected = false;
        }
        if (s.connected) s.cue = Cue{s.step == Step::Ears ? Pose::Listen : Pose::Rest, 0};
    }
    if (options.signIn) s.step = s.shown = Step::Connect;
    else if (s.reached >= indexOf(Step::Parts)) startParts();
}
bool FirstStartUi::active() { return s.active; }
const FirstScene& FirstStartUi::scene() { return s.scene; }
bool FirstStartUi::figure() { return (!own() || awake()) && s.place != Place::Portrait; }

bool FirstStartUi::offer(const fs::path& file) {
    if (s.step == Step::Body && s.body == Body::None && !s.later) take(file);
    return true;
}
std::optional<fs::path> FirstStartUi::takeModel() {
    // The step first says that it is loading.
    if (s.body != Body::Loading || ++s.loadingFrames != 3) return std::nullopt;
    return s.wanted;
}
bool FirstStartUi::loading() { return s.body == Body::Loading; }
void FirstStartUi::modelOpened(const std::string& error) {
    if (!error.empty()) {
        s.body = Body::None;
        s.wrongFile = utf8(s.wanted.filename());
        s.wrongWhy = " couldn't be opened: " + error;
        return;
    }
    s.model = s.wanted;
    s.body = s.model == s.options.sample ? Body::Sample : Body::File;
    introduce();
    s.connected = true;
    s.cue = Cue{Pose::Rest, 0};
    s.aimed.reset();
    s.focusField = true;
}
std::optional<FirstStartUi::Cue> FirstStartUi::takeCue() { return std::exchange(s.cue, std::nullopt); }
void FirstStartUi::characterSaved(const std::string& id) {
    s.character = id;
    s.saving = false;
}
void FirstStartUi::characterFailed(const std::string& error) {
    s.saving = false;
    s.characterError = error;
}
FirstStartUi::End FirstStartUi::end() { return s.end; }
bool FirstStartUi::endLive() { return s.live; }
void FirstStartUi::close() { s.helper.reset(); }

void FirstStartUi::frame(TuningPanel& t) {
    app.covered = true; // Studio's own keys and the camera wait.
    app.workspace = Workspace::Talk;
    if (app.dialog == Dialog::Quit && s.end == End::None) { // Nothing is lost, so it doesn't ask.
        app.dialog = Dialog::None;
        leave(t);
        rememberQuietly(t);
        app.quit = true;
    }
    if (s.saving && s.step == Step::Body) {
        if (s.preview) s.saving = false;
        else if (!t.characterRequest_ && !t.characterCreated_ && t.characterCreateError_.empty()) {
            std::string name = herName();
            if (name.empty()) { // Nova, unless there is one already.
                const auto used = [&](const std::string& one) { return std::ranges::any_of(t.characters_, [&](const CharacterEntry& e) { return e.name == one && e.id != s.character; }); };
                name = "Nova";
                for (int i = 2; used(name); ++i) name = "Nova " + std::to_string(i);
                put(s.her, name);
            }
            t.characterRequest_ = CharacterRequest{CharacterAction::Create, s.character, name, personalityFor(name)};
        } else if (std::exchange(t.characterCreated_, false)) {
            t.status_.clear();
            characterSaved(t.activeCharacter_);
            t.desktopDraft_ = t.desktopPresentation_;
            next(t);
        } else if (!t.characterCreateError_.empty()) characterFailed(std::exchange(t.characterCreateError_, {}));
    }
    if (std::exchange(s.signedIn, false)) {
        leave(t);
        FirstStartSteps::end(s.options.live);
    }
    // Signed out on the website halfway: nothing after that step works without the account.
    if (s.options.website && !s.saving && s.end == End::None && app.account.status().stage == Account::Stage::SignedOut && indexOf(s.step) > indexOf(Step::Connect))
        go(t, Step::Connect);
    if (s.restAt >= 0 && ui::now() >= s.restAt) {
        s.restAt = -1;
        s.cue = Cue{Pose::Rest, 0.8f};
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !t.editingShortcut_) {
        if (ui::anyPopover()) ui::returnFocus(ui::closePopover());
        else s.later = false;
    }
    if (s.later && ImGui::IsKeyPressed(ImGuiKey_Enter, false) && !ImGui::GetCurrentContext()->NavCursorVisible) s.later = false;
    else s.enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) && !ImGui::GetCurrentContext()->NavCursorVisible && !s.writing && !s.later && !ui::anyPopover() && !t.editingShortcut_ && s.shown == s.step;
    FirstStartSteps::hear(t);
    watchKeys(t);
    bool portrait = false;
    FirstStartSteps::stageHer(t, portrait);
    FirstStartSteps::monitor(t, portrait);
    FirstStartSteps::logo();
    FirstStartSteps::topBar(t);
    FirstStartSteps::panel(t);
    FirstStartSteps::bubble(t, portrait);
    FirstStartSteps::askCard();
    FirstStartSteps::later(t);
    if (s.end != End::None) farewell();
}

void FirstStartUi::farewell() {
    using namespace ui;
    const float there = tween(id(0u, "farewell"), 1, 0.4f, cssEase, 0);
    const auto [W, H] = screen();
    ImGui::SetNextWindowFocus();
    auto* list = beginLayer("##farewell", {0, 0, W, H});
    fill(list, {0, 0, W, H}, theme.bg.fade(there));
    icon(list, Icon::Logo, W / 2, H / 2 - 40 + 5 * std::sin(static_cast<float>(std::fmod(now(), 100.0)) * 2.6f), 64, theme.a.fade(there));
    textIn(list, {0, H / 2 + 18, W, 38}, s.live ? "She's on her way to your desktop" : "Opening Studio", {Face::Serif, 30, 38}, theme.fg.fade(there), Align::Center);
    endLayer();
}

} // namespace waifu
