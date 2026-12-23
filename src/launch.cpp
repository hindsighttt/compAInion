#include "launch.hpp"
#include "files.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "wide_text.hpp"
#endif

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

} // namespace

int startVoiceSession(const fs::path& executable, bool startup) {
    const auto fail = [](const std::wstring& message) {
        MessageBoxW(nullptr, message.c_str(), L"compAInion voice chat", MB_OK | MB_ICONERROR);
        return 1;
    };
    // Prefer the folder this executable lives in, so an installed copy uses its own files. Fall back to the
    // source folder it was built from.
    const auto launcher = fs::path("tools") / "voice_chat.py";
    fs::path project;
    for (auto candidate = executable.parent_path(); !candidate.empty(); candidate = candidate.parent_path()) {
        if (fs::is_regular_file(candidate / launcher)) {
            project = candidate;
            break;
        }
        if (candidate == candidate.root_path()) break;
    }
    if (project.empty()) project = pathFromUtf8(WAIFU_SYSTEM_PROMPT_PATH).parent_path();

    // The installer ships its own Python; a source checkout uses the virtual environment Setup.cmd creates.
    const auto bundledPython = project / "runtime" / "python" / "python.exe";
    const auto python = fs::is_regular_file(bundledPython) ? bundledPython
                                                          : project / "build" / "stt-venv" / "Scripts" / "python.exe";
    const auto script = project / launcher;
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
    // CREATE_NO_WINDOW gives the session a hidden console that its Node and viewer children share.
    if (!CreateProcessW(python.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                        nullptr, project.c_str(), &info, &process)) {
        closeHandles();
        return fail(L"Could not start the compAInion voice environment. Run \"Setup.cmd\" in the compAInion folder again.");
    }
    closeHandles();
    CloseHandle(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    const bool finished = GetExitCodeProcess(process.hProcess, &code) != FALSE;
    CloseHandle(process.hProcess);
    if (!finished || code != 0) {
        std::wstring message = L"The voice session stopped with an error.\n\n";
        if (const auto tail = logTail(logFile); !tail.empty()) message += L"..." + tail + L"\n\n";
        message += L"Full log: " + logFile.native();
        return fail(message);
    }
    return 0;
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
    return pathFromUtf8(WAIFU_SYSTEM_PROMPT_PATH);
}

fs::path characterDirectory(const fs::path& executableDirectory) {
    if (const auto custom = environmentPath("WAIFU_CHARACTER_DIRECTORY"); !custom.empty()) return fs::absolute(custom);
#ifdef _WIN32
    if (const auto local = environmentPath("LOCALAPPDATA"); !local.empty()) return local / "WaifuAI" / "characters";
#endif
    return executableDirectory / "characters";
}

} // namespace waifu
