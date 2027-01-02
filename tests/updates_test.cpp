// Checks how updates are found, downloaded and installed. tools/test_updates.py runs it, with a server on this
// computer in GitHub's place:
//   python tools/run_tests.py updates
//
//   updates_test rules                                              versions, GitHub's answer, command lines, notes
//   updates_test run <home> <project> <version> <step>...           what the app's updater does. Prints every change
//   updates_test start <home> <project> <version> [--startup]       what the app does when it starts
// Under any other name it stands in for the installer, or for the Python that runs a voice session: it writes down
// how it was started.
#include "updates.hpp"

#include "files.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using waifu::LatestRelease;
using waifu::Release;
using waifu::Updates;

namespace {

int failures = 0;
void check(bool good, const char* what) {
    if (good) return;
    ++failures;
    std::printf("FAILED: %s\n", what);
}

const std::string digest(64, 'a');
struct Answer {
    std::string tag = "v0.10.0", draft = "false", early = "false", name = "compAInion-Setup-0.10.0.exe", size = "119444681",
                url = "https://github.com/hindsighttt/compAInion/releases/download/v0.10.0/compAInion-Setup-0.10.0.exe", hash = "\"sha256:" + digest + "\"";
    [[nodiscard]] std::string json() const {
        return "{\"tag_name\":\"" + tag + "\",\"draft\":" + draft + ",\"prerelease\":" + early +
               ",\"body\":\"Quotes \\\" and \\u00e9 and [brackets]\",\"assets\":[{\"name\":\"notes.txt\",\"size\":1},{\"name\":\"" + name +
               "\",\"size\":" + size + ",\"digest\":" + hash + ",\"browser_download_url\":\"" + url + "\"}],\"n\":-1.5e3,\"x\":null}";
    }
};
LatestRelease read(const std::string& json, const char* running = "0.9.2") {
    Release release;
    return waifu::readLatestRelease(json, running, release);
}

void versions() {
    const auto newer = [](const char* a, const char* b) { return waifu::newerVersion(a, b); };
    check(newer("0.10.0", "0.9.2"), "0.10.0 is newer than 0.9.2");
    check(newer("1.0", "0.99.99"), "1.0 is newer than 0.99.99");
    check(newer("0.9.2.1", "0.9.2"), "a fourth number counts");
    check(!newer("0.9.2", "0.9.2") && !newer("0.9", "0.9.0"), "the same version isn't newer");
    check(!newer("0.9.1", "0.9.2") && !newer("0.9.2", "0.10.0"), "an older version isn't newer");
    for (const char* wrong : {"", "1", "1.", ".1", "1..2", "v1.2.3", "1.2.3-beta", "1.2.x", "1.2.3.4.5", "1.-2", " 1.2", "9999999.0"})
        check(!newer(wrong, "0.0.1") && !newer("9.9.9", wrong), "text that isn't a version is never newer");
}

void releases() {
    Release release;
    check(waifu::readLatestRelease(Answer{}.json(), "0.9.2", release) == LatestRelease::Newer, "a good release is accepted");
    check(release == Release{"0.10.0", digest, 119444681}, "a good release is read");
    const auto with = [](std::string Answer::*field, std::string value) {
        Answer answer;
        answer.*field = std::move(value);
        return read(answer.json());
    };
    using enum LatestRelease;
    check(read(Answer{}.json(), "0.10.0") == NothingNewer && read(Answer{}.json(), "0.11.0") == NothingNewer, "the same or an older release is left alone");
    check(with(&Answer::draft, "true") == NothingNewer && with(&Answer::early, "true") == NothingNewer, "drafts and prereleases are left alone");
    check(with(&Answer::draft, "null") == Unusable && with(&Answer::early, "\"false\"") == Unusable, "draft and prerelease have to be said");
    for (const char* tag : {"0.10.0", "v0.10.0-rc1", "v", "", "latest", "v0.11.0"}) check(with(&Answer::tag, tag) == Unusable, "an unexpected tag");
    for (const char* name : {"compAInion-Setup-0.10.1.exe", "compAInion-Setup-0.10.0.exe.zip", "compainion-setup-0.10.0.exe", "Setup.exe"})
        check(with(&Answer::name, name) == Unusable, "another file name");
    for (const char* url : {"http://github.com/hindsighttt/compAInion/releases/download/v0.10.0/compAInion-Setup-0.10.0.exe",
                            "https://github.com.evil.example/hindsighttt/compAInion/releases/download/v0.10.0/compAInion-Setup-0.10.0.exe",
                            "https://github.com/someone/compAInion/releases/download/v0.10.0/compAInion-Setup-0.10.0.exe",
                            "https://github.com/hindsighttt/compAInion/releases/download/../../../../x/compAInion-Setup-0.10.0.exe",
                            "https://github.com/hindsighttt/compAInion/releases/download/v0.9.9/compAInion-Setup-0.10.0.exe", ""})
        check(with(&Answer::url, url) == Unusable, "another address");
    for (const std::string& hash : {std::string("null"), std::string("\"\""), "\"" + digest + "\"", "\"md5:" + digest + "\"", "\"sha256:" + digest + "a\"",
                                    "\"sha256:" + std::string(64, 'g') + "\""})
        check(with(&Answer::hash, hash) == Unusable, "a missing or wrong digest");
    for (const char* size : {"0", "1000", "-119444681", "1.19e8", "99999999999", "99999999999999999999", "\"119444681\""})
        check(with(&Answer::size, size) == Unusable, "an implausible size");
    for (const char* json : {"", "[]", "{}", "null", "{\"tag_name\":", "{\"tag_name\":\"v0.10.0\",\"draft\":false,\"prerelease\":false}", "<html>"})
        check(read(json) == Unusable, "an answer that isn't a release");
    const auto good = Answer{}.json();
    check(read(good + "x") == Unusable && read(good.substr(0, good.size() - 1)) == Unusable, "a damaged answer");
    check(read(std::string(100000, '[')) == Unusable, "an endless list");
}

void twoVersions(const fs::path& folder) {
    Release release;
    Answer website;
    website.url = "https://github.com/hindsighttt/compAInion-releases/releases/download/v0.10.0/compAInion-Setup-0.10.0.exe";
    using enum LatestRelease;
    check(waifu::readLatestRelease(website.json(), "0.9.2", release, true) == Newer, "the website's version takes its own releases");
    check(waifu::readLatestRelease(Answer{}.json(), "0.9.2", release, true) == Unusable, "and never GitHub's");
    check(read(website.json()) == Unusable, "GitHub's version never takes the website's");
    const auto project = folder / "copy";
    fs::create_directories(project);
    const auto github = waifu::updatePlace(project);
    std::ofstream(project / waifu::websiteMark) << "x";
    const auto marked = waifu::updatePlace(project);
    check(!github.website && marked.website, "the mark makes it the website's version");
    check(github.folder != marked.folder && github.options == marked.options, "they keep their downloads apart");
}

void commands() {
#ifdef _WIN32
    // The same rules every program's own arguments are split by.
    for (const wchar_t* folder : {L"C:\\Apps\\compAInion", L"C:\\My Apps\\comp AI nion", L"C:\\with space\\", L"C:\\", L"C:\\caf\u00e9 \u4e2d", L"a\\\"b c\\\\"}) {
        const fs::path installer = L"C:\\Users\\A B\\compAInion-Setup-0.10.0.exe";
        const auto command = waifu::installerCommand(installer, folder, true);
        int count = 0;
        wchar_t** parts = CommandLineToArgvW(command.c_str(), &count);
        check(count == 5 && installer.native() == parts[0] && !wcscmp(parts[1], L"--update") && !wcscmp(parts[2], L"--folder") &&
              !wcscmp(parts[3], folder) && !wcscmp(parts[4], L"--startup"), "a folder arrives as it was written");
        LocalFree(parts);
    }
#endif
    check(waifu::installerCommand(L"a.exe", L"C:\\x", false).find(L"--startup") == std::wstring::npos, "--startup is only passed on");
}

void notes(const fs::path& folder) {
    waifu::UpdateState state{123, 456, {"0.10.0", digest, 119444681}, "0.10.0", "0.10.0"};
    state.save(folder);
    const auto same = waifu::UpdateState::load(folder);
    check(same.checked == 123 && same.asked == 456 && same.release == state.release && same.tried == "0.10.0" && same.blocked == "0.10.0", "what was saved is loaded");
    std::ofstream(folder / "state.cfg") << "asked 7\nversion ..\\..\\evil\nsize 119444681\nsha256 " << digest << '\n';
    check(waifu::UpdateState::load(folder).release.version.empty() && waifu::UpdateState::load(folder).asked == 7, "a version that isn't one is dropped");
    std::ofstream(folder / "state.cfg", std::ios::binary) << std::string("\0\xff garbage", 10);
    check(waifu::UpdateState::load(folder).release.version.empty(), "a damaged file means nothing is known");
    std::ofstream(folder / "options.cfg") << "backdrop 1\nupdates 0\n";
    check(!waifu::automaticUpdates(folder / "options.cfg"), "the switch is off");
    std::ofstream(folder / "options.cfg") << "backdrop 1\n";
    check(waifu::automaticUpdates(folder / "options.cfg") && waifu::automaticUpdates(folder / "missing.cfg"), "the switch is on by default");
}

waifu::UpdatePlace placeOf(wchar_t** arguments) {
    const fs::path home = arguments[0];
    return {home / "updates", arguments[1], home / "options.cfg", waifu::utf8(arguments[2]), waifu::websiteCopy(arguments[1])};
}

int run(int count, wchar_t** steps) {
    using namespace std::chrono_literals;
    Updates updates;
    std::string said;
    const auto look = [&] {
        static constexpr const char* names[]{"source", "unknown", "checking", "latest", "available", "downloading", "ready", "failed"};
        const auto status = updates.status();
        std::string now = names[static_cast<int>(status.stage)];
        if (!status.version.empty()) now += " " + status.version;
        if (status.tried) now += " tried";
        if (status.blocked) now += " blocked";
        if (status.full) now += " full";
        if (now != said) std::printf("%s\n", (said = now).c_str());
        std::fflush(stdout);
        return status;
    };
    for (int i = 3; i < count; ++i) {
        const std::wstring step = steps[i];
        const auto until = std::chrono::steady_clock::now() + 30s;
        if (step == L"open") updates.start(placeOf(steps), 0);
        else if (step == L"open-later") updates.start(placeOf(steps), 3600);
        else if (step == L"check") updates.check();
        else if (step == L"download") updates.download();
        else if (step == L"switch-off" || step == L"switch-on") {
            std::ofstream(placeOf(steps).options) << "updates " << (step == L"switch-on") << '\n';
            updates.switched();
        } else if (step == L"restart") {
            updates.restart();
            while (!updates.takeRestart() && look().stage != Updates::Stage::Failed && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(5ms);
            std::printf("restart %s\n", updates.status().restarting ? "yes" : "no");
        } else if (step.starts_with(L"for:")) { // Until it says so.
            const auto wanted = waifu::utf8(step.substr(4));
            do look();
            while (said != wanted && (std::this_thread::sleep_for(2ms), std::chrono::steady_clock::now() < until));
            if (said != wanted) return std::printf("never said %s\n", wanted.c_str()), 1;
        } else if (step.starts_with(L"wait:")) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::stoi(step.substr(5)));
            while (std::chrono::steady_clock::now() < end) look(), std::this_thread::sleep_for(2ms);
        } else if (step == L"stop") {
            const auto began = std::chrono::steady_clock::now();
            updates.stop();
            std::printf("stopped in %lld ms\n", static_cast<long long>((std::chrono::steady_clock::now() - began) / 1ms));
        } else return std::printf("unknown step\n"), 1;
    }
    return 0;
}

#ifdef _WIN32 // A Mac has no installer to stand in for.
// Next to the program: its name, how it was started, and by whom.
int standIn(const fs::path& self) {
    const fs::path folder = self.parent_path();
    std::ofstream(folder / (self.stem().native() + L".started.txt"), std::ios::app) << waifu::utf8(fs::path(GetCommandLineW())) << '\n';
    for (int i = 0; i < 300 && self.stem() == "python" && fs::exists(folder / "hold"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    wchar_t restart[1024]{};
    // A voice session whose Studio was closed to update.
    if (self.stem() == "python" && fs::exists(folder / "press-restart") && GetEnvironmentVariableW(L"WAIFU_UPDATE_RESTART_FILE", restart, 1024)) {
        fs::remove(folder / "press-restart");
        std::ofstream{fs::path(restart)};
        return 1; // As when she was in the middle of a reply.
    }
    return 0;
}
#endif

} // namespace

int wmain(int count, wchar_t** arguments) {
#ifdef _WIN32
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    if (fs::path(self).stem() != "updates_test") return standIn(self);
#endif
    const std::wstring mode = count > 1 ? arguments[1] : L"";
    if (mode == L"run" && count > 5) return run(count - 2, arguments + 2);
    if (mode == L"start" && count > 4) {
        const bool startup = count > 5 && !wcscmp(arguments[5], L"--startup");
        std::printf("%s\n", waifu::startInstallerByItself(placeOf(arguments + 2), startup) ? "installs" : "opens");
        return 0;
    }
    if (mode != L"rules" || count != 3) return std::printf("See the top of tests/updates_test.cpp\n"), 2;
    versions();
    releases();
    commands();
    twoVersions(arguments[2]);
    notes(arguments[2]);
    if (!failures) std::printf("All good\n");
    return failures != 0;
}

#ifndef _WIN32
// The arguments the way Windows gives them.
int main(int count, char** arguments) {
    std::vector<std::wstring> kept;
    for (int i = 0; i < count; ++i) kept.push_back(fs::path(arguments[i]).wstring());
    std::vector<wchar_t*> wide;
    for (auto& argument : kept) wide.push_back(argument.data());
    return wmain(count, wide.data());
}
#endif
