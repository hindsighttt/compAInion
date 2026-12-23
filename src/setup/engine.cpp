#include "engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "wide_text.hpp"
#include <objbase.h>
#include <restartmanager.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wrl/client.h>

namespace setup {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
namespace {

constexpr const wchar_t* appName = L"compAInion";
// The entry the earlier installers used, so an update replaces theirs instead of adding a second one.
constexpr const wchar_t* uninstallEntry =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{6B4E2C7A-3D1F-4E58-9A0B-C0A1F7E5D2B3}_is1";
constexpr const wchar_t* startupEntry = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* listName = L"installed-files.txt"; // What an update or uninstall may replace or remove.
constexpr const wchar_t* uninstallerName = L"Uninstall.exe";
constexpr const wchar_t* incomingName = L".setup-new";
constexpr const wchar_t* outgoingName = L".setup-old";
constexpr std::size_t longestFolder = 110; // The app's own paths need the rest of Windows' 260 characters.

fs::path environment(const wchar_t* name) {
    std::wstring value(32768, L'\0');
    value.resize(GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size())));
    return value;
}

#ifdef SETUP_TESTING
// The test build keeps to a folder and a registry key of its own, so tests never touch a real install.
fs::path sandbox() {
    const auto folder = environment(L"SETUP_SANDBOX");
    if (folder.empty()) throw std::runtime_error("The test build needs SETUP_SANDBOX");
    return folder;
}
std::wstring registryPath(const wchar_t* path) { return L"Software\\compAInion setup test\\" + sandbox().filename().native() + L"\\" + path; }
fs::path knownFolder(REFKNOWNFOLDERID id) {
    const auto folder = sandbox() / (id == FOLDERID_Desktop ? L"Desktop" : id == FOLDERID_Programs ? L"Start menu" : L"Local");
    fs::create_directories(folder);
    return folder;
}
#else
std::wstring registryPath(const wchar_t* path) { return path; }
fs::path knownFolder(REFKNOWNFOLDERID id) {
    PWSTR found = nullptr;
    const HRESULT result = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &found);
    const fs::path folder = SUCCEEDED(result) ? found : L"";
    CoTaskMemFree(found);
    if (folder.empty()) throw Failure(Failure::Kind::Other, {}, static_cast<DWORD>(result));
    return folder;
}
#endif

fs::path dataFolder() { return environment(L"LOCALAPPDATA") / L"WaifuAI"; } // As the app finds it.

std::optional<std::wstring> readValue(const std::wstring& path, const wchar_t* name) {
    std::wstring value(4096, L'\0');
    DWORD size = static_cast<DWORD>(value.size() * sizeof(wchar_t));
    if (RegGetValueW(HKEY_CURRENT_USER, path.c_str(), name, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS) return std::nullopt;
    value.resize(size / sizeof(wchar_t));
    while (!value.empty() && !value.back()) value.pop_back();
    return value;
}
void writeValue(const std::wstring& path, const wchar_t* name, const std::wstring& value) {
    const auto error = RegSetKeyValueW(HKEY_CURRENT_USER, path.c_str(), name, REG_SZ, value.c_str(), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    if (error) throw Failure(static_cast<DWORD>(error));
}
void writeValue(const std::wstring& path, const wchar_t* name, DWORD value) {
    const auto error = RegSetKeyValueW(HKEY_CURRENT_USER, path.c_str(), name, REG_DWORD, &value, sizeof(value));
    if (error) throw Failure(static_cast<DWORD>(error));
}

bool onDisk(const fs::path& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
bool isFile(const fs::path& path) {
    const DWORD found = GetFileAttributesW(path.c_str());
    return found != INVALID_FILE_ATTRIBUTES && !(found & FILE_ATTRIBUTE_DIRECTORY);
}
std::wstring lower(std::wstring text) {
    CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    return text;
}
fs::path existingParent(fs::path folder) {
    while (!onDisk(folder) && folder.has_relative_path()) folder = folder.parent_path();
    return folder;
}

// The program that has this file open, by the name people know it by.
std::string userOf(const fs::path& file) {
    DWORD session = 0;
    WCHAR key[CCH_RM_SESSION_KEY + 1]{};
    if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) return {};
    std::string name;
    LPCWSTR path = file.c_str();
    UINT needed = 0, count = 4;
    RM_PROCESS_INFO found[4]{};
    DWORD reasons = 0;
    if (RmRegisterResources(session, 1, &path, 0, nullptr, 0, nullptr) == ERROR_SUCCESS) {
        const DWORD result = RmGetList(session, &needed, &count, found, &reasons);
        if ((result == ERROR_SUCCESS || result == ERROR_MORE_DATA) && count) name = utf8(found[0].strAppName);
    }
    RmEndSession(session);
    return name;
}

// A virus scan or an indexer often holds a new file for a moment, so this doesn't give up at once.
template<class Action>
void insist(const fs::path& file, Action&& action) {
    for (int attempt = 0;; ++attempt) {
        if (action()) return;
        const DWORD error = GetLastError();
        const bool busy = error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION || error == ERROR_ACCESS_DENIED || error == ERROR_USER_MAPPED_FILE;
        if (busy && attempt < 12) {
            Sleep(250);
            continue;
        }
        Failure failure(error, file);
        if (busy) failure.program = userOf(file);
        if (!failure.program.empty()) failure.kind = Failure::Kind::Locked;
        throw failure;
    }
}
void move(const fs::path& from, const fs::path& to) {
    insist(from, [&] { return MoveFileExW(from.c_str(), to.c_str(), 0) != 0; });
}
void erase(const fs::path& file) {
    const DWORD found = GetFileAttributesW(file.c_str());
    if (found == INVALID_FILE_ATTRIBUTES) return;
    if (found & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(file.c_str(), found & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY));
    insist(file, [&] { return DeleteFileW(file.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND; });
}
// Whole folders that hold nothing but what setup or the app made. Links in them are removed, not followed.
void eraseFolder(const fs::path& folder) {
    if (!onDisk(folder)) return;
    std::error_code error;
    for (int attempt = 0; attempt < 12; ++attempt) {
        fs::remove_all(folder, error);
        if (!onDisk(folder)) return;
        Sleep(250);
    }
    throw Failure(static_cast<DWORD>(error.value()), folder);
}
void makeFolder(const fs::path& folder) {
    std::error_code error;
    fs::create_directories(folder, error);
    if (error) throw Failure(static_cast<DWORD>(error.value()), folder);
}

std::vector<std::string> readList(const fs::path& folder) {
    std::vector<std::string> files;
    std::ifstream in(folder / listName, std::ios::binary);
    for (std::string line; std::getline(in, line);)
        if (!line.empty() && line.front() != '#') files.push_back(line);
    return files;
}
// The earlier installers' own uninstaller, such as unins000.exe.
std::vector<fs::path> olderUninstaller(const fs::path& folder) {
    std::vector<fs::path> files;
    std::error_code error;
    for (const auto& item : fs::directory_iterator(folder, error)) {
        const auto name = lower(item.path().filename().native());
        if (name.starts_with(L"unins") && name.size() > 5 && iswdigit(name[5]) && (name.ends_with(L".exe") || name.ends_with(L".dat") || name.ends_with(L".msg")) && item.is_regular_file(error))
            files.push_back(item.path());
    }
    return files;
}
bool ours(const fs::path& folder) { return isFile(folder / listName) || !olderUninstaller(folder).empty(); }

// ----- Shortcuts -----------------------------------------------------------------------------------
void makeShortcut(const fs::path& link, const fs::path& program) {
    ComPtr<IShellLinkW> shell;
    ComPtr<IPersistFile> file;
    HRESULT result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell));
    if (SUCCEEDED(result)) result = shell->SetPath(program.c_str());
    if (SUCCEEDED(result)) result = shell->SetWorkingDirectory(program.parent_path().c_str());
    if (SUCCEEDED(result)) result = shell->SetDescription(L"Your 3D desktop companion");
    if (SUCCEEDED(result)) result = shell.As(&file);
    if (SUCCEEDED(result)) result = file->Save(link.c_str(), TRUE);
    if (FAILED(result)) throw Failure(Failure::Kind::Other, link, static_cast<DWORD>(result));
}
// Someone may have a shortcut of the same name to another copy. That one stays.
void removeShortcut(const fs::path& link, const fs::path& folder) {
    ComPtr<IShellLinkW> shell;
    ComPtr<IPersistFile> file;
    if (!isFile(link) || FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell))) ||
        FAILED(shell.As(&file)) || FAILED(file->Load(link.c_str(), STGM_READ))) return;
    std::wstring target(MAX_PATH * 4, L'\0');
    if (FAILED(shell->GetPath(target.data(), static_cast<int>(target.size()), nullptr, SLGP_RAWPATH))) return;
    target.resize(wcslen(target.c_str()));
    file.Reset();
    shell.Reset();
    if (lower(target).starts_with(lower(folder.native()) + L"\\")) erase(link);
}

std::wstring quoted(const fs::path& path) { return L"\"" + path.native() + L"\""; }
bool startsWithWindows(const fs::path& folder) {
    const auto command = readValue(registryPath(startupEntry), appName);
    return command && lower(*command).starts_with(L"\"" + lower(folder.native()) + L"\\");
}

void registerApp(const fs::path& folder, const Archive& archive) {
    const auto entry = registryPath(uninstallEntry);
    // The earlier installers left notes for their own uninstaller, which is gone now.
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, entry.c_str(), 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        std::vector<std::wstring> stale;
        for (DWORD i = 0;; ++i) {
            wchar_t name[256];
            DWORD length = 256;
            if (RegEnumValueW(key, i, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            if (std::wstring_view(name).starts_with(L"Inno Setup")) stale.emplace_back(name);
        }
        for (const auto& name : stale) RegDeleteValueW(key, name.c_str());
        RegCloseKey(key);
    }
    SYSTEMTIME today{};
    GetLocalTime(&today);
    wchar_t date[16];
    swprintf_s(date, L"%04u%02u%02u", today.wYear, today.wMonth, today.wDay);
    writeValue(entry, L"DisplayName", appName);
    writeValue(entry, L"DisplayVersion", waifu::wide(archive.version));
    writeValue(entry, L"Publisher", appName);
    writeValue(entry, L"DisplayIcon", programIn(folder).native());
    writeValue(entry, L"InstallLocation", folder.native() + L"\\");
    writeValue(entry, L"InstallDate", date);
    writeValue(entry, L"UninstallString", quoted(folder / uninstallerName));
    writeValue(entry, L"QuietUninstallString", quoted(folder / uninstallerName) + L" --silent");
    writeValue(entry, L"EstimatedSize", static_cast<DWORD>(archive.size / 1024));
    writeValue(entry, L"NoModify", 1);
    writeValue(entry, L"NoRepair", 1);
}

// ----- Swapping files -------------------------------------------------------------------------------
// Moves files one by one and remembers how, so every one can go back.
class Swap {
public:
    explicit Swap(fs::path folder) : folder_(std::move(folder)), incoming_(folder_ / incomingName), outgoing_(folder_ / outgoingName) {}
    void replace(const std::string& relative) {
        const auto place = under(folder_, relative);
        retire(relative);
        makeFolder(place.parent_path());
        shift(under(incoming_, relative), place);
    }
    void retire(const std::string& relative) {
        const auto place = under(folder_, relative);
        if (!isFile(place)) return;
        const auto away = under(outgoing_, relative);
        makeFolder(away.parent_path());
        shift(place, away);
    }
    // True when every file is back.
    bool undo() {
        bool complete = true;
        for (auto it = moved_.rbegin(); it != moved_.rend(); ++it) {
            try {
                move(it->second, it->first);
            } catch (const Failure&) {
                complete = false;
            }
        }
        moved_.clear();
        return complete;
    }

private:
    void shift(const fs::path& from, const fs::path& to) {
        move(from, to);
        moved_.emplace_back(from, to);
    }
    fs::path folder_, incoming_, outgoing_;
    std::vector<std::pair<fs::path, fs::path>> moved_;
};

// Removes the folders these files were in, as far as they are empty, from the inside out.
void removeEmptyFolders(const fs::path& folder, const std::vector<std::string>& files) {
    std::set<std::wstring> folders;
    for (const auto& file : files)
        for (auto parent = under(folder, file).parent_path(); parent != folder && parent.native().size() > folder.native().size(); parent = parent.parent_path())
            folders.insert(parent.native());
    std::vector<std::wstring> order(folders.begin(), folders.end());
    std::ranges::sort(order, [](const auto& a, const auto& b) { return a.size() > b.size(); });
    for (const auto& path : order) RemoveDirectoryW(path.c_str());
}

struct Com {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~Com() { if (SUCCEEDED(result)) CoUninitialize(); }
};

struct Process { DWORD id, parent; };
std::vector<Process> processesIn(const fs::path& folder) {
    std::vector<Process> found;
    std::wstring inside = lower(folder.native()) + L"\\", real;
    // The folder's own path may go through a link, while Windows reports a program's real one.
    const HANDLE handle = CreateFileW(folder.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        real.resize(1024);
        real.resize(GetFinalPathNameByHandleW(handle, real.data(), static_cast<DWORD>(real.size()), 0));
        CloseHandle(handle);
        if (real.starts_with(L"\\\\?\\")) real.erase(0, 4);
        real = lower(real) + L"\\";
    }
    const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{sizeof(entry)};
    for (BOOL more = Process32FirstW(list, &entry); more; more = Process32NextW(list, &entry)) {
        if (entry.th32ProcessID == GetCurrentProcessId()) continue;
        const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        if (!process) continue;
        std::wstring path(1024, L'\0');
        DWORD size = static_cast<DWORD>(path.size());
        if (QueryFullProcessImageNameW(process, 0, path.data(), &size)) {
            path.resize(size);
            path = lower(path);
            // The uninstaller itself may still be on its way out.
            if ((path.starts_with(inside) || (!real.empty() && path.starts_with(real))) && !path.ends_with(L"\\uninstall.exe"))
                found.push_back({entry.th32ProcessID, entry.th32ParentProcessID});
        }
        CloseHandle(process);
    }
    CloseHandle(list);
    return found;
}

} // namespace

Failure::Failure(unsigned long error, fs::path where) : std::runtime_error("Setup failed"), file(std::move(where)), code(error) {
    switch (error) {
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: case ERROR_USER_MAPPED_FILE: kind = Kind::Locked; break;
    case ERROR_ACCESS_DENIED: case ERROR_WRITE_PROTECT: case ERROR_VIRUS_INFECTED: kind = Kind::Denied; break;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: kind = Kind::Space; break;
    default: kind = Kind::Other;
    }
}

int compareVersions(const std::string& a, const std::string& b) {
    std::istringstream left(a), right(b);
    for (int i = 0; i < 4; ++i) {
        int x = 0, y = 0;
        char dot{};
        if (!(left >> x)) x = 0;
        if (!(right >> y)) y = 0;
        if (x != y) return x < y ? -1 : 1;
        left >> dot;
        right >> dot;
    }
    return 0;
}

fs::path programIn(const fs::path& folder) { return folder / L"build" / L"Release" / L"compAInion.exe"; }
fs::path defaultFolder() { return knownFolder(FOLDERID_LocalAppData) / L"Programs" / appName; }
fs::path ownPath() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return path;
}
fs::path temporaryFolder() {
    std::wstring path(MAX_PATH + 2, L'\0');
    path.resize(GetTempPathW(static_cast<DWORD>(path.size()), path.data()));
    return path;
}

std::optional<Installed> findInstalled() {
    const auto entry = registryPath(uninstallEntry);
    const auto folder = readValue(entry, L"InstallLocation"), version = readValue(entry, L"DisplayVersion");
    if (!folder || folder->empty() || !version) return std::nullopt;
    fs::path path = fs::path(*folder).lexically_normal();
    if (!path.has_filename()) path = path.parent_path();
    // An uninstall that was interrupted can still be finished, and a folder deleted by hand starts anew.
    if (!path.is_absolute() || !path.has_relative_path() || !(isFile(programIn(path)) || ours(path))) return std::nullopt;
    return Installed{path, utf8(*version)};
}

std::optional<Installed> installedIn(const fs::path& folder) {
    const auto registered = findInstalled();
    std::error_code error;
    const bool here = registered && fs::equivalent(registered->folder, folder, error);
    Installed found = here ? *registered : Installed{folder, {}};
    // The list is put back together with the files when an update fails, so it knows the version best.
    constexpr std::string_view before = "# compAInion ";
    std::ifstream in(folder / listName, std::ios::binary);
    if (std::string line; std::getline(in, line) && line.starts_with(before))
        if (const auto end = line.find(". ", before.size()); end != std::string::npos) found.version = line.substr(before.size(), end - before.size());
    if (found.version.empty()) return std::nullopt;
    return found;
}

std::uint64_t freeSpace(const fs::path& folder) {
#ifdef SETUP_TESTING
    if (std::ifstream in(sandbox() / "free-mb.txt"); in) {
        std::uint64_t mb = 0;
        in >> mb;
        return mb << 20;
    }
#endif
    ULARGE_INTEGER available{};
    return GetDiskFreeSpaceExW(existingParent(folder).c_str(), &available, nullptr, nullptr) ? available.QuadPart : 0;
}
// The new files are complete before an old one is touched, so an update needs room for both.
std::uint64_t neededSpace(const Archive& archive) { return archive.size + (24ull << 20); }

std::string folderProblem(const fs::path& folder, const Archive& archive) {
    if (!folder.is_absolute() || !folder.has_relative_path()) return "Pick a folder on one of your drives.";
    if (folder.native().size() > longestFolder) return "That path is too long. Pick one closer to the drive.";
    if (onDisk(folder) && !fs::is_directory(folder)) return "There is already a file with that name.";
    if (onDisk(folder) && !ours(folder) && std::ranges::any_of(archive.files, [&](const PackedFile& f) { return onDisk(under(folder, f.path)); }))
        return "That folder has other files with the same names.";
    const auto probe = existingParent(folder) / (L".setup-check-" + std::to_wstring(GetCurrentProcessId()));
    if (!CreateDirectoryW(probe.c_str(), nullptr)) return "Windows doesn't let you write there.";
    RemoveDirectoryW(probe.c_str());
    return {};
}

bool appRunning(const fs::path& folder) { return !processesIn(folder).empty(); }
bool closeApp(const fs::path& folder) {
    // The launcher reports an error when the session under it stops, so the outermost programs go first.
    for (int round = 0; round < 40; ++round) {
        const auto list = processesIn(folder);
        if (list.empty()) return true;
        for (const bool outer : {true, false})
            for (const auto& p : list) {
                if (outer == std::ranges::any_of(list, [&](const Process& other) { return other.id == p.parent; })) continue;
                if (const HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, p.id)) {
                    TerminateProcess(process, 0);
                    WaitForSingleObject(process, 1000);
                    CloseHandle(process);
                }
            }
        Sleep(100);
    }
    return false;
}

bool waitUntilClosed(const fs::path& folder, const std::function<void()>& meanwhile) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (appRunning(folder)) {
        if (meanwhile) meanwhile();
        if (std::chrono::steady_clock::now() >= end) return false;
        Sleep(150);
    }
    return true;
}

void launch(const fs::path& folder, bool startup) {
    const auto program = programIn(folder);
    const auto workingFolder = program.parent_path();
    SHELLEXECUTEINFOW open{sizeof(open)};
    // Setup can close as soon as the shell finishes starting the app.
    open.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    open.lpVerb = L"open";
    open.lpFile = program.c_str();
    if (startup) open.lpParameters = L"--startup";
    open.lpDirectory = workingFolder.c_str();
    open.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&open)) {
        Failure failure(GetLastError(), program);
        failure.openingApp = true;
        throw failure;
    }
}

bool hasSpeechModel(const fs::path& folder) {
    std::error_code error;
    const auto models = folder / L"build" / L"stt-models";
    return fs::is_directory(models, error) && !fs::is_empty(models, error);
}

// ----- The job --------------------------------------------------------------------------------------
Job::~Job() {
    cancel();
    wait();
}
void Job::wait() { if (thread_.joinable()) thread_.join(); }
void Job::pause(bool on) {
    paused_ = on;
    paused_.notify_all();
}
void Job::cancel() {
    cancelled_ = true;
    pause(false);
}
void Job::checkpoint() {
#ifdef SETUP_TESTING
    if (onDisk(sandbox() / "slow")) Sleep(150);
#endif
    paused_.wait(true);
    if (cancelled_) throw Failure(Failure::Kind::Cancelled);
}
void Job::start(std::function<void()> work) {
    wait();
    progress_ = 0;
    step_ = Step::Starting;
    failure_.reset();
    finished_ = cancelled_ = paused_ = false;
    canStop_ = true;
    thread_ = std::thread([this, work = std::move(work)] {
        const Com com;
        try {
            work();
        } catch (const Failure& failure) {
            failure_ = failure;
        } catch (const std::exception&) {
            failure_ = Failure(Failure::Kind::Other);
        }
        finished_ = true;
    });
}
void Job::install(const Archive& archive, Choices choices) {
    start([this, &archive, choices = std::move(choices)] { doInstall(archive, choices); });
}
void Job::remove(fs::path folder, bool deleteData, const Archive& archive) {
    start([this, folder = std::move(folder), deleteData, &archive] { doRemove(folder, deleteData, archive); });
}

void Job::doInstall(const Archive& archive, const Choices& choices) {
    const fs::path& folder = choices.folder;
    const fs::path incoming = folder / incomingName, outgoing = folder / outgoingName;
    if (archive.damaged || archive.empty()) throw Failure(Failure::Kind::Damaged, archive.file);
    if (freeSpace(folder) < neededSpace(archive)) throw Failure(Failure::Kind::Space, folder);
    if (choices.fresh && !folderProblem(folder, archive).empty()) throw Failure(Failure::Kind::Folder, folder);

    if (choices.fromApp) {
        step_ = Step::Closing;
        if (!waitUntilClosed(folder, [this] { checkpoint(); })) closeApp(folder);
    }

    // The folders this run makes, so that stopping leaves nothing behind.
    std::vector<fs::path> made;
    for (auto path = folder; !onDisk(path) && path.has_relative_path(); path = path.parent_path()) made.push_back(path);
    Swap swap(folder);
    const auto cleanUp = [&] {
        try { eraseFolder(incoming); } catch (const Failure&) {}
    };
    const auto putBack = [&] {
        const bool restored = swap.undo();
        cleanUp();
        if (restored) {
            try { eraseFolder(outgoing); } catch (const Failure&) {}
        }
        std::vector<std::string> files{"build/voice-chat/new"};
        for (const auto& f : archive.files) files.push_back(f.path);
        removeEmptyFolders(folder, files);
        for (const auto& path : made) RemoveDirectoryW(path.c_str()); // Only while empty.
        return restored;
    };
    try {
        makeFolder(folder);
        eraseFolder(incoming); // From a run that was cut off.
        makeFolder(incoming);
        SetFileAttributesW(incoming.c_str(), FILE_ATTRIBUTE_HIDDEN);
        step_ = Step::App;
        unpack(archive, incoming, [&](std::uint64_t done) {
            checkpoint();
            const float part = 0.94f * static_cast<float>(done) / static_cast<float>(std::max<std::uint64_t>(archive.size, 1));
            for (float seen = progress_; part > seen && !progress_.compare_exchange_weak(seen, part);) {}
            if (done > archive.appSize) step_ = Step::Runtime;
        });
        std::vector<std::string> files;
        for (const auto& f : archive.files) files.push_back(f.path);
        // Signed releases carry a complete uninstaller. Older packages use the setup program's stub.
        if (!onDisk(incoming / uninstallerName)) {
            std::ifstream in(archive.file, std::ios::binary);
            std::vector<char> bytes(static_cast<std::size_t>(archive.start));
            if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw Failure(Failure::Kind::Damaged, archive.file);
            std::ofstream uninstaller(incoming / uninstallerName, std::ios::binary);
            uninstaller.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            if (!uninstaller.flush()) throw Failure(ERROR_DISK_FULL, incoming);
            files.push_back(utf8(uninstallerName));
        }
        {
            std::ofstream list(incoming / listName, std::ios::binary);
            list << "# compAInion " << archive.version << ". An update or uninstall replaces or removes only these files.\n";
            for (const auto& f : files) list << f << '\n';
            if (!list.flush()) throw Failure(ERROR_DISK_FULL, incoming);
        }
        checkpoint();
        if (appRunning(folder)) throw Failure(Failure::Kind::Running, programIn(folder)); // Opened again in the meantime.
        canStop_ = false;
        step_ = Step::Placing;
        progress_ = 0.94f;
        eraseFolder(outgoing);
        makeFolder(outgoing);
        SetFileAttributesW(outgoing.c_str(), FILE_ATTRIBUTE_HIDDEN);
        const auto before = readList(folder);
        const std::set<std::string> now(files.begin(), files.end());
        for (const auto& f : before)
            if (!now.contains(f)) swap.retire(f);
        for (std::size_t i = 0; i < files.size(); ++i) {
            swap.replace(files[i]);
            progress_ = 0.94f + 0.04f * static_cast<float>(i) / static_cast<float>(files.size());
        }
        swap.replace(utf8(listName));
        makeFolder(folder / L"build" / L"voice-chat");

        if (!choices.fromApp) step_ = Step::Shortcuts;
        progress_ = 0.98f;
        // The entry in Windows' list of apps may belong to another copy.
        std::error_code error;
        if (const auto registered = findInstalled(); !registered || fs::equivalent(registered->folder, folder, error)) registerApp(folder, archive);
        const auto stillThere = [&](const std::string& f) { return !now.contains(f); };
        std::vector<std::string> gone;
        std::ranges::copy_if(before, std::back_inserter(gone), stillThere);
        removeEmptyFolders(folder, gone);
    } catch (Failure& failure) {
        failure.restored = putBack();
        throw;
    } catch (...) { // Such as running out of memory.
        Failure failure(Failure::Kind::Other);
        failure.restored = putBack();
        throw failure;
    }
    // From here on it is installed. Leftovers and shortcuts that don't work out don't undo that.
    cleanUp();
    try { eraseFolder(outgoing); } catch (const Failure&) {}
    try {
        for (const auto& file : olderUninstaller(folder)) erase(file);
        if (!choices.fromApp) {
            makeShortcut(knownFolder(FOLDERID_Programs) / L"compAInion.lnk", programIn(folder));
            erase(knownFolder(FOLDERID_Programs) / L"compAInion licenses.lnk"); // Now only in the app's folder.
        }
        if (choices.fresh && choices.desktopShortcut) makeShortcut(knownFolder(FOLDERID_Desktop) / L"compAInion.lnk", programIn(folder));
        if (choices.fresh && choices.startWithWindows) writeValue(registryPath(startupEntry), appName, quoted(programIn(folder)) + L" --startup");
    } catch (const Failure&) {}
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr); // Explorer shows the new icon at once.
    progress_ = 1;
}

void Job::doRemove(const fs::path& folder, bool deleteData, const Archive& archive) {
    canStop_ = false;
    step_ = Step::RemovingApp;
    // Anything else may be a folder of someone's own, such as the source code.
    if (!folder.is_absolute() || !folder.has_relative_path() || !ours(folder)) throw Failure(Failure::Kind::Folder, folder);
    auto files = readList(folder);
    if (files.empty()) // An earlier installer made it, without a list.
        for (const auto& f : archive.files) files.push_back(f.path);
    // Without any list only the program's own folder would be a guess, and people keep files of their own here.
    if (files.empty()) throw Failure(Failure::Kind::Damaged, folder / listName);
    if (appRunning(folder)) throw Failure(Failure::Kind::Running, programIn(folder));
    std::erase(files, utf8(uninstallerName)); // Last, so an uninstall that stops halfway can be started again.
    std::set<fs::path> caches;
    for (std::size_t i = 0; i < files.size(); ++i) {
        const auto file = under(folder, files[i]);
        erase(file);
        if (file.extension() == L".py") caches.insert(file.parent_path() / L"__pycache__");
        progress_ = 0.7f * static_cast<float>(i) / static_cast<float>(files.size());
    }
    for (const auto& cache : caches) eraseFolder(cache);
    eraseFolder(folder / incomingName);
    eraseFolder(folder / outgoingName);
    step_ = Step::RemovingModel;
    progress_ = 0.7f;
    eraseFolder(folder / L"build" / L"stt-models");
    if (deleteData) {
        eraseFolder(folder / L"build" / L"voice-chat");
        if (const auto data = dataFolder(); data.is_absolute()) eraseFolder(data);
    }
    step_ = Step::RemovingShortcuts;
    progress_ = 0.92f;
    removeShortcut(knownFolder(FOLDERID_Programs) / L"compAInion.lnk", folder);
    removeShortcut(knownFolder(FOLDERID_Programs) / L"compAInion licenses.lnk", folder);
    removeShortcut(knownFolder(FOLDERID_Desktop) / L"compAInion.lnk", folder);
    if (startsWithWindows(folder)) RegDeleteKeyValueW(HKEY_CURRENT_USER, registryPath(startupEntry).c_str(), appName);
    removeEmptyFolders(folder, files);
    RemoveDirectoryW((folder / L"build" / L"voice-chat").c_str()); // Made for the keys, and only removed while empty.
    RemoveDirectoryW((folder / L"build").c_str());
    for (const auto& file : olderUninstaller(folder)) erase(file);
    erase(folder / uninstallerName);
    erase(folder / listName);
    // The entry in Windows' list of apps, unless it belongs to another copy.
    const auto entry = registryPath(uninstallEntry);
    if (const auto place = readValue(entry, L"InstallLocation"); place && lower(*place) == lower(folder.native()) + L"\\") {
        const auto error = RegDeleteTreeW(HKEY_CURRENT_USER, entry.c_str());
        if (error && error != ERROR_FILE_NOT_FOUND) throw Failure(static_cast<DWORD>(error));
        RegDeleteKeyW(HKEY_CURRENT_USER, entry.c_str());
    }
    RemoveDirectoryW(folder.c_str()); // Stays when it holds anything else.
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    progress_ = 1;
}

} // namespace setup
