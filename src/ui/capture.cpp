#include "capture.hpp"
#ifdef __APPLE__
#include "mac/window.hpp"
#endif

#include "app.hpp"
#include "files.hpp"

#pragma warning(push, 0)
#define STBI_WRITE_NO_STDIO // As in remote_view.cpp, which has the implementation.
#include <stb_image_write.h>
#pragma warning(pop)

#include <GLFW/glfw3.h>
#include <glad/gl.h>

#include <array>
#include <ctime>
#include <deque>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

namespace studio {
namespace {

struct Step { std::string verb, rest; };
std::deque<Step> steps;
std::filesystem::path folder;
double waitUntil = 0;
int waitFrames = 0;
std::string picture;
// Pictures at the same moments of an animation as the website's, counted from the press that starts it.
constexpr std::array moments{0, 50, 100, 150, 200, 300, 450, 700};
std::string film, filming;
std::size_t moment = 0;
double filmStart = 0;
void startFilm() {
    if (film.empty()) return;
    filming = std::exchange(film, {});
    moment = 0;
    filmStart = ui::playback.clock + ui::playback.step; // The frame that sees the press.
}
std::set<int> held;
int missed = 0;

std::optional<ui::Rect> find(std::string name) {
    int nth = 0; // "Label#1" is the second one.
    if (const auto at = name.rfind('#'); at != std::string::npos && at + 1 < name.size() && std::isdigit(static_cast<unsigned char>(name[at + 1]))) {
        nth = std::atoi(name.c_str() + at + 1);
        name.resize(at);
    }
    for (const auto& control : ui::controls())
        if (control.label == name && nth-- == 0) return control.box;
    return std::nullopt;
}

struct Key { ImGuiKey imgui; int glfw; };
Key keyNamed(const std::string& name) {
    static const std::map<std::string, Key> keys{
        {"Escape", {ImGuiKey_Escape, GLFW_KEY_ESCAPE}}, {"Enter", {ImGuiKey_Enter, GLFW_KEY_ENTER}}, {"Tab", {ImGuiKey_Tab, GLFW_KEY_TAB}},
        {"Down", {ImGuiKey_DownArrow, GLFW_KEY_DOWN}}, {"Up", {ImGuiKey_UpArrow, GLFW_KEY_UP}}, {"Left", {ImGuiKey_LeftArrow, GLFW_KEY_LEFT}},
        {"Right", {ImGuiKey_RightArrow, GLFW_KEY_RIGHT}}, {"Backspace", {ImGuiKey_Backspace, GLFW_KEY_BACKSPACE}},
        {"Space", {ImGuiKey_Space, GLFW_KEY_SPACE}}, {"Control", {ImGuiMod_Ctrl, GLFW_KEY_LEFT_CONTROL}},
        {"Shift", {ImGuiMod_Shift, GLFW_KEY_LEFT_SHIFT}}, {",", {ImGuiKey_Comma, GLFW_KEY_COMMA}}};
    if (const auto it = keys.find(name); it != keys.end()) return it->second;
    if (name.size() == 1 && name[0] >= 'A' && name[0] <= 'Z')
        return {static_cast<ImGuiKey>(ImGuiKey_A + (name[0] - 'A')), GLFW_KEY_A + (name[0] - 'A')};
    if (name.size() > 1 && name[0] == 'F') {
        const int n = std::atoi(name.c_str() + 1);
        return {static_cast<ImGuiKey>(ImGuiKey_F1 + n - 1), GLFW_KEY_F1 + n - 1};
    }
    return {ImGuiKey_None, 0};
}

void keyEvent(const std::string& name, bool down) {
    const Key key = keyNamed(name);
    if (down && name != "Control") startFilm();
    if (down) held.insert(key.glfw);
    else held.erase(key.glfw);
    ui::playback.events.push_back([key, down] { ImGui::GetIO().AddKeyEvent(key.imgui, down); });
}
void button(int which, bool down) {
    if (!down) startFilm();
    ui::playback.events.push_back([which, down] { ImGui::GetIO().AddMouseButtonEvent(which, down); });
}

} // namespace

bool startCapture(const std::filesystem::path& script, const std::filesystem::path& pictures) {
    std::ifstream in(script);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const auto space = line.find(' ');
        steps.push_back({line.substr(0, space), space == std::string::npos ? "" : line.substr(space + 1)});
    }
    folder = pictures;
    std::filesystem::create_directories(folder);
    ui::playback.on = true;
    forcedScale = 1;
    return !steps.empty();
}

bool capturing() { return ui::playback.on; }
bool scriptedKey(int key) { return held.contains(key); }

bool stepCapture(GLFWwindow* window) {
    auto& play = ui::playback;
    if (!filming.empty() && play.clock + play.step >= filmStart + moments[moment] / 1000.0 - 0.004) {
        std::ostringstream name;
        name << filming << '_' << std::setw(3) << std::setfill('0') << moments[moment];
        picture = name.str();
        if (++moment == moments.size()) filming.clear();
    }
    if (waitFrames > 0) {
        --waitFrames;
        return true;
    }
    if (play.clock < waitUntil) return true;
    if (steps.empty()) {
        if (missed) std::cout << missed << " controls were not found\n";
        return false;
    }
    const Step step = steps.front();
    steps.pop_front();
    std::istringstream words(step.rest);
    const auto aimAt = [&]() -> bool {
        const auto box = find(step.rest);
        if (!box) {
            ++missed;
            std::cout << "Not found: " << step.rest << '\n';
            return false;
        }
        play.mouse = {box->cx(), box->cy()};
        return true;
    };
    if (step.verb == "size") {
        int w = 1440, h = 900;
        words >> w >> h;
#ifdef __APPLE__
        waifu::mac::setPixelSize(window, static_cast<int>(w * forcedScale), static_cast<int>(h * forcedScale));
#else
        glfwSetWindowSize(window, static_cast<int>(w * forcedScale), static_cast<int>(h * forcedScale));
#endif
        waitFrames = 3;
    } else if (step.verb == "scale") {
        words >> forcedScale;
        ui::setScale(forcedScale);
    } else if (step.verb == "still") {
        ui::still = step.rest != "off";
    } else if (step.verb == "loading") { // Holds the loading picture at so many percent, or lets it finish.
        app.loading = step.rest == "off" ? -1 : static_cast<float>(std::atof(step.rest.c_str())) / 100;
    } else if (step.verb == "wait") {
        double ms = 0;
        words >> ms;
        waitUntil = play.clock + ms / 1000;
    } else if (step.verb == "move") {
        words >> play.mouse.x >> play.mouse.y;
        waitFrames = 1;
    } else if (step.verb == "hover") {
        aimAt();
        waitFrames = 1;
    } else if (step.verb == "reveal") { // Scrolls until the control is in the middle part of the window.
        const float height = ImGui::GetIO().DisplaySize.y / ui::scale();
        if (!aimAt()) return true;
        const float y = play.mouse.y, middle = height * 0.5f;
        if (y > height * 0.25f && y < height * 0.8f) return true;
        play.mouse.y = middle;
        steps.push_front({"wait", "350"});
        steps.push_front({"wheel", std::to_string((middle - y) / 100)});
        waitFrames = 2;
    } else if (step.verb == "click" || step.verb == "right" || step.verb == "at") {
        const int which = step.verb == "right" ? 1 : 0;
        if (step.verb == "at") words >> play.mouse.x >> play.mouse.y;
        else if (!aimAt()) return true;
        steps.push_front({"up", std::to_string(which)});
        steps.push_front({"down", std::to_string(which)});
        waitFrames = 1;
    } else if (step.verb == "down" || step.verb == "up") {
        button(std::atoi(step.rest.c_str()), step.verb == "down");
        waitFrames = 1;
    } else if (step.verb == "drag") {
        float dx = 0, dy = 0;
        words >> dx >> dy;
        steps.push_front({"up", "0"});
        for (int i = 8; i >= 1; --i) {
            std::ostringstream to;
            to << play.mouse.x + dx * static_cast<float>(i) / 8 << ' ' << play.mouse.y + dy * static_cast<float>(i) / 8;
            steps.push_front({"move", to.str()});
        }
        steps.push_front({"down", "0"});
    } else if (step.verb == "wheel") {
        float notches = 0;
        words >> notches;
        play.events.push_back([notches] { ImGui::GetIO().AddMouseWheelEvent(0, notches); });
        waitFrames = 1;
    } else if (step.verb == "type") {
        play.events.push_back([text = step.rest] { ImGui::GetIO().AddInputCharactersUTF8(text.c_str()); });
        waitFrames = 1;
    } else if (step.verb == "press" || step.verb == "release") {
        keyEvent(step.rest, step.verb == "press");
        waitFrames = 1;
    } else if (step.verb == "key") { // Ctrl+K style, pressed and let go.
        std::vector<std::string> parts;
        std::string part;
        std::istringstream chord(step.rest);
        while (std::getline(chord, part, '+')) parts.push_back(part == "Ctrl" ? "Control" : part);
        for (const auto& name : parts) steps.push_front({"release", name});
        for (auto it = parts.rbegin(); it != parts.rend(); ++it) steps.push_front({"press", *it});
    } else if (step.verb == "update") { // What the updater would say: its stage, version, percent and marks.
        static const std::map<std::string, waifu::Updates::Stage> stages{
            {"source", waifu::Updates::Stage::Source}, {"unknown", waifu::Updates::Stage::Unknown}, {"checking", waifu::Updates::Stage::Checking},
            {"latest", waifu::Updates::Stage::UpToDate}, {"available", waifu::Updates::Stage::Available}, {"downloading", waifu::Updates::Stage::Downloading},
            {"ready", waifu::Updates::Stage::Ready}, {"failed", waifu::Updates::Stage::Failed}};
        waifu::Updates::Status status;
        std::string named, mark;
        words >> named >> status.version >> status.percent >> mark;
        if (const auto known = stages.find(named); known != stages.end()) status.stage = known->second;
        if (status.version == "-") status.version.clear();
        status.checked = std::time(nullptr);
        status.blocked = mark == "blocked";
        status.tried = mark == "tried" || status.blocked;
        status.full = mark == "full";
        app.updates.show(status);
    } else if (step.verb == "account") { // What the account would say: its stage, problem, code or plan, and what is used in percent.
        using Stage = waifu::Account::Stage;
        using Problem = waifu::Account::Problem;
        static const std::map<std::string, Stage> stages{{"off", Stage::Off}, {"out", Stage::SignedOut}, {"starting", Stage::Starting}, {"waiting", Stage::Waiting}, {"connected", Stage::Connected}};
        static const std::map<std::string, Problem> problems{{"offline", Problem::Offline}, {"busy", Problem::Busy}, {"expired", Problem::Expired},
            {"removed", Problem::Removed}, {"unsaved", Problem::NotSaved}, {"listed", Problem::StillListed}};
        waifu::Account::Status status;
        std::string named, problem, detail;
        int used = 0;
        words >> named >> problem >> detail >> used;
        if (const auto known = stages.find(named); known != stages.end()) status.stage = known->second;
        if (const auto known = problems.find(problem); known != problems.end()) status.problem = known->second;
        if (status.stage == Stage::Waiting) status.code = detail;
        else if (!detail.empty()) status.plan = waifu::AccountPlan{detail, 1200, 12 * used, 100, used, std::time(nullptr) + 14 * 24 * 60 * 60};
        app.account.show(status);
    } else if (step.verb == "drop") { // A file dropped on the window.
        app.scriptedDrop = waifu::pathFromUtf8(step.rest);
        waitFrames = 2;
    } else if (step.verb == "saveto") { // What Windows' save dialog would answer.
        app.scriptedFile = waifu::pathFromUtf8(step.rest);
    } else if (step.verb == "finish") { // Until a character is in her file, or added.
        if (app.transfer) steps.push_front(step);
        waitFrames = 1;
    } else if (step.verb == "shot") {
        picture = step.rest;
    } else if (step.verb == "film") { // The next press starts it.
        film = step.rest;
    } else if (step.verb == "controls") {
        std::ofstream out(folder / (step.rest + ".txt"));
        for (const auto& c : ui::controls()) out << c.label << '\t' << c.box.x << '\t' << c.box.y << '\t' << c.box.w << '\t' << c.box.h << '\n';
    } else {
        std::cout << "Unknown step: " << step.verb << '\n';
    }
    return true;
}

void takePicture(GLFWwindow* window) {
    if (picture.empty()) return;
    int w = 0, h = 0;
    glfwGetFramebufferSize(window, &w, &h);
    std::vector<unsigned char> pixels(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    stbi_flip_vertically_on_write(1);
    stbi_write_png_compression_level = 4;
    std::ofstream out(folder / (picture + ".png"), std::ios::binary);
    stbi_write_png_to_func([](void* to, void* data, int size) { static_cast<std::ofstream*>(to)->write(static_cast<const char*>(data), size); },
                           &out, w, h, 3, pixels.data(), w * 3);
    stbi_flip_vertically_on_write(0); // The app's own pictures are the right way up already.
    picture.clear();
}

} // namespace studio
