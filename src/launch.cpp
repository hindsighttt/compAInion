#include "launch.hpp"
#include "files.hpp"
#include "first_start.hpp"
#include "updates.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include "wide_text.hpp"
#include "windows_block.hpp"
#endif
#ifdef __APPLE__
#include "mac/system.hpp"
#include "mac/window.hpp"
#include <cerrno>
#include <fcntl.h>
#include <libproc.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace waifu {

namespace fs = std::filesystem;

fs::path environmentPath(const char* variable) {
#ifdef _WIN32
    const std::string_view name(variable);
    const std::wstring wideName(name.begin(), name.end());
    wchar_t* value = nullptr;
    _wdupenv_s(&value, nullptr, wideName.c_str());
    const std::unique_ptr<wchar_t, decltype(&std::free)> selected(value, &std::free);
    if (selected && *selected) return selected.get();
#else
    if (const auto* selected = std::getenv(variable); selected && *selected) {
        return pathFromUtf8(selected);
    }
#ifdef __APPLE__
    // Windows' folder for an app's own files. The variable still wins, which is how tests stay out of the real one.
    if (std::string_view(variable) == "LOCALAPPDATA")
        if (const auto home = environmentPath("HOME"); !home.empty()) return home / "Library" / "Application Support";
#endif
#endif
    return {};
}

#ifdef _WIN32
fs::path runningExecutable() {
    std::wstring name(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (!length || length == name.size()) throw std::runtime_error("Could not locate compAInion.exe");
    name.resize(length);
    return fs::path(name);
}

void attachParentConsole() {
    const auto redirected = [](DWORD id) {
        const HANDLE handle = GetStdHandle(id);
        return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
    };
    if (redirected(STD_OUTPUT_HANDLE) || redirected(STD_ERROR_HANDLE)) return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
    std::cout.clear();
    std::cerr.clear();
}

namespace {
// The last part of the voice session log, for the error dialog.
std::wstring logTail(const fs::path& file, std::size_t bytes = 1200) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    in.seekg(0, std::ios::end);
    const auto size = static_cast<std::size_t>(in.tellg());
    in.seekg(static_cast<std::streamoff>(size > bytes ? size - bytes : 0));
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return wide(text);
}

// Windows' own words for a blocked file, which Python repeats when it can't load a library.
std::wstring blockedMessage() {
    wchar_t text[512]{};
    std::wstring message(text, FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, blockedByPolicy, 0, text, 512, nullptr));
    while (!message.empty() && iswspace(message.back())) message.pop_back();
    return message;
}

// How Studio tells the process that started its voice session to install an update after it: by making this file.
constexpr const wchar_t* restartVariable = L"WAIFU_UPDATE_RESTART_FILE";

std::vector<unsigned long> copiesOf(const fs::path& executable, bool sameName) {
    std::vector<unsigned long> found;
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return found;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(all, &entry); more; more = Process32NextW(all, &entry)) {
        if (entry.th32ProcessID == GetCurrentProcessId() || _wcsicmp(executable.filename().c_str(), entry.szExeFile) != 0) continue;
        if (!sameName) {
            const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
            std::wstring path(32768, L'\0');
            DWORD length = static_cast<DWORD>(path.size());
            const bool known = process && QueryFullProcessImageNameW(process, 0, path.data(), &length);
            if (process) CloseHandle(process);
            path.resize(known ? length : 0);
            std::error_code ignored;
            if (known && !fs::equivalent(path, executable, ignored)) continue; // One we can't look at may be ours.
        }
        found.push_back(entry.th32ProcessID);
    }
    CloseHandle(all);
    return found;
}

} // namespace

int startVoiceSession(const fs::path& executable, bool startup, bool& update) {
    const auto fail = [](const std::wstring& message) {
        MessageBoxW(nullptr, message.c_str(), L"compAInion voice chat", MB_OK | MB_ICONERROR);
        return 1;
    };
    const auto project = projectFolder(executable);
    const auto python = projectPython(project);
    const auto script = project / "tools" / "voice_chat.py";
    if (!fs::is_regular_file(python) || !fs::is_regular_file(script)) {
        return fail(L"Voice chat isn't set up yet. Run \"Setup.cmd\" in the compAInion folder once, "
                    L"or start compAInion.exe --viewer-only to open Studio without voice.");
    }

    const auto logFile = project / "build" / "voice-chat" / "session.log";
    std::error_code ignored;
    fs::create_directories(logFile.parent_path(), ignored);
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    const HANDLE log = CreateFileW(logFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    const HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const auto closeHandles = [&] {
        if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
        if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    };

    const auto quote = [](const fs::path& file) { return L"\"" + file.native() + L"\""; };
    // -u: unbuffered, so the log is complete even if the session is killed.
    auto command = quote(python) + L" -u " + quote(script) + L" --viewer-exe " + quote(executable);
    if (startup) command += L" --live";
    STARTUPINFOW info{};
    info.cb = sizeof(info);
    if (log != INVALID_HANDLE_VALUE && input != INVALID_HANDLE_VALUE) {
        info.dwFlags = STARTF_USESTDHANDLES;
        info.hStdInput = input;
        info.hStdOutput = log;
        info.hStdError = log;
    }
    PROCESS_INFORMATION process{};
    const auto place = updatePlace(project);
    const auto restart = place.folder.empty() ? fs::path() : place.folder / ("restart-" + std::to_string(GetCurrentProcessId()));
    if (!restart.empty()) fs::remove(restart, ignored);
    SetEnvironmentVariableW(restartVariable, restart.empty() ? nullptr : restart.c_str());
    // CREATE_NO_WINDOW gives the session a hidden console that its Node and viewer children share.
    const bool started = CreateProcessW(python.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                        nullptr, project.c_str(), &info, &process) != FALSE;
    const DWORD error = started ? 0 : GetLastError();
    SetEnvironmentVariableW(restartVariable, nullptr); // Only for the session, not for an installer or Studio opened later.
    if (!started) {
        closeHandles();
        if (blockedByAppControl(error))
            return fail(L"Windows blocked her voice from starting, most likely with Smart App Control. Windows Security shows what was blocked.");
        if (installedCopy(project)) return fail(L"Could not start her voice. Run the compAInion installer again and choose Repair.");
        return fail(L"Could not start the compAInion voice environment. Run \"Setup.cmd\" in the compAInion folder again.");
    }
    closeHandles();
    CloseHandle(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    const bool finished = GetExitCodeProcess(process.hProcess, &code) != FALSE;
    CloseHandle(process.hProcess);
    update = !restart.empty() && fs::remove(restart, ignored);
    if (update) return 0; // Closing Studio in the middle of a reply can count as an error, but it was asked for.
    if (!finished || code != 0) {
        const auto tail = logTail(logFile);
        const auto blocked = blockedMessage();
        std::wstring message = L"The voice session stopped with an error.\n\n";
        if (!blocked.empty() && tail.find(blocked) != std::wstring::npos)
            message = L"Windows blocked a file her voice needs, most likely with Smart App Control. Windows Security shows which one.\n\n";
        if (!tail.empty()) message += L"..." + tail + L"\n\n";
        message += L"Full log: " + logFile.native();
        return fail(message);
    }
    return 0;
}

void openWithoutVoice(const fs::path& executable, bool live) {
    std::wstring command = L"\"" + executable.native() + L"\" --without-voice --restore-character";
    if (live) command += L" --live";
    STARTUPINFOW info{};
    info.cb = sizeof(info);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &info, &process))
        throw std::runtime_error("Could not open Studio. Start compAInion again.");
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}

bool otherCopyRunning(const fs::path& executable) { return !copiesOf(executable, false).empty(); }
bool updateAtStart(const fs::path& executable, bool startup) {
    const auto project = projectFolder(executable);
    return installedCopy(project) && !otherCopyRunning(executable) && startInstallerByItself(updatePlace(project), startup);
}
void finishForUpdate(const fs::path& executable, bool trial) {
    std::wstring restart(32768, L'\0');
    restart.resize(GetEnvironmentVariableW(restartVariable, restart.data(), static_cast<DWORD>(restart.size())));
    if (!restart.empty()) std::ofstream{fs::path(restart)};
    else if (const auto project = projectFolder(executable); !trial && installedCopy(project) && !startInstaller(updatePlace(project), false))
        openWithoutVoice(executable, false); // Back to where it was.
}

OtherWindow::OtherWindow(fs::path executable) : executable_(std::move(executable)), before_(processes(false)) {}
std::vector<unsigned long> OtherWindow::processes(bool withWindow) const {
    auto found = copiesOf(executable_, true);
    if (!withWindow) return found;
    std::vector<unsigned long> seen;
    EnumWindows([](HWND window, LPARAM list) -> BOOL {
        DWORD process = 0;
        if (IsWindowVisible(window) && GetWindowThreadProcessId(window, &process)) reinterpret_cast<std::vector<unsigned long>*>(list)->push_back(process);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&seen));
    std::erase_if(found, [&](unsigned long id) { return std::ranges::find(seen, id) == seen.end(); });
    return found;
}
bool OtherWindow::visible() const {
    const auto now = processes(true);
    return std::ranges::any_of(now, [&](unsigned long id) { return std::ranges::find(before_, id) == before_.end(); });
}
#endif

#ifdef __APPLE__
extern "C" char** environ;

fs::path runningExecutable() { return mac::executablePath(); }
void attachParentConsole() {} // A terminal is simply there.

namespace {
std::string logTail(const fs::path& file, std::size_t bytes = 1200) {
    auto text = readFile(file);
    if (text.size() > bytes) text.erase(text.begin(), text.end() - static_cast<std::ptrdiff_t>(bytes));
    // Not from the middle of a letter.
    while (!text.empty() && (static_cast<unsigned char>(text.front()) & 0xC0) == 0x80) text.erase(text.begin());
    return {text.begin(), text.end()};
}

// How Studio tells the process that started its voice session to install an update after it: by making this file.
constexpr const char* restartVariable = "WAIFU_UPDATE_RESTART_FILE";

std::vector<unsigned long> copiesOf(const fs::path& executable, bool sameName) {
    std::vector<unsigned long> found;
    std::vector<pid_t> all(static_cast<std::size_t>(std::max(0, proc_listallpids(nullptr, 0))) + 64);
    all.resize(static_cast<std::size_t>(std::max(0, proc_listallpids(all.data(), static_cast<int>(all.size() * sizeof(pid_t))))));
    for (const pid_t id : all) {
        char name[PROC_PIDPATHINFO_MAXSIZE];
        const int length = id == getpid() ? 0 : proc_pidpath(id, name, sizeof(name));
        if (length <= 0) continue;
        const fs::path path(std::string(name, static_cast<std::size_t>(length)));
        std::error_code ignored;
        if (path.filename() != executable.filename() || path.parent_path().filename() == "MacOS") continue; // The bundle only opens this file.
        if (!sameName && !fs::equivalent(path, executable, ignored)) continue;
        found.push_back(static_cast<unsigned long>(id));
    }
    return found;
}

// Returns 0, or why it couldn't be started. Without a log, it shares this process's output.
int launchProcess(const fs::path& program, const std::vector<std::string>& arguments, const fs::path& folder, const fs::path& log, pid_t& process) {
    std::vector<char*> list;
    for (const auto& argument : arguments) list.push_back(const_cast<char*>(argument.c_str()));
    list.push_back(nullptr);
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations" // Its new name only exists since macOS 26.
    if (!folder.empty()) posix_spawn_file_actions_addchdir_np(&files, folder.c_str());
#pragma clang diagnostic pop
    if (!log.empty()) {
        posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&files, STDOUT_FILENO, STDERR_FILENO);
    }
    const int error = posix_spawn(&process, program.c_str(), &files, nullptr, list.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    return error;
}
} // namespace

int startVoiceSession(const fs::path& executable, bool startup, bool& update) {
    const auto fail = [](const std::string& message) {
        mac::showError(message);
        return 1;
    };
    const auto project = projectFolder(executable);
    const auto python = projectPython(project);
    const auto script = project / "tools" / "voice_chat.py";
    if (!fs::is_regular_file(python) || !fs::is_regular_file(script)) {
        return fail("Voice chat isn't set up yet. Run \"Setup.command\" in the compAInion folder once, "
                    "or start compAInion --viewer-only to open Studio without voice.");
    }

    const auto logFile = project / "build" / "voice-chat" / "session.log";
    std::error_code ignored;
    fs::create_directories(logFile.parent_path(), ignored);
    // -u: unbuffered, so the log is complete even if the session is killed.
    std::vector<std::string> command{utf8(python), "-u", utf8(script), "--viewer-exe", utf8(executable)};
    if (startup) command.emplace_back("--live");
    const auto place = updatePlace(project);
    const auto restart = place.folder.empty() ? fs::path() : place.folder / ("restart-" + std::to_string(getpid()));
    if (!restart.empty()) {
        fs::remove(restart, ignored);
        setenv(restartVariable, restart.c_str(), 1);
    }
    pid_t process = 0;
    const int error = launchProcess(python, command, project, logFile, process);
    unsetenv(restartVariable); // Only for the session, not for Studio opened later.
    if (error) return fail("Could not start the compAInion voice environment. Run \"Setup.command\" in the compAInion folder again.");
    int status = 0;
    pid_t ended = 0;
    while ((ended = waitpid(process, &status, 0)) < 0 && errno == EINTR) {}
    update = !restart.empty() && fs::remove(restart, ignored);
    if (update) return 0; // Closing Studio in the middle of a reply can count as an error, but it was asked for.
    if (ended != process || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        const auto tail = logTail(logFile);
        std::string message = "The voice session stopped with an error.\n\n";
        if (!tail.empty()) message += "..." + tail + "\n\n";
        return fail(message + "Full log: " + utf8(logFile));
    }
    return 0;
}

void openWithoutVoice(const fs::path& executable, bool live) {
    std::vector<std::string> command{utf8(executable), "--without-voice", "--restore-character"};
    if (live) command.emplace_back("--live");
    pid_t process = 0;
    if (launchProcess(executable, command, {}, {}, process))
        throw std::runtime_error("Could not open Studio. Start compAInion again.");
}

bool otherCopyRunning(const fs::path& executable) { return !copiesOf(executable, false).empty(); }
bool updateAtStart(const fs::path& executable, bool startup) {
    const auto project = projectFolder(executable);
    return installedCopy(project) && !otherCopyRunning(executable) && startInstallerByItself(updatePlace(project), startup);
}
void finishForUpdate(const fs::path& executable, bool trial) {
    if (const auto restart = environmentPath(restartVariable); !restart.empty()) std::ofstream{restart};
    else if (const auto project = projectFolder(executable); !trial && installedCopy(project) && !startInstaller(updatePlace(project), false))
        openWithoutVoice(executable, false); // Back to where it was.
}

OtherWindow::OtherWindow(fs::path executable) : executable_(std::move(executable)), before_(processes(false)) {}
std::vector<unsigned long> OtherWindow::processes(bool withWindow) const {
    auto found = copiesOf(executable_, true);
    if (!withWindow) return found;
    const auto seen = mac::processesWithWindows();
    std::erase_if(found, [&](unsigned long id) { return std::ranges::find(seen, id) == seen.end(); });
    return found;
}
bool OtherWindow::visible() const {
    const auto now = processes(true);
    return std::ranges::any_of(now, [&](unsigned long id) { return std::ranges::find(before_, id) == before_.end(); });
}
#endif

fs::path systemPromptFile(const fs::path& executableDirectory) {
    const auto selected = environmentPath("WAIFU_SYSTEM_PROMPT_FILE");
    if (!selected.empty()) return selected;
    // The project folder this executable belongs to comes first, so an installed copy uses its own prompt.
    for (auto candidate = executableDirectory; !candidate.empty(); candidate = candidate.parent_path()) {
        if (fs::is_regular_file(candidate / "tools" / "voice_chat.py") &&
            fs::is_regular_file(candidate / "cissia-system-prompt.txt"))
            return candidate / "cissia-system-prompt.txt";
        if (candidate == candidate.root_path()) break;
    }
    if (const auto local = executableDirectory / "cissia-system-prompt.txt"; fs::is_regular_file(local)) return local;
    if (const auto standard = projectFolder(executableDirectory / "compAInion.exe") / "tools" / "default-personality.txt"; fs::is_regular_file(standard)) return standard;
    return pathFromUtf8(WAIFU_SYSTEM_PROMPT_PATH);
}

fs::path characterDirectory(const fs::path& executableDirectory) {
    if (const auto custom = environmentPath("WAIFU_CHARACTER_DIRECTORY"); !custom.empty()) return fs::absolute(custom);
#if defined(_WIN32) || defined(__APPLE__)
    if (const auto local = environmentPath("LOCALAPPDATA"); !local.empty()) return local / "WaifuAI" / "characters";
#endif
    return executableDirectory / "characters";
}

} // namespace waifu
