#include "startup_entry.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdexcept>
#include <string>

namespace waifu {
namespace {

// "Start with Windows" is the standard per-user sign-in entry. It runs "compAInion.exe --startup", which
// opens the voice session straight into Live.
constexpr const wchar_t* startupKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* startupValue = L"compAInion";
// The entry's name before the project was renamed; moved to startupValue when found.
constexpr const wchar_t* legacyStartupValue = L"WaifuAI";

std::wstring startupCommand() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return L"\"" + path + L"\" --startup";
}

} // namespace

bool startupRegistered(bool refresh) {
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, startupKey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    std::wstring value(2048, L'\0');
    DWORD size = static_cast<DWORD>(value.size() * sizeof(wchar_t)), type{};
    const bool present = RegQueryValueExW(key, startupValue, nullptr, &type,
                                          reinterpret_cast<BYTE*>(value.data()), &size) == ERROR_SUCCESS && type == REG_SZ;
    if (!present) {
        size = static_cast<DWORD>(value.size() * sizeof(wchar_t));
        if (RegQueryValueExW(key, legacyStartupValue, nullptr, &type, reinterpret_cast<BYTE*>(value.data()), &size) ==
                ERROR_SUCCESS && type == REG_SZ) {
            // Registered under the old name: register under the new one, pointing at this executable.
            const auto command = startupCommand();
            if (RegSetValueExW(key, startupValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                               static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS)
                RegDeleteValueW(key, legacyStartupValue);
            RegCloseKey(key);
            return true;
        }
    }
    if (present) {
        value.resize(size / sizeof(wchar_t));
        while (!value.empty() && value.back() == L'\0') value.pop_back();
        // Moved or rebuilt in another folder: point the entry at this copy.
        if (refresh && value != startupCommand()) {
            const auto command = startupCommand();
            RegSetValueExW(key, startupValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                           static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
        }
    }
    RegCloseKey(key);
    return present;
}

void setStartupRegistered(bool enabled) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, startupKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        throw std::runtime_error("Could not update the Windows startup list");
    LONG result = ERROR_SUCCESS;
    if (enabled) {
        const auto command = startupCommand();
        result = RegSetValueExW(key, startupValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                                static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        result = RegDeleteValueW(key, startupValue);
        if (result == ERROR_FILE_NOT_FOUND) result = ERROR_SUCCESS;
        RegDeleteValueW(key, legacyStartupValue);
    }
    RegCloseKey(key);
    if (result != ERROR_SUCCESS) throw std::runtime_error("Could not update the Windows startup list");
}

} // namespace waifu

#else

#include "files.hpp"
#include "mac/system.hpp"

#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

namespace waifu {
namespace {

namespace fs = std::filesystem;

// "Start with Mac" is a launch agent of this person's: a file macOS reads when they sign in. It opens the app with
// --startup, which goes straight into Live.
constexpr const char* label = "cc.compainion.app";

fs::path startupFile() {
    if (const char* folder = std::getenv("WAIFU_LAUNCH_AGENTS"); folder && *folder) return fs::path(folder) / (std::string(label) + ".plist"); // For tests.
    const char* home = std::getenv("HOME");
    return home && *home ? fs::path(home) / "Library" / "LaunchAgents" / (std::string(label) + ".plist") : fs::path();
}

std::string escaped(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else out += c;
    }
    return out;
}

std::string startupEntry() {
    const auto executable = mac::executablePath();
    // The app next to the program has its name, icon and permissions.
    const auto app = executable.parent_path() / (executable.stem().string() + ".app");
    std::error_code ignored;
    const auto command = fs::is_directory(app, ignored) ? std::vector<std::string>{"/usr/bin/open", utf8(app), "--args", "--startup"}
                                                        : std::vector<std::string>{utf8(executable), "--startup"};
    std::string arguments;
    for (const auto& argument : command) arguments += "        <string>" + escaped(argument) + "</string>\n";
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
           "<plist version=\"1.0\">\n<dict>\n    <key>Label</key>\n    <string>" + std::string(label) + "</string>\n"
           "    <key>ProgramArguments</key>\n    <array>\n" + arguments + "    </array>\n"
           "    <key>RunAtLoad</key>\n    <true/>\n    <key>ProcessType</key>\n    <string>Interactive</string>\n</dict>\n</plist>\n";
}

void writeEntry(const fs::path& file) {
    fs::create_directories(file.parent_path());
    replaceFile(file, "Could not update the list of what opens at sign-in", [](auto& out) { out << startupEntry(); }, std::ios::binary);
}

} // namespace

bool startupRegistered(bool refresh) {
    const auto file = startupFile();
    std::error_code ignored;
    if (file.empty() || !fs::is_regular_file(file, ignored)) return false;
    // Moved or rebuilt in another folder: point the entry at this copy.
    if (const auto kept = readFile(file); refresh && std::string(kept.begin(), kept.end()) != startupEntry()) {
        try {
            writeEntry(file);
        } catch (const std::exception&) {
            // It stays as it was, and is still on.
        }
    }
    return true;
}

void setStartupRegistered(bool enabled) {
    const auto file = startupFile();
    std::error_code error;
    if (file.empty()) throw std::runtime_error("Could not update the list of what opens at sign-in");
    if (!enabled) {
        fs::remove(file, error);
        if (error) throw std::runtime_error("Could not update the list of what opens at sign-in");
        return;
    }
    try {
        writeEntry(file); // Counts from the next sign-in. Loading it now would open a second compAInion.
    } catch (const std::exception&) {
        throw std::runtime_error("Could not update the list of what opens at sign-in");
    }
}

} // namespace waifu
#endif
