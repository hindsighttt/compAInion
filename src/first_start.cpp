#define _CRT_SECURE_NO_WARNINGS // For getenv.

#include "first_start.hpp"

#include "account.hpp"
#include "files.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include "windows_block.hpp"
#else
#include "mac/system.hpp"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace waifu {

namespace fs = std::filesystem;

fs::path projectFolder(const fs::path& executable) {
    // Prefer the folder this executable lives in, so an installed copy uses its own files. Fall back to the
    // source folder it was built from.
    for (auto candidate = executable.parent_path(); !candidate.empty(); candidate = candidate.parent_path()) {
        if (fs::is_regular_file(candidate / "tools" / "voice_chat.py")) return candidate;
        if (candidate == candidate.root_path()) break;
    }
    return pathFromUtf8(WAIFU_SYSTEM_PROMPT_PATH).parent_path();
}
fs::path projectPython(const fs::path& project) {
#ifdef _WIN32
    // The installer ships its own Python; a source checkout uses the virtual environment Setup.cmd creates.
    const auto bundled = project / "runtime" / "python" / "python.exe";
    return fs::is_regular_file(bundled) ? bundled : project / "build" / "stt-venv" / "Scripts" / "python.exe";
#else
    return project / "build" / "stt-venv" / "bin" / "python"; // What the setup for macOS creates.
#endif
}

// ----- How far it got ------------------------------------------------------------------------------
std::optional<FirstStartProgress> FirstStartProgress::load(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    FirstStartProgress p;
    std::string name;
    while (in >> name) {
        std::string value;
        if (!(in >> std::quoted(value))) break;
        if (name == "done") p.done = value == "1";
        else if (name == "sample") p.sample = value == "1";
        else if (name == "step") p.step = std::clamp(std::atoi(value.c_str()), 0, 7);
        else if (name == "reached") p.reached = std::clamp(std::atoi(value.c_str()), 0, 7);
        else if (name == "you") p.you = value;
        else if (name == "her") p.her = value;
        else if (name == "personality") p.personality = value;
        else if (name == "character") p.character = value;
        else if (name == "model") p.model = pathFromUtf8(value);
    }
    p.reached = std::max(p.reached, p.step);
    return p;
}
void FirstStartProgress::save(const fs::path& file) const {
    fs::create_directories(file.parent_path());
    replaceFile(file, "Could not save how far the setup got", [&](auto& out) {
        const auto line = [&](const char* name, const std::string& value) { out << name << ' ' << std::quoted(value) << '\n'; };
        line("done", done ? "1" : "0");
        if (done) return; // Nothing else is needed any more.
        line("step", std::to_string(step));
        line("reached", std::to_string(reached));
        line("you", you);
        line("her", her);
        line("personality", personality);
        line("character", character);
        line("model", utf8(model));
        line("sample", sample ? "1" : "0");
    }, std::ios::binary);
}

FirstStartNeed firstStartNeed(const fs::path& progress, const fs::path& characters, const fs::path& voice, bool website) {
    if (const auto saved = FirstStartProgress::load(progress); saved && !saved->done) return FirstStartNeed::Setup;
    else if (!saved) {
        std::error_code ignored;
        const bool used = fs::exists(voice / "status.txt", ignored) || fs::exists(voice / "controls.cfg", ignored) ||
                          fs::directory_iterator(characters, ignored) != fs::directory_iterator{};
        if (!used) return FirstStartNeed::Setup;
    }
    if (website) return loadAccountToken(voice / "account.key").empty() ? FirstStartNeed::SignIn : FirstStartNeed::No;
    for (const auto& key : keyInfo)
        if (key.required && !keyFromEnvironment(key) && readKeyFile(voice / key.file).empty()) return FirstStartNeed::KeysMissing;
    return FirstStartNeed::No;
}

// ----- Keys ----------------------------------------------------------------------------------------
std::string readKeyFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
    return trimmed(text);
}
void writeSmallFile(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    replaceFile(path, ("Could not save " + path.filename().string()).c_str(), [&](auto& out) { out << text << '\n'; }, std::ios::binary);
}
bool keyFromEnvironment(const KeyInfo& key) {
    // Under a voice session the session says which ones were set, because it hands Studio all of them.
    const char* listed = std::getenv("WAIFU_ENVIRONMENT_KEYS");
    const char* value = std::getenv(key.variable);
    return (value && !trimmed(value).empty()) || (listed && std::string_view(listed).find(key.variable) != std::string_view::npos);
}

namespace {
#ifdef _WIN32
KeyCheck::Result ask(std::size_t service, const std::string& key) {
    struct Address { const wchar_t *host, *path; };
    static constexpr std::array<Address, 3> addresses{{ // Each only reads the account's balance or use.
        {L"api.deepseek.com", L"/user/balance"}, {L"api.fish.audio", L"/wallet/self/api-credit"}, {L"api.tavily.com", L"/usage"}}};
    struct Close { void operator()(void* handle) const { WinHttpCloseHandle(handle); } };
    using Handle = std::unique_ptr<void, Close>;
    const Handle session(WinHttpOpen(L"compAInion", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return KeyCheck::Result::Unknown;
    WinHttpSetTimeouts(session.get(), 8000, 8000, 8000, 12000);
    const Handle connection(WinHttpConnect(session.get(), addresses[service].host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) return KeyCheck::Result::Unknown;
    const Handle request(WinHttpOpenRequest(connection.get(), L"GET", addresses[service].path, nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request) return KeyCheck::Result::Unknown;
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER; // The key must not follow a redirect to somewhere else.
    WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof(never));
    const std::wstring header = L"Authorization: Bearer " + std::wstring(key.begin(), key.end()); // Plain ASCII.
    if (!WinHttpSendRequest(request.get(), header.c_str(), static_cast<DWORD>(header.size()), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr))
        return KeyCheck::Result::Unknown;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        return KeyCheck::Result::Unknown;
    if (status == 401 || status == 403) return KeyCheck::Result::Bad;
    return status >= 200 && status < 300 ? KeyCheck::Result::Good : KeyCheck::Result::Unknown;
}

struct Closer { void operator()(void* handle) const { CloseHandle(handle); } };
using Owned = std::unique_ptr<void, Closer>;
Owned owned(HANDLE handle) { return Owned(handle == INVALID_HANDLE_VALUE ? nullptr : handle); }

struct Child { Owned process, input, output; DWORD error = 0; }; // error: why there is no process.
// Starts a program without a window. Its errors go to the file, or nowhere.
Child launch(std::wstring command, const fs::path& folder, const fs::path& errors) {
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    HANDLE childIn{}, ourIn{}, ourOut{}, childOut{};
    Child child;
    if (!CreatePipe(&childIn, &ourIn, &inheritable, 0)) return child;
    const Owned in(childIn);
    child.input.reset(ourIn);
    if (!CreatePipe(&ourOut, &childOut, &inheritable, 0)) return child;
    const Owned out(childOut);
    child.output.reset(ourOut);
    SetHandleInformation(ourIn, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(ourOut, HANDLE_FLAG_INHERIT, 0);
    const Owned log = owned(CreateFileW(errors.empty() ? L"NUL" : errors.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                                        errors.empty() ? OPEN_EXISTING : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    STARTUPINFOW info{};
    info.cb = sizeof(info);
    info.dwFlags = STARTF_USESTDHANDLES;
    info.hStdInput = childIn;
    info.hStdOutput = childOut;
    info.hStdError = log.get();
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, folder.c_str(), &info, &process)) {
        child.error = GetLastError();
        return child;
    }
    CloseHandle(process.hThread);
    child.process.reset(process.hProcess);
    return child;
}
std::wstring quoted(const fs::path& file) { return L"\"" + file.native() + L"\""; }

// The first line a program prints, or nothing when it doesn't run or takes longer than ten seconds.
std::string firstLine(const std::wstring& command, const fs::path& folder, bool& blocked) {
    auto child = launch(command, folder, {});
    blocked = blockedByAppControl(child.error);
    if (!child.process) return {};
    child.input.reset();
    if (WaitForSingleObject(child.process.get(), 10000) != WAIT_OBJECT_0) {
        TerminateProcess(child.process.get(), 1);
        return {};
    }
    char text[256];
    DWORD read = 0;
    if (!ReadFile(child.output.get(), text, sizeof(text), &read, nullptr)) return {};
    const std::string said(text, read);
    return trimmed(said.substr(0, said.find('\n')));
}
#else
KeyCheck::Result ask(std::size_t service, const std::string& key) {
    static constexpr std::array<const char*, 3> addresses{ // Each only reads the account's balance or use.
        "https://api.deepseek.com/user/balance", "https://api.fish.audio/wallet/self/api-credit", "https://api.tavily.com/usage"};
    mac::HttpRequest request;
    request.url = addresses[service];
    request.headers = {"Authorization: Bearer " + key};
    request.timeoutSeconds = 12;
    request.followRedirects = false; // The key must not follow a redirect to somewhere else.
    const int status = mac::fetch(request).status;
    if (status == 401 || status == 403) return KeyCheck::Result::Bad;
    return status >= 200 && status < 300 ? KeyCheck::Result::Good : KeyCheck::Result::Unknown;
}

// Where programs are looked for. An app opened from Finder only knows the system's own folders, not Homebrew's.
std::vector<fs::path> programFolders() {
    std::vector<fs::path> folders;
    const char* path = std::getenv("PATH");
    std::istringstream listed(std::string(path ? path : "") + ":/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin");
    for (std::string folder; std::getline(listed, folder, ':');)
        if (!folder.empty() && std::ranges::find(folders, fs::path(folder)) == folders.end()) folders.emplace_back(folder);
    return folders;
}
std::vector<fs::path> programs(const char* name) {
    std::vector<fs::path> found;
    std::error_code ignored;
    for (const auto& folder : programFolders()) {
        // Without Apple's developer tools this one only opens a window that offers to install them.
        if (folder == "/usr/bin" && std::string_view(name) == "python3" && !fs::exists("/Library/Developer/CommandLineTools/usr/bin/python3", ignored) &&
            !fs::exists("/Applications/Xcode.app/Contents/Developer/usr/bin/python3", ignored)) continue;
        if (const auto file = folder / name; fs::is_regular_file(file, ignored) && access(file.c_str(), X_OK) == 0) found.push_back(file);
    }
    return found;
}

struct Child { pid_t process = 0; int input = -1, output = -1; };
void closeEnd(int& end) {
    if (end >= 0) close(end);
    end = -1;
}
// Starts a program. Its errors go to the file, or nowhere.
Child launch(const std::vector<std::string>& command, const fs::path& folder, const fs::path& errors) {
    int in[2]{-1, -1}, out[2]{-1, -1};
    Child child;
    if (pipe(in) != 0) return child;
    if (pipe(out) != 0) {
        closeEnd(in[0]);
        closeEnd(in[1]);
        return child;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations" // The new name only exists from macOS 26 on.
    posix_spawn_file_actions_addchdir_np(&actions, folder.c_str());
#pragma clang diagnostic pop
    posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, errors.empty() ? "/dev/null" : errors.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT); // Only the three above are passed on.
    std::vector<char*> arguments;
    for (const auto& argument : command) arguments.push_back(const_cast<char*>(argument.c_str()));
    arguments.push_back(nullptr);
    // It may look for programs too, such as node.
    std::string path = "PATH=";
    for (const auto& each : programFolders()) path += (path.size() > 5 ? ":" : "") + each.string();
    std::vector<char*> environment{path.data()};
    for (char** each = environ; *each; ++each)
        if (std::strncmp(*each, "PATH=", 5) != 0) environment.push_back(*each);
    environment.push_back(nullptr);
    if (posix_spawn(&child.process, command[0].c_str(), &actions, &attributes, arguments.data(), environment.data()) != 0) child.process = 0;
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    closeEnd(in[0]);
    closeEnd(out[1]);
    for (const int end : {in[1], out[0]}) fcntl(end, F_SETFD, FD_CLOEXEC);
    fcntl(in[1], F_SETNOSIGPIPE, 1); // Writing to a helper that is gone must not end the app.
    child.input = in[1];
    child.output = out[0];
    if (!child.process) {
        closeEnd(child.input);
        closeEnd(child.output);
    }
    return child;
}
// Waits for it to end, and ends it when that takes too long.
void finish(pid_t process, int milliseconds) {
    for (int waited = 0; waited < milliseconds; waited += 10) {
        if (waitpid(process, nullptr, WNOHANG) != 0) return;
        usleep(10000);
    }
    kill(process, SIGKILL);
    waitpid(process, nullptr, 0);
}

// The first line a program prints, or nothing when it doesn't run or takes longer than ten seconds.
std::string firstLine(const std::vector<std::string>& command, const fs::path& folder) {
    auto child = launch(command, folder, {});
    if (!child.process) return {};
    closeEnd(child.input);
    std::string said;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (said.find('\n') == std::string::npos && said.size() < 256) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
        pollfd waiting{child.output, POLLIN, 0};
        if (left <= 0 || poll(&waiting, 1, static_cast<int>(left)) <= 0) break;
        char text[256];
        const auto count = ::read(child.output, text, sizeof(text));
        if (count <= 0) break;
        said.append(text, static_cast<std::size_t>(count));
    }
    closeEnd(child.output);
    finish(child.process, 1000);
    return trimmed(said.substr(0, said.find('\n')));
}
#endif

std::pair<int, int> versionIn(const std::string& text) {
    const auto digit = std::ranges::find_if(text, [](unsigned char c) { return c >= '0' && c <= '9'; });
    int major = 0, minor = 0;
    char dot{};
    std::istringstream(std::string(digit, text.end())) >> major >> dot >> minor;
    return {major, minor};
}
} // namespace

void KeyCheck::start(std::size_t service, std::string key) {
    shared_ = std::make_shared<std::atomic<Result>>(Result::Checking);
    if (service >= 3 || !plausibleKey(key)) {
        *shared_ = Result::Bad;
        return;
    }
    std::thread([shared = shared_, service, key = std::move(key)] {
        try {
            *shared = ask(service, key);
        } catch (const std::exception&) {
            *shared = Result::Unknown;
        }
    }).detach();
}

std::shared_ptr<PartsCheck> checkParts(const fs::path& project) {
    auto check = std::make_shared<PartsCheck>();
#ifdef _WIN32
    std::thread([check, project] {
        const auto answer = [](PartsCheck::Part& part, const std::wstring& command, const fs::path& folder, std::pair<int, int> needed) {
            const auto line = firstLine(command, folder, part.blocked);
            const auto version = versionIn(line);
            part.found = part.blocked ? "Blocked" : line.empty() || version.first == 0 ? "Not found" : "Only " + std::to_string(version.first) + "." + std::to_string(version.second);
            part.state = version >= needed ? PartsCheck::State::Good : PartsCheck::State::Missing;
        };
        const auto python = projectPython(project);
        answer(check->python, (fs::is_regular_file(python) ? quoted(python) : std::wstring(L"python")) + L" --version", project, {3, 10});
        const auto bundled = project / "runtime" / "node" / "node.exe";
        answer(check->node, (fs::is_regular_file(bundled) ? quoted(bundled) : std::wstring(L"node")) + L" --version", project, {20, 0});
        check->voice.state = fs::is_regular_file(project / "build" / "Release" / "play_lipsync.mjs") ? PartsCheck::State::Good : PartsCheck::State::Missing;
    }).detach();
#else
    std::thread([check, project] {
        // The first one that is new enough. Several may be installed, and Apple's own Python is an old one.
        const auto answer = [&](PartsCheck::Part& part, const std::vector<fs::path>& candidates, std::pair<int, int> needed) {
            std::pair<int, int> best{};
            for (const auto& file : candidates) {
                best = std::max(best, versionIn(firstLine({utf8(file), "--version"}, project)));
                if (best >= needed) break;
            }
            part.found = best.first == 0 ? "Not found" : "Only " + std::to_string(best.first) + "." + std::to_string(best.second);
            part.state = best >= needed ? PartsCheck::State::Good : PartsCheck::State::Missing;
        };
        const auto python = projectPython(project);
        answer(check->python, fs::is_regular_file(python) ? std::vector{python} : programs("python3"), {3, 10});
        answer(check->node, programs("node"), {20, 0});
        check->voice.state = fs::is_regular_file(project / "build" / "Release" / "play_lipsync.mjs") ? PartsCheck::State::Good : PartsCheck::State::Missing;
    }).detach();
#endif
    return check;
}

// ----- The helper ----------------------------------------------------------------------------------
FirstStartHelper::FirstStartHelper(const fs::path& project, const fs::path& voice) {
    const auto python = projectPython(project);
    if (!fs::is_regular_file(python)) return;
    std::error_code ignored;
    fs::create_directories(voice, ignored);
#ifdef _WIN32
    auto child = launch(quoted(python) + L" -u " + quoted(project / "tools" / "first_start.py") + L" " + quoted(voice), project, voice / "first-start.log");
    if (!child.process) return;
    process_ = child.process.release();
    input_ = child.input.release();
    output_ = child.output.release();
#else
    const auto child = launch({utf8(python), "-u", utf8(project / "tools" / "first_start.py"), utf8(voice)}, project, voice / "first-start.log");
    if (!child.process) return;
    process_ = child.process;
    input_ = child.input;
    output_ = child.output;
#endif
    running_ = true;
    reader_ = std::thread([this] {
        std::string line;
        char block[1024];
#ifdef _WIN32
        DWORD read = 0;
        while (ReadFile(output_, block, sizeof(block), &read, nullptr) && read) {
#else
        for (std::size_t read = 0;;) {
            const auto count = ::read(output_, block, sizeof(block));
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) break;
            read = static_cast<std::size_t>(count);
#endif
            for (const char c : std::string_view(block, read)) {
                if (c != '\n') {
                    line += c;
                    continue;
                }
                std::vector<std::string> fields;
                std::istringstream parts(line);
                for (std::string field; std::getline(parts, field, '\t');) {
                    if (!field.empty() && field.back() == '\r') field.pop_back();
                    fields.push_back(std::move(field));
                }
                line.clear();
                if (fields.empty()) continue;
                const std::lock_guard hold(lock_);
                said_.push_back(std::move(fields));
            }
        }
        running_ = false;
    });
}
FirstStartHelper::~FirstStartHelper() {
    if (!process_) return;
#ifdef _WIN32
    CloseHandle(input_);
    if (WaitForSingleObject(process_, 2500) != WAIT_OBJECT_0) TerminateProcess(process_, 1);
    if (reader_.joinable()) reader_.join();
    CloseHandle(output_);
    CloseHandle(process_);
#else
    closeEnd(input_);
    finish(process_, 2500);
    if (reader_.joinable()) reader_.join();
    closeEnd(output_);
#endif
}
void FirstStartHelper::tell(std::string_view command) {
    if (!process_ || !running_) return;
    const std::string line = std::string(command) + "\n";
#ifdef _WIN32
    DWORD written = 0;
    WriteFile(input_, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
#else
    for (std::size_t sent = 0; sent < line.size();) {
        const auto count = write(input_, line.data() + sent, line.size() - sent);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break; // It is gone.
        sent += static_cast<std::size_t>(count);
    }
#endif
}
std::vector<std::vector<std::string>> FirstStartHelper::read() {
    const std::lock_guard hold(lock_);
    return std::exchange(said_, {});
}

} // namespace waifu
