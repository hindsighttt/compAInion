// compAInion Setup: one exe that installs, updates, repairs and removes the app.
//
// Without the packed files behind it, the same program is the uninstaller in the app's folder.

#include "bundled.hpp"
#include "engine.hpp"
#include "mascot.hpp"
#include "window.hpp"

#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>

#include <imgui_internal.h>
#include <objbase.h>
#include "wide_text.hpp"
#include "windows_block.hpp"
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>
#ifdef SETUP_TESTING
#include <fstream>
#endif

namespace setup {
namespace fs = std::filesystem;
using namespace ui;
namespace {

enum class Screen { Welcome, Options, Running, Space, Working, Stop, Failed, Done, Installed, Remove, Removing, Removed, Broken };
enum class Situation { Fresh, Update, Same, Newer, Uninstall };

constexpr Type title{Face::Serif, 34, 37.4f}, body{Face::Regular, 13.5f, 20.925f}, fine = regular12;
constexpr Type label{Face::Medium, 13.5f, 20.25f}, wideButton = medium14;
constexpr float left = 28, width = windowWidth - 2 * left, buttonsTop = 424, buttonHeight = 44;

struct Face_ { float size, top; Mood mood; };
Face_ faceOf(Screen screen) {
    switch (screen) {
    case Screen::Welcome: return {156, 76, Mood::Open};
    case Screen::Options: return {60, 56, Mood::Open};
    case Screen::Working: return {188, 80, Mood::Open};
    case Screen::Done: return {156, 76, Mood::Happy};
    case Screen::Installed: return {128, 84, Mood::Happy};
    case Screen::Remove: return {104, 68, Mood::Sad};
    case Screen::Removing: return {164, 88, Mood::Sad};
    case Screen::Removed: return {128, 84, Mood::Shut};
    case Screen::Running: return {128, 84, Mood::Open};
    default: return {128, 84, Mood::Sad};
    }
}

std::string sizeText(std::uint64_t bytes) {
    const double mb = static_cast<double>(bytes) / 1048576;
    char out[32];
    if (mb >= 10240) std::snprintf(out, sizeof(out), "%.0f GB", mb / 1024);
    else if (mb >= 1000) std::snprintf(out, sizeof(out), "%.1f GB", mb / 1024);
    else std::snprintf(out, sizeof(out), "%.0f MB", mb >= 100 ? std::ceil(mb / 10) * 10 : std::ceil(mb));
    return out;
}

// Lines of about the same length, as the web design breaks them.
float centered(ImDrawList* list, float y, std::string_view text, const Type& type, Color color, float widest = 310) {
    float low = 0, high = widest;
    const auto lines = wrap(text, type, widest).size();
    for (int i = 0; i < 12; ++i) {
        const float middle = (low + high) * 0.5f;
        (wrap(text, type, middle).size() <= lines ? high : low) = middle;
    }
    return y + paragraph(list, (windowWidth - high) * 0.5f, y, high, text, type, color, Align::Center);
}

struct Options {
    bool silent = false, uninstall = false, deleteData = false, shortcut = false, startWithWindows = false, closeApp = false;
    bool update = false, startup = false; // The app asked for it, and how it wants to be opened again.
    fs::path folder; // From the command line.
    bool temporary = false; // The uninstaller's copy outside the folder it removes.
};

int exitCode(const Failure& failure) {
    switch (failure.kind) {
    case Failure::Kind::Running: return 2;
    case Failure::Kind::Space: return 3;
    case Failure::Kind::Damaged: return 4;
    case Failure::Kind::Folder: return 5;
    default: return 1;
    }
}

class App {
public:
    App(const Archive& archive, const Options& options, const std::optional<Installed>& updating);
    void couldNotOpen(const fs::path& folder, const Failure& failure); // Starts with that instead.
    int run() { // Returns the exit code, which only matters for an update the app asked for.
        window_.run();
        return !fromApp_ ? 0 : code_ ? code_ : notOpened_ ? 1 : 0;
    }

private:
    struct Action { std::string label; std::function<void()> run; enum Look { Main, Quiet, Danger } look = Quiet; bool enabled = true; Icon icon = Icon::None; };

    void go(Screen screen);
    void begin();        // Installs, updates or repairs, as far as nothing is in the way.
    void beginRemove();
    void askClose();
    void leave();        // Closes the window. After an update that didn't happen, the app opens again first.
    void openApp();
    void pickFolder();
    void tick();
    void draw();
    void content(Screen screen);
    float heading(ImDrawList* list, float gap, std::string_view name, std::string_view text = {});
    void actions(const std::vector<Action>& list);
    void failed(ImDrawList* list);
    void finish(const Picture& picture);
    [[nodiscard]] std::string failureText() const;
    [[nodiscard]] std::string failureDetails() const;

    const Archive& archive_;
    Window window_;
    Mascot mascot_;
    Job job_;
    Situation situation_ = Situation::Fresh;
    Screen screen_ = Screen::Welcome, previous_ = Screen::Welcome, drawn_ = Screen::Welcome; // The last screen is drawn too while it fades.
    double changedAt_ = -10, doneAt_ = -1, copiedAt_ = -10;
    std::optional<Installed> installed_;
    Choices choices_;
    std::string folderProblem_;
    bool deleteData_ = false, repairing_ = false, removing_ = false, leave_ = false;
    bool fromApp_ = false, startup_ = false, opened_ = false, notOpened_ = false;
    int code_ = 0;
    double openingSince_ = -1, lookedAt_ = -1;
    fs::path removeFolder_;
    std::function<void()> mainAction_;
    std::optional<Failure> failure_;
};

App::App(const Archive& archive, const Options& options, const std::optional<Installed>& updating) : archive_(archive), window_(archive.empty() && !archive.damaged ? L"compAInion Uninstall" : L"compAInion Setup") {
    installed_ = findInstalled();
    choices_.folder = !options.folder.empty() ? options.folder : defaultFolder();
    choices_.desktopShortcut = true;
    if (updating) {
        fromApp_ = choices_.fromApp = true;
        startup_ = options.startup;
        situation_ = Situation::Update;
        installed_ = updating;
        choices_.folder = updating->folder;
        choices_.fresh = false;
        if (archive.damaged) {
            screen_ = Screen::Broken;
            code_ = 4;
        } else begin();
        changedAt_ = -10; // There is no screen before it.
    } else if (archive.damaged) {
        screen_ = Screen::Broken;
    } else if (options.uninstall || archive.empty()) {
        situation_ = Situation::Uninstall;
        removeFolder_ = !options.folder.empty() ? options.folder : installed_ ? installed_->folder : fs::path{};
        screen_ = removeFolder_.empty() ? Screen::Broken : Screen::Remove;
    } else if (installed_) {
        const int order = compareVersions(installed_->version, archive.version);
        situation_ = order < 0 ? Situation::Update : order == 0 ? Situation::Same : Situation::Newer;
        screen_ = order < 0 ? Screen::Welcome : Screen::Installed;
        choices_.folder = removeFolder_ = installed_->folder;
        choices_.fresh = false;
    } else {
        folderProblem_ = folderProblem(choices_.folder, archive);
        if (!folderProblem_.empty()) screen_ = Screen::Options;
    }
    deleteData_ = options.deleteData;
    previous_ = screen_;
    window_.tick = [this] { tick(); };
    window_.draw = [this] { draw(); };
    window_.finish = [this](const Picture& picture) { finish(picture); };
    window_.askClose = [this] { askClose(); };
}

void App::couldNotOpen(const fs::path& folder, const Failure& failure) {
    fromApp_ = notOpened_ = true;
    choices_.folder = folder;
    failure_ = failure;
    screen_ = previous_ = Screen::Failed;
}

void App::go(Screen screen) {
    if (screen == screen_) return;
    previous_ = screen_;
    screen_ = screen;
    changedAt_ = now();
    if (ImGui::GetCurrentContext()->WithinFrameScope) ImGui::ClearActiveID();
    ImGui::SetNavCursorVisible(false);
}

void App::begin() {
    failure_.reset();
    leave_ = false;
    openingSince_ = -1;
    code_ = 3;
    if (freeSpace(choices_.folder) < neededSpace(archive_)) return go(Screen::Space);
    code_ = 1;
    if (choices_.fresh && !(folderProblem_ = folderProblem(choices_.folder, archive_)).empty()) return go(Screen::Options);
    if (!choices_.fresh && !choices_.fromApp && appRunning(choices_.folder)) return go(Screen::Running);
    removing_ = false;
    doneAt_ = -1;
    window_.keepAwake(L"compAInion is being installed.");
    job_.install(archive_, choices_);
    go(Screen::Working);
}

void App::beginRemove() {
    failure_.reset();
    removing_ = true;
    if (appRunning(removeFolder_)) return go(Screen::Running);
    doneAt_ = -1;
    window_.keepAwake(L"compAInion is being removed.");
    job_.remove(removeFolder_, deleteData_, archive_);
    go(Screen::Removing);
}

void App::askClose() {
    if (screen_ == Screen::Removing) return;
    if (screen_ == Screen::Working) {
        if (!job_.canStop() || job_.finished()) return;
        job_.pause(true);
        go(Screen::Stop);
        return;
    }
    if (screen_ == Screen::Stop) { // Once more means it.
        leave_ = true;
        job_.cancel();
        return;
    }
    leave();
}

void App::leave() {
    const bool intact = !failure_ || (failure_->restored && !failure_->openingApp);
    if (!fromApp_ || opened_ || !intact || (screen_ == Screen::Running && appRunning(choices_.folder))) return window_.close();
    if (openingSince_ < 0) openingSince_ = now(); // tick() opens it, as soon as the one that asked for the update is gone.
}

void App::openApp() {
    try {
        launch(choices_.folder, startup_);
        opened_ = true;
        notOpened_ = false;
        window_.close();
    } catch (const Failure& failure) {
        notOpened_ = true;
        copiedAt_ = -10;
        failure_ = failure;
        go(Screen::Failed);
    }
}

void App::pickFolder() {
    window_.later([this] {
        using Microsoft::WRL::ComPtr;
        ComPtr<IFileOpenDialog> dialog;
        ComPtr<IShellItem> item;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
        DWORD flags = 0;
        dialog->GetOptions(&flags);
        dialog->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dialog->SetTitle(L"Where should she live?");
        if (FAILED(dialog->Show(window_.handle())) || FAILED(dialog->GetResult(&item))) return;
        PWSTR path = nullptr;
        if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return;
        fs::path folder = path;
        CoTaskMemFree(path);
        // A folder of her own, unless that is what was picked.
        if (_wcsicmp(folder.filename().c_str(), L"compAInion") != 0) folder /= L"compAInion";
        choices_.folder = folder;
        folderProblem_ = folderProblem(folder, archive_);
        go(Screen::Options);
    });
}

void App::tick() {
    if (openingSince_ >= 0 && now() - lookedAt_ > 0.2) {
        lookedAt_ = now();
        const bool open = appRunning(choices_.folder);
        if (!open || now() - openingSince_ > 15) {
            openingSince_ = -1;
            return open ? window_.close() : openApp();
        }
    }
    if (screen_ != Screen::Working && screen_ != Screen::Removing && screen_ != Screen::Stop) return;
    window_.progress(job_.progress());
    if (!job_.finished()) return;
    if (doneAt_ < 0) doneAt_ = now();
    const auto& failure = job_.failure();
    // Stay a moment on the full logo before moving on.
    if (!failure && now() - doneAt_ < 0.75) return;
    window_.keepAwake(nullptr);
    window_.progress(-1);
    if (failure) {
        failure_ = failure;
        code_ = exitCode(*failure);
        switch (failure->kind) {
        case Failure::Kind::Cancelled:
            if (failure->restored) return leave_ ? leave() : go(Screen::Welcome);
            break;
        case Failure::Kind::Running: return go(Screen::Running);
        case Failure::Kind::Space: return go(Screen::Space);
        case Failure::Kind::Folder:
            if (removing_) break;
            folderProblem_ = folderProblem(choices_.folder, archive_);
            return go(Screen::Options);
        default: break;
        }
        window_.attention();
        return go(Screen::Failed);
    }
    code_ = 0;
    if (fromApp_) {
        doneAt_ = 1e9; // Once.
        return openApp();
    }
    window_.attention();
    go(screen_ == Screen::Removing ? Screen::Removed : Screen::Done);
}

// ----- Parts of a screen -----------------------------------------------------------------------------
float App::heading(ImDrawList* list, float gap, std::string_view name, std::string_view text) {
    const auto face = faceOf(drawn_);
    float y = face.top + face.size + gap;
    textIn(list, {left, y, width, title.line}, name, title, theme.fg, Align::Center);
    y += title.line;
    return text.empty() ? y : centered(list, y + 10, text, body, theme.dim);
}

void App::actions(const std::vector<Action>& all) {
    std::vector<float> widths;
    float total = 10 * static_cast<float>(all.size() - 1);
    for (const auto& a : all) {
        widths.push_back(a.look == Action::Main ? splitWidth(a.label, wideButton, 24) : textWidth(a.label, wideButton) + 40 + (a.icon == Icon::None ? 0.0f : 24.0f));
        total += widths.back();
    }
    float x = (windowWidth - total) * 0.5f;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const Action& a = all[i];
        const Rect box{x, buttonsTop, widths[i], buttonHeight};
        const bool pressed = a.look == Action::Main ? splitButton(id(a.label), box, a.label, wideButton, 24, a.enabled)
                                                    : button(id(a.label), box, a.label, a.look == Action::Danger ? Tone::Danger : Tone::Quiet, a.icon, a.enabled, wideButton);
        if (a.look == Action::Main && a.enabled) mainAction_ = a.run;
        if (pressed) {
            const auto run = a.run; // The screen may change under it.
            run();
        }
        x += widths[i] + 10;
    }
}

float row(ImDrawList* list, float y, std::string_view name, std::string_view hint, float control) {
    textIn(list, {left + 16, y + 8, width - 48 - control, label.line}, name, label, theme.fg);
    textIn(list, {left + 16, y + 30.25f, width - 48 - control, fine.line}, hint, fine, theme.dim);
    return y + 54.25f;
}

// ----- What went wrong --------------------------------------------------------------------------------
std::string App::failureText() const {
    const Failure& f = *failure_;
    if (f.openingApp) {
        if (waifu::blockedByAppControl(f.code))
            return "compAInion is installed, but Windows blocked it from opening, most likely with Smart App Control. Windows Security shows what was blocked.";
        if (f.kind == Failure::Kind::Denied || f.code == ERROR_ACCESS_DISABLED_BY_POLICY ||
            f.code == ERROR_INVALID_IMAGE_HASH || f.code == ERROR_VIRUS_DELETED)
            return "compAInion is installed, but Windows blocked it from opening. Check Windows Security or ask your IT administrator if this is a managed PC.";
        if (f.kind == Failure::Kind::Locked)
            return "Another program is using compAInion. Wait a moment, then try opening it again.";
        if (f.code == ERROR_FILE_NOT_FOUND || f.code == ERROR_PATH_NOT_FOUND || f.code == ERROR_BAD_EXE_FORMAT)
            return "Windows couldn't open the app file. Reopen Setup and choose Repair, or use Setup for the installed version.";
        return "compAInion is installed. Windows couldn't start it. Copy the details for support if it happens again.";
    }
    const auto name = f.file.empty() ? std::string("a file") : utf8(f.file.filename().native());
    std::string text;
    switch (f.kind) {
    case Failure::Kind::Locked:
        text = f.program.empty() ? "Another program is using " + name + ", often a virus scan." : f.program + " is using " + name + ".";
        break;
    case Failure::Kind::Denied: text = "Windows didn't allow a change to " + name + "."; break;
    case Failure::Kind::Folder: text = "compAInion isn't installed in " + name + "."; break;
    case Failure::Kind::Damaged: text = removing_ ? "The list of her files is missing. Install her again, then uninstall." : "This copy of Setup is damaged. Download it again."; break;
    default: text = "Windows had a problem with " + name + "."; break;
    }
    if (removing_) return f.kind == Failure::Kind::Damaged || f.kind == Failure::Kind::Folder ? text : text + " Try again to remove the rest.";
    if (!f.restored) return text + " Try again to finish.";
    return text + (choices_.fresh ? " Nothing was left on your PC." : " Your current version still works.");
}

std::string App::failureDetails() const {
    const Failure& f = *failure_;
    std::string text = "compAInion Setup " + (archive_.version.empty() ? std::string(WAIFU_VERSION) : archive_.version);
    if (f.openingApp) text += "\nOperation: Open compAInion";
    text += "\n" + utf8(f.file.native());
    if (!f.program.empty()) text += "\nIn use by: " + f.program;
    if (f.code) {
        wchar_t message[512]{};
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, f.code, 0, message, 512, nullptr);
        text += "\nWindows error " + std::to_string(f.code) + ": " + utf8(message);
    }
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return text;
}

void App::failed(ImDrawList* list) {
    const float y = heading(list, 26, "That didn't work", failureText()) + 16;
    const bool copied = now() - copiedAt_ < 1.8;
    const std::string_view name = copied ? "Copied" : "Copy the details";
    const float w = textWidth(name, fine) + 24 + 20;
    const Rect box{(windowWidth - w) * 0.5f, y, w, 32};
    const Hit h = hit(id("details"), box, "Copy the details");
    const float lit = tween(id("details lit"), h.hovered ? 1.0f : 0.0f, 0.18f, cssEase);
    fill(list, box, theme.controlRest.fade(lit), 10);
    icon(list, copied ? Icon::Check : Icon::Copy, box.x + 19, box.cy(), 14, copied ? theme.a : lerp(theme.dim, theme.fg, lit));
    textIn(list, {box.x + 32, box.y, w, 32}, name, fine, lerp(theme.dim, theme.fg, lit));
    if (h.focused) focusRing(box, 10);
    if (h.clicked) {
        ImGui::SetClipboardText(failureDetails().c_str());
        copiedAt_ = now();
    }
    const bool hopeless = failure_->kind == Failure::Kind::Damaged || failure_->kind == Failure::Kind::Folder;
    const bool oldOne = fromApp_ && failure_->restored && !failure_->openingApp;
    std::vector<Action> buttons{{oldOne ? "Open old version" : "Close", [this] { leave(); }, hopeless ? Action::Main : Action::Quiet}};
    if (failure_->openingApp) buttons.push_back({"Try opening again", [this] { openApp(); }, Action::Main});
    else if (!hopeless) buttons.push_back({"Try again", [this] { removing_ ? beginRemove() : begin(); }, Action::Main});
    actions(buttons);
}

// ----- The screens --------------------------------------------------------------------------------------
void App::content(Screen screen) {
    auto* list = ImGui::GetWindowDrawList();
    const auto close = [this] { leave(); };
    const auto version = archive_.version;
    drawn_ = screen;
    switch (screen) {
    case Screen::Welcome:
        if (situation_ == Situation::Update) {
            heading(list, 26, "She's got something new", "Version " + installed_->version + " will become " + version + ". Your characters, settings and keys stay as they are.");
            actions({{"Not now", close}, {"Update", [this] { begin(); }, Action::Main}});
        } else {
            const float y = heading(list, 26, "Nice to meet you", "A 3D companion for your desktop. She listens, talks back and lends a hand.");
            textIn(list, {left, y + 20, width, fine.line}, sizeText(archive_.size) + " on your PC. No administrator needed.", fine, theme.dim, Align::Center);
            actions({{"Options", [this] { go(Screen::Options); }}, {"Install", [this] { begin(); }, Action::Main}});
        }
        break;
    case Screen::Options: {
        const float y = heading(list, 12, "Options") + 20;
        fill(list, {left, y, width, 164.75f}, theme.panel, 20);
        const float change = buttonWidth("Change");
        float at = row(list, y, "Install in", utf8(choices_.folder.native()), change);
        if (button(id("change"), {left + width - 16 - change, y + 9, change, 36}, "Change")) pickFolder();
        fill(list, {left, at, width, 1}, theme.line);
        toggle(id("shortcut"), left + width - 60, at + 16, choices_.desktopShortcut, "Desktop shortcut");
        at = row(list, at + 1, "Desktop shortcut", "An icon to open her with", switchWidth);
        fill(list, {left, at, width, 1}, theme.line);
        toggle(id("startup"), left + width - 60, at + 16, choices_.startWithWindows, "Start with Windows");
        row(list, at + 1, "Start with Windows", "She's there when you sign in", switchWidth);
        const auto room = freeSpace(choices_.folder), need = neededSpace(archive_);
        const auto drive = utf8(choices_.folder.root_name().native());
        const std::string note = !folderProblem_.empty() ? folderProblem_ : "Needs " + sizeText(need) + ". " + sizeText(room) + " free on " + drive;
        textIn(list, {left, y + 178.75f, width, fine.line}, note, fine, folderProblem_.empty() && room >= need ? theme.dim : dangerText, Align::Center);
        actions({{"Back", [this] { go(Screen::Welcome); }, Action::Quiet, true, Icon::ArrowLeft}, {"Install", [this] { begin(); }, Action::Main, folderProblem_.empty()}});
        break;
    }
    case Screen::Running:
        heading(list, 26, "She's still awake", removing_ ? "compAInion is open. It has to close before it can be removed."
                                                         : "compAInion is open. It has to close before it can be changed. If you're still working on a look, save it first.");
        actions({fromApp_ ? Action{"Not now", close} : Action{"Back", [this] { go(removing_ ? Screen::Remove : situation_ == Situation::Update ? Screen::Welcome : Screen::Installed); }},
                 {"Close and continue", [this] {
                      closeApp(removing_ ? removeFolder_ : choices_.folder);
                      removing_ ? beginRemove() : begin();
                  }, Action::Main}});
        break;
    case Screen::Space: {
        const auto room = freeSpace(choices_.folder), need = neededSpace(archive_);
        const auto drive = utf8(choices_.folder.root_name().native());
        heading(list, 26, "It's a bit tight", "She needs " + sizeText(need) + ", and " + drive + " has " + sizeText(room) + " left. " +
                (room >= need ? "That's enough now." : "Free up " + sizeText(need - room) + (choices_.fresh ? ", or pick another drive." : " to go on.")));
        actions({choices_.fresh ? Action{"Pick another", [this] { pickFolder(); }} : fromApp_ ? Action{"Not now", close} : Action{"Back", [this] { go(situation_ == Situation::Update ? Screen::Welcome : Screen::Installed); }},
                 {"Check again", [this] { begin(); }, Action::Main}});
        break;
    }
    case Screen::Working:
    case Screen::Removing: {
        const bool removing = screen == Screen::Removing;
        const float y = heading(list, 26, removing ? "Packing her things" : repairing_ ? "Patching her up" : choices_.fresh ? "Moving her in" : "Bringing her up to date") + 12;
        static constexpr const char* steps[]{"Getting ready", "Waiting for her to close", "Copying the app", "Adding what she runs on", "Putting everything in place", "Making shortcuts",
                                             "Removing the app", "Removing her speech model", "Removing shortcuts"};
        const std::string percent = std::to_string(static_cast<int>(job_.progress() * 100 + 0.5f)) + "%", step = steps[static_cast<int>(job_.step())];
        const Type digits{Face::Medium, 13.5f, 20.25f, 0, true}, plain{Face::Regular, 13.5f, 20.25f};
        const float first = textWidth(percent, digits), x = (windowWidth - first - 10 - textWidth(step, plain)) * 0.5f;
        text(list, x, y, percent, digits, theme.fg);
        text(list, x + first + 10, y, step, plain, theme.dim);
        if (!removing) actions({{"Cancel", [this] { askClose(); }, Action::Quiet, job_.canStop() && !job_.finished()}});
        break;
    }
    case Screen::Stop:
        heading(list, 26, "Stop here?", choices_.fresh ? "Everything copied so far is removed again." : "Version " + installed_->version + " stays as it was.");
        actions({{"Stop", [this] { askClose(); }, Action::Quiet, !leave_},
                 {"Keep going", [this] {
                      job_.pause(false);
                      go(Screen::Working);
                  }, Action::Main, !leave_}});
        break;
    case Screen::Failed:
        failed(list);
        break;
    case Screen::Done:
        heading(list, 26, repairing_ ? "Good as new" : choices_.fresh ? "She's ready" : "All up to date",
                choices_.fresh && !hasSpeechModel(choices_.folder) ? "The first time she starts, she downloads what she needs to hear you. It's about 650 MB, just once."
                                                                   : "Version " + version + " is installed, with everything as you left it.");
        actions({{"Close", close}, {"Wake her up", [this] { openApp(); }, Action::Main}});
        break;
    case Screen::Installed:
        if (situation_ == Situation::Newer) {
            heading(list, 26, "She's ahead of you", "Version " + installed_->version + " is installed. This is the Setup for " + version + ", which is older.");
            actions({{"Close", close}, {"Open", [this] { openApp(); }, Action::Main}});
        } else {
            heading(list, 26, "She's already here", "Version " + version + " is installed. If something isn't working, a repair puts back missing files and keeps your settings.");
            actions({{"Uninstall", [this] { go(Screen::Remove); }},
                     {"Repair", [this] {
                          repairing_ = true;
                          removing_ = false;
                          begin();
                      }},
                     {"Open", [this] { openApp(); }, Action::Main}});
        }
        break;
    case Screen::Remove: {
        const float y = heading(list, 18, "Time to say goodbye?", "This removes compAInion and her speech model from your PC.") + 20;
        fill(list, {left, y, width, 54.25f}, theme.panel, 20);
        row(list, y, "Delete my data too", "Characters, settings, memories and keys", switchWidth);
        toggle(id("data"), left + width - 60, y + 15, deleteData_, "Delete my data too");
        if (deleteData_) textIn(list, {left, y + 66.25f, width, fine.line}, "This can't be undone.", fine, dangerText, Align::Center);
        actions({{"Uninstall", [this] { beginRemove(); }, Action::Danger},
                 {"Keep her", [this, close] { situation_ == Situation::Same ? go(Screen::Installed) : close(); }, Action::Main}});
        break;
    }
    case Screen::Removed: {
        std::error_code error;
        const bool leftovers = deleteData_ && fs::exists(removeFolder_, error);
        heading(list, 26, "Goodbye for now", leftovers ? "compAInion and your data are gone. Other files in her folder were left alone."
                          : deleteData_                 ? "compAInion and all your data are gone from this PC."
                                                        : "compAInion is gone. Your characters and settings are still here if you change your mind.");
        actions({{"Close", close, Action::Main}});
        break;
    }
    case Screen::Broken:
        if (fromApp_) {
            heading(list, 26, "Something's missing", "This update is incomplete or damaged. Your current version still works. Try updating again later.");
            actions({{"Open old version", close, Action::Main}});
            break;
        }
        if (archive_.damaged) heading(list, 26, "Something's missing", "This download is incomplete or damaged. Get Setup again and open the new one.");
        else heading(list, 26, "She isn't here", "compAInion isn't installed on this PC, so there is nothing to remove.");
        actions({{"Close", close, Action::Main}});
        break;
    }
}

void App::draw() {
    auto* list = beginLayer("##card", {0, 0, windowWidth, windowHeight});
    fill(list, {0, 0, windowWidth, windowHeight}, theme.bg);
    fill(list, {10, 10, 400, 476}, theme.surface, 24);
    // The name and the buttons hang from the frame, as in Studio.
    const float name = textWidth("compAInion", medium13), tab = 20 + name + 6 + textWidth(WAIFU_VERSION, regular13) + 16;
    fill(list, {0, 0, tab, 48}, theme.bg, 20, ImDrawFlags_RoundCornersBottomRight);
    cornerOutside(list, tab - 0.5f, 10, 22, 0, theme.bg);
    cornerOutside(list, 9.5f, 47.5f, 22, 0, theme.bg);
    fill(list, {328, 0, 92, 48}, theme.bg, 20, ImDrawFlags_RoundCornersBottomLeft);
    cornerOutside(list, 306.5f, 10, 22, 1, theme.bg);
    cornerOutside(list, 388.5f, 47.5f, 22, 1, theme.bg);
    text(list, 20, 14.25f, "compAInion", medium13, theme.fg);
    text(list, 26 + name, 14.25f, WAIFU_VERSION, regular13, theme.dim);
    IconOptions plain, closes;
    plain.tip = closes.tip = -1;
    closes.closes = true;
    closes.enabled = screen_ != Screen::Removing && !(screen_ == Screen::Working && !job_.canStop());
    if (iconButton(id("minimize"), 336, 6, Icon::Minus, "Minimize", plain)) window_.minimize();
    const bool wantsClose = iconButton(id("close"), 374, 6, Icon::X, "Close window", closes);
    endLayer();

    const float time = static_cast<float>(now() - changedAt_);
    if (time < 0.12f && !still && previous_ != screen_) { // The last screen, on its way out.
        list = beginLayer("##before", {0, 48, windowWidth, windowHeight - 48}, false);
        const Group group(list);
        content(previous_);
        const float t = ease(time / 0.12f);
        group.end(1, {}, {0, -8 * t}, 1 - t);
        endLayer();
    }
    const Screen shown = screen_;
    mainAction_ = nullptr;
    beginLayer("##screen", {0, 48, windowWidth, windowHeight - 48});
    const Group group(ImGui::GetWindowDrawList());
    ImGui::PushID(static_cast<int>(shown));
    content(shown);
    ImGui::PopID();
    const float t = still ? 1 : ease(std::clamp((time - 0.1f) / 0.4f, 0.0f, 1.0f));
    group.end(1, {}, {0, 14 * (1 - t)}, t);
    endLayer();

    // Enter presses the main button, unless the keyboard is on something else.
    const auto& g = *ImGui::GetCurrentContext();
    const bool elsewhere = g.NavCursorVisible && g.NavId != 0 && !ImGui::IsAnyItemActive();
    if (screen_ == shown && mainAction_ && !elsewhere && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
        const auto run = mainAction_;
        run();
    } else if (screen_ == shown && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (screen_ == Screen::Options) go(Screen::Welcome);
        else if (screen_ == Screen::Working) askClose();
        else if (screen_ == Screen::Stop && !leave_) {
            job_.pause(false);
            go(Screen::Working);
        }
    }
    if (wantsClose) askClose();
}

void App::finish(const Picture& picture) {
    const auto face = faceOf(screen_);
    Mascot::Pose pose{face.size, face.top, face.mood};
    const bool busy = screen_ == Screen::Working || screen_ == Screen::Stop || (screen_ == Screen::Failed && !removing_);
    pose.fill = busy ? job_.progress() : screen_ == Screen::Removing || (screen_ == Screen::Failed && removing_) ? 1 - job_.progress() : screen_ == Screen::Removed ? 0.0f : 1.0f;
    if (screen_ == Screen::Working && job_.finished() && !job_.failure()) pose.mood = Mood::Happy;
    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(window_.handle(), &pointer);
#ifdef SETUP_TESTING
    if (window_.still()) pointer = {static_cast<LONG>(windowWidth * 0.5f * picture.scale), static_cast<LONG>((face.top + face.size * 0.5f) * picture.scale)};
#endif
    mascot_.update(pose, static_cast<float>(pointer.x) / picture.scale, static_cast<float>(pointer.y) / picture.scale, still);
    mascot_.paint(picture);
#ifdef SETUP_TESTING
    // For tests: the last picture and every control's place, whenever they ask for it.
    wchar_t sandbox[1024]{};
    GetEnvironmentVariableW(L"SETUP_SANDBOX", sandbox, 1024);
    const fs::path ask = fs::path(sandbox) / "look";
    if (fs::exists(ask)) {
        std::ofstream image(fs::path(sandbox) / "picture.raw", std::ios::binary), places(fs::path(sandbox) / "controls.txt", std::ios::binary);
        image.write(reinterpret_cast<const char*>(&picture.width), 4).write(reinterpret_cast<const char*>(&picture.height), 4);
        image.write(reinterpret_cast<const char*>(picture.pixels), static_cast<std::streamsize>(picture.width) * picture.height * 4);
        places << "screen " << static_cast<int>(screen_) << '\n' << "scale " << picture.scale << '\n' << "progress " << job_.progress() << '\n';
        for (const auto& c : controls()) places << c.box.cx() << ' ' << c.box.cy() << ' ' << c.label << '\n';
        image.close();
        places.close();
        std::error_code error;
        fs::remove(ask, error);
    }
#endif
}

// ----- Starting --------------------------------------------------------------------------------------------
Options readOptions() {
    Options o;
    int count = 0;
    wchar_t** words = CommandLineToArgvW(GetCommandLineW(), &count);
    for (int i = 1; words && i < count; ++i) {
        const std::wstring_view word = words[i];
        const auto value = [&](std::wstring_view name) -> std::optional<std::wstring> {
            if (word.starts_with(name) && word.size() > name.size() && word[name.size()] == L'=') return std::wstring(word.substr(name.size() + 1));
            if (word == name && i + 1 < count) return words[++i];
            return std::nullopt;
        };
        if (word == L"--silent") o.silent = true;
        else if (word == L"--uninstall") o.uninstall = true;
        else if (word == L"--delete-data") o.deleteData = true;
        else if (word == L"--desktop-shortcut") o.shortcut = true;
        else if (word == L"--start-with-windows") o.startWithWindows = true;
        else if (word == L"--close-app") o.closeApp = true;
        else if (word == L"--update") o.update = true;
        else if (word == L"--startup") o.startup = true;
        else if (word == L"--from-copy") o.temporary = true;
        else if (const auto folder = value(L"--folder")) {
            o.folder = fs::absolute(*folder).lexically_normal();
            if (!o.folder.has_filename() && o.folder.has_relative_path()) o.folder = o.folder.parent_path(); // It ended in a backslash.
        }
        else throw std::runtime_error("Unknown option: " + utf8(word));
    }
    LocalFree(words);
    if (o.update && o.uninstall) throw std::runtime_error("--update and --uninstall don't go together.");
    return o;
}

// A program can't delete itself while it runs, so the uninstaller works from a copy.
bool continueAsCopy(const Options& options) {
    const auto own = ownPath();
    if (options.temporary) return false;
    const auto place = temporaryFolder() / (L"compAInion-uninstall-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code error;
    fs::create_directories(place, error);
    const auto copy = place / L"compAInion Uninstall.exe";
    if (!CopyFileW(own.c_str(), copy.c_str(), FALSE)) throw Failure(GetLastError(), copy);
    std::wstring command = L"\"" + copy.native() + L"\" --from-copy --uninstall --folder \"" + own.parent_path().native() + L"\"";
    if (options.silent) command += L" --silent";
    if (options.deleteData) command += L" --delete-data";
    if (options.closeApp) command += L" --close-app";
    STARTUPINFOW start{sizeof(start)};
    PROCESS_INFORMATION process{};
    // Its working folder must not be the one it removes.
    if (!CreateProcessW(copy.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, place.c_str(), &start, &process)) throw Failure(GetLastError(), copy);
    AllowSetForegroundWindow(process.dwProcessId);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

void removeOldCopies() {
    std::error_code error;
    for (const auto& item : fs::directory_iterator(temporaryFolder(), error)) {
        if (!item.path().filename().native().starts_with(L"compAInion-uninstall-") || item.path() == ownPath().parent_path()) continue;
        // Only what is certainly ours: the copy, and its folder once that is empty.
        DeleteFileW((item.path() / L"compAInion Uninstall.exe").c_str());
        RemoveDirectoryW(item.path().c_str());
    }
}

void say(const std::string& text) {
    if (!GetStdHandle(STD_OUTPUT_HANDLE) && !AttachConsole(ATTACH_PARENT_PROCESS)) return;
    const auto line = text + "\n";
    DWORD wrote = 0;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return;
    WriteFile(out, line.data(), static_cast<DWORD>(line.size()), &wrote, nullptr);
}
void sayFailure(const Failure& failure) {
    say("That didn't work: " + utf8(failure.file.native()) + (failure.code ? ", Windows error " + std::to_string(failure.code) : ""));
}

// Opens the app once the one that asked for the update is gone. If that one stays, it is open already.
void reopen(const fs::path& folder, bool startup) {
    if (waitUntilClosed(folder)) launch(folder, startup);
}

// The update the app asked for, without a window. Whatever happens, she is opened again as long as her files are complete.
int updateSilently(const Archive& archive, const Options& options, const Installed& installed) {
    int code = 0;
    if (archive.damaged) {
        say("This download is incomplete or damaged.");
        code = 4;
    } else {
        Choices choices;
        choices.folder = installed.folder;
        choices.fresh = false;
        choices.fromApp = true;
        Job job;
        job.install(archive, choices);
        job.wait();
        if (const auto& failure = job.failure()) {
            sayFailure(*failure);
            code = exitCode(*failure);
            if (!failure->restored) return code;
        } else say("Installed in " + utf8(installed.folder.native()));
    }
    try {
        reopen(installed.folder, options.startup);
    } catch (const Failure& failure) {
        sayFailure(failure);
        if (!code) code = 1;
    }
    return code;
}

// Without a window, for scripts. 0 done, 1 failed, 2 the app is open, 3 no space, 4 a damaged file, 5 not possible there.
int runSilently(const Archive& archive, const Options& options) {
    if (archive.damaged) {
        say("This download is incomplete or damaged.");
        return 4;
    }
    const auto installed = findInstalled();
    const bool removing = options.uninstall || archive.empty();
    Choices choices;
    choices.fresh = !installed;
    choices.folder = !options.folder.empty() && (!installed || removing) ? options.folder : installed ? installed->folder : removing ? fs::path{} : defaultFolder();
    choices.desktopShortcut = options.shortcut;
    choices.startWithWindows = options.startWithWindows;
    if (removing && choices.folder.empty()) {
        say("compAInion isn't installed.");
        return 5;
    }
    if (!removing && installed && compareVersions(installed->version, archive.version) > 0) {
        say("A newer version is already installed: " + installed->version);
        return 5;
    }
    if (!removing && choices.fresh)
        if (const auto problem = folderProblem(choices.folder, archive); !problem.empty()) {
            say(problem);
            return 5;
        }
    if (options.closeApp) closeApp(choices.folder);
    else if (appRunning(choices.folder)) {
        say("compAInion is open. Close it first, or add --close-app.");
        return 2;
    }
    Job job;
    if (removing) job.remove(choices.folder, options.deleteData, archive);
    else job.install(archive, choices);
    job.wait();
    if (const auto& failure = job.failure()) {
        sayFailure(*failure);
        return exitCode(*failure);
    }
    say(removing ? "Removed." : "Installed in " + utf8(choices.folder.native()));
    return 0;
}

int start() {
    Options options = readOptions();
    Archive archive = readArchive(ownPath());
    if (options.update && archive.empty()) archive.damaged = true; // Never take it for the uninstaller.
    // The uninstaller sits in the app's folder, which it is about to remove.
    if (archive.empty() && !archive.damaged && continueAsCopy(options)) return 0;
    removeOldCopies();

    // One at a time: a second one brings the first to the front.
#ifdef SETUP_TESTING
    const HANDLE only = nullptr;
#else
    const HANDLE only = CreateMutexW(nullptr, TRUE, L"Local\\compAInionSetup");
    if (only && GetLastError() == ERROR_ALREADY_EXISTS) {
        for (const wchar_t* name : {L"compAInion Setup", L"compAInion Uninstall"})
            if (const HWND other = options.silent ? nullptr : FindWindowW(L"compAInionSetup", name)) {
                if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
                SetForegroundWindow(other);
            }
        if (!options.update || options.silent) {
            CloseHandle(only);
            return options.silent ? 1 : 0;
        }
        // The app is closing for this update, so take over once the other one is done. That may leave nothing to do but open her.
        WaitForSingleObject(only, INFINITE);
    }
#endif
    int code = 0;
    std::optional<Installed> updating;
    std::optional<Failure> notOpened;
    fs::path opening;
    if (options.update) {
        updating = options.folder.empty() ? findInstalled() : installedIn(options.folder);
        if (!updating || (!archive.damaged && compareVersions(updating->version, archive.version) >= 0)) { // Nothing to update.
            const auto installed = updating ? updating : findInstalled();
            updating.reset();
            options.folder.clear();
            if (installed) {
                opening = installed->folder;
                try {
                    reopen(opening, options.startup);
                } catch (const Failure& failure) {
                    notOpened = failure;
                }
                if (!notOpened || options.silent) {
                    if (notOpened) sayFailure(*notOpened);
                    if (only) CloseHandle(only);
                    return notOpened ? 1 : 0;
                }
            } else if (options.silent && !archive.damaged) {
                say("compAInion isn't installed.");
                if (only) CloseHandle(only);
                return 5;
            }
        }
    }
    if (options.silent) code = updating ? updateSilently(archive, options, *updating) : runSilently(archive, options);
    else {
        bundled = bundledFile;
        applyTheme(themePreset(0));
        try {
            App app(archive, options, updating);
            if (notOpened) app.couldNotOpen(opening, *notOpened);
            code = app.run();
        } catch (...) { // Such as a window that can't be made. She shouldn't be gone because of that.
            if (updating) {
                try { reopen(updating->folder, options.startup); } catch (const Failure&) {}
            }
            throw;
        }
    }
    if (only) CloseHandle(only);
    return code;
}

} // namespace
} // namespace setup

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int code = 1;
    std::string problem;
    try {
        code = setup::start();
    } catch (const setup::Failure& failure) {
        problem = "Setup couldn't start." + (failure.code ? " Windows error " + std::to_string(failure.code) + "." : std::string());
    } catch (const std::exception& error) {
        problem = error.what();
    }
    if (!problem.empty() && !std::wcsstr(GetCommandLineW(), L"--silent")) MessageBoxW(nullptr, waifu::wide(problem).c_str(), L"compAInion Setup", MB_OK | MB_ICONERROR);
    if (SUCCEEDED(com)) CoUninitialize();
    return code;
}
