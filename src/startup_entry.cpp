#include "startup_entry.hpp"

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
