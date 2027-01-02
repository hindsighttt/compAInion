#include "updates.hpp"

#include "files.hpp"
#include "json_reader.hpp"

#ifdef _WIN32
#include "windows_block.hpp"
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>
#else
#include "mac/system_http.hpp"
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace waifu {

namespace fs = std::filesystem;

namespace {

// The website's version has releases of its own, in a repository with nothing else. The files have the same names.
std::string latestAddress(bool website) {
    return std::string("https://api.github.com/repos/hindsighttt/") + (website ? "compAInion-releases" : "compAInion") + "/releases/latest";
}
std::string downloadAddress(bool website) {
    return std::string("https://github.com/hindsighttt/") + (website ? "compAInion-releases" : "compAInion") + "/releases/download/";
}
constexpr std::uint64_t smallestInstaller = 5ull << 20, largestInstaller = 1ull << 30;
constexpr std::size_t largestAnswer = 2u << 20; // Of the question about the latest version.
constexpr std::uint64_t spareRoom = 256ull << 20; // Left free on the disk.
constexpr std::int64_t day = 24 * 60 * 60;

std::int64_t clockNow() { return static_cast<std::int64_t>(std::time(nullptr)); }

std::optional<std::vector<unsigned long>> numbersOf(std::string_view version) {
    std::vector<unsigned long> numbers;
    while (true) {
        const auto dot = version.find('.');
        const auto part = version.substr(0, dot);
        if (part.empty() || part.size() > 6 || part.find_first_not_of("0123456789") != std::string_view::npos) return std::nullopt;
        numbers.push_back(std::strtoul(std::string(part).c_str(), nullptr, 10));
        if (dot == std::string_view::npos) break;
        version.remove_prefix(dot + 1);
    }
    if (numbers.size() < 2 || numbers.size() > 4) return std::nullopt;
    numbers.resize(4);
    return numbers;
}
bool plausible(const Release& release) {
    return numbersOf(release.version) && release.sha256.size() == 64 && release.sha256.find_first_not_of("0123456789abcdef") == std::string::npos &&
           release.size >= smallestInstaller && release.size <= largestInstaller;
}

// ----- Files ---------------------------------------------------------------------------------------
#ifdef _WIN32
struct CloseFile { void operator()(void* handle) const { CloseHandle(handle); } };
using File = std::unique_ptr<void, CloseFile>;
File openFile(const fs::path& path, DWORD access, DWORD share, DWORD creation, DWORD flags = FILE_ATTRIBUTE_NORMAL) {
    const HANDLE handle = CreateFileW(path.c_str(), access, share, nullptr, creation, flags, nullptr);
    return File(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}
// Only one compAInion at a time looks for updates. Windows lets go of the file even if that one crashes.
File lockFolder(const fs::path& folder) {
    std::error_code ignored;
    fs::create_directories(folder, ignored);
    return openFile(folder / "lock", GENERIC_WRITE, 0, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE);
}
#else
struct OpenFile {
    int number = -1;
    fs::path removed; // Taken away when it is closed.
    ~OpenFile() {
        if (!removed.empty()) unlink(removed.c_str());
        close(number);
    }
};
using File = std::unique_ptr<OpenFile>;
File openFile(const fs::path& path, int flags) {
    const int number = ::open(path.c_str(), flags | O_CLOEXEC, 0644);
    return number < 0 ? nullptr : File(new OpenFile{number, {}});
}
// Only one compAInion at a time looks for updates. macOS lets go of the file even if that one crashes.
File lockFolder(const fs::path& folder) {
    std::error_code ignored;
    fs::create_directories(folder, ignored);
    const auto path = folder / "lock";
    auto file = openFile(path, O_RDWR | O_CREAT);
    if (!file || flock(file->number, LOCK_EX | LOCK_NB) != 0) return nullptr;
    // The one before may have taken this very file away in the meantime. Then someone else may hold the new one.
    struct stat mine{}, there{};
    if (fstat(file->number, &mine) != 0 || stat(path.c_str(), &there) != 0 || mine.st_ino != there.st_ino) return nullptr;
    file->removed = path;
    return file;
}
#endif

std::uint64_t sizeOf(const fs::path& path) {
    std::error_code error;
    const auto size = fs::file_size(path, error);
    return error ? 0 : size;
}
// Reads the file from its start, a piece at a time.
#ifdef _WIN32
std::string sha256Of(HANDLE file, const std::function<bool()>& keepGoing) {
    struct CloseHash { void operator()(void* hash) const { BCryptDestroyHash(hash); } };
    BCRYPT_HASH_HANDLE made{};
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &made, nullptr, 0, nullptr, 0, 0) < 0) return {};
    const std::unique_ptr<void, CloseHash> hash(made);
    if (!SetFilePointerEx(file, {}, nullptr, FILE_BEGIN)) return {};
    std::vector<UCHAR> block(1 << 18);
    for (DWORD read = 0;;) {
        if (!keepGoing() || !ReadFile(file, block.data(), static_cast<DWORD>(block.size()), &read, nullptr)) return {};
        if (!read) break;
        if (BCryptHashData(made, block.data(), read, 0) < 0) return {};
    }
    std::array<UCHAR, 32> digest{};
    if (BCryptFinishHash(made, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) return {};
    std::string text;
    for (const UCHAR byte : digest) {
        text += "0123456789abcdef"[byte >> 4];
        text += "0123456789abcdef"[byte & 15];
    }
    return text;
}
#else
std::string sha256Of(const OpenFile* file, const std::function<bool()>& keepGoing) {
    CC_SHA256_CTX hash;
    CC_SHA256_Init(&hash);
    if (lseek(file->number, 0, SEEK_SET) < 0) return {};
    std::vector<unsigned char> block(1 << 18);
    while (true) {
        if (!keepGoing()) return {};
        const auto read = ::read(file->number, block.data(), block.size());
        if (read < 0) return {};
        if (!read) break;
        CC_SHA256_Update(&hash, block.data(), static_cast<CC_LONG>(read));
    }
    std::array<unsigned char, 32> digest{};
    CC_SHA256_Final(digest.data(), &hash);
    std::string text;
    for (const auto byte : digest) {
        text += "0123456789abcdef"[byte >> 4];
        text += "0123456789abcdef"[byte & 15];
    }
    return text;
}
#endif

fs::path partOf(const fs::path& installer) {
    auto part = installer;
    part += ".part";
    return part;
}
bool downloaded(const fs::path& folder, const Release& release) {
    return !release.version.empty() && sizeOf(folder / release.installer()) == release.size;
}
// Removes installers and unfinished downloads of any other version, and an unfinished one nobody continued for weeks.
void removeOthers(const fs::path& folder, const Release& keep) {
    std::error_code error;
    const auto installer = keep.version.empty() ? fs::path() : fs::path(keep.installer());
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        const auto name = it->path().filename();
        const auto text = name.wstring();
        if (!text.starts_with(L"compAInion-Setup-") && !text.starts_with(L"restart-")) continue;
        std::error_code ignored;
        const bool part = !installer.empty() && name == partOf(installer);
        const auto age = fs::file_time_type::clock::now() - fs::last_write_time(it->path(), ignored);
        const bool old = age > std::chrono::hours(24 * 14);
        if ((!installer.empty() && name == installer) || ((part || text.starts_with(L"restart-")) && !old)) continue;
        fs::remove(it->path(), ignored); // In use while the installer still runs. The next time gets it.
    }
}
// What is remembered, without a version that is no longer newer than this one.
UpdateState currentState(const UpdatePlace& place) {
    auto state = UpdateState::load(place.folder);
    if (!newerVersion(state.release.version, place.running)) state.release = {};
    return state;
}

} // namespace

// ----- Versions and releases -----------------------------------------------------------------------
bool newerVersion(std::string_view version, std::string_view than) {
    const auto left = numbersOf(version), right = numbersOf(than);
    return left && right && *left > *right;
}

LatestRelease readLatestRelease(std::string_view json, std::string_view running, Release& release, bool website) {
    const auto answer = JsonReader(json).read();
    if (!answer) return LatestRelease::Unusable;
    const auto *tag = answer->find("tag_name", Json::Kind::Text), *draft = answer->find("draft", Json::Kind::Bool),
               *early = answer->find("prerelease", Json::Kind::Bool), *assets = answer->find("assets", Json::Kind::List);
    if (!tag || !tag->text.starts_with('v') || !numbersOf(tag->text.substr(1)) || !draft || !early) return LatestRelease::Unusable;
    Release found;
    found.version = tag->text.substr(1);
    if (draft->on || early->on || !newerVersion(found.version, running)) return LatestRelease::NothingNewer;
    if (!assets) return LatestRelease::Unusable;
    for (const auto& [_, asset] : assets->items) {
        const auto *name = asset.find("name", Json::Kind::Text), *address = asset.find("browser_download_url", Json::Kind::Text),
                   *digest = asset.find("digest", Json::Kind::Text), *size = asset.find("size", Json::Kind::Number);
        if (!name || name->text != found.installer()) continue;
        // The whole address, not only its start: nothing in it may lead anywhere else.
        if (!address || address->text != downloadAddress(website) + tag->text + "/" + found.installer()) return LatestRelease::Unusable;
        if (!digest || !digest->text.starts_with("sha256:") || !size || size->text.size() > 12 ||
            size->text.find_first_not_of("0123456789") != std::string::npos) return LatestRelease::Unusable;
        found.sha256 = lower(digest->text.substr(7));
        found.size = std::strtoull(size->text.c_str(), nullptr, 10);
        if (!plausible(found)) return LatestRelease::Unusable;
        release = std::move(found);
        return LatestRelease::Newer;
    }
    return LatestRelease::Unusable;
}

// ----- What is remembered --------------------------------------------------------------------------
UpdateState UpdateState::load(const fs::path& folder) {
    std::ifstream in(folder / "state.cfg", std::ios::binary);
    UpdateState state;
    std::string name, value;
    while (in >> name >> value) {
        if (name == "checked") state.checked = std::strtoll(value.c_str(), nullptr, 10);
        else if (name == "asked") state.asked = std::strtoll(value.c_str(), nullptr, 10);
        else if (name == "version") state.release.version = value;
        else if (name == "size") state.release.size = std::strtoull(value.c_str(), nullptr, 10);
        else if (name == "sha256") state.release.sha256 = value;
        else if (name == "tried") state.tried = value;
        else if (name == "blocked") state.blocked = value;
    }
    if (!plausible(state.release)) state.release = {};
    return state;
}
void UpdateState::save(const fs::path& folder) const {
    fs::create_directories(folder);
    replaceFile(folder / "state.cfg", "Could not save what is known about updates", [&](auto& out) {
        out << "checked " << checked << "\nasked " << asked << '\n';
        if (!release.version.empty()) out << "version " << release.version << "\nsize " << release.size << "\nsha256 " << release.sha256 << '\n';
        if (!tried.empty()) out << "tried " << tried << '\n';
        if (!blocked.empty()) out << "blocked " << blocked << '\n';
    }, std::ios::binary);
}

bool websiteCopy(const fs::path& project) {
    std::error_code ignored;
    return fs::is_regular_file(project / websiteMark, ignored);
}
bool installedCopy(const fs::path& project) {
    std::error_code ignored;
    return fs::is_regular_file(project / "runtime" / "python" / "python.exe", ignored) && fs::is_regular_file(project / "Uninstall.exe", ignored);
}
bool automaticUpdates(const fs::path& options) {
    std::ifstream in(options);
    std::string name;
    for (int value = 0; in >> name >> value;)
        if (name == "updates") return value != 0;
    return true;
}
UpdatePlace updatePlace(const fs::path& project) {
#ifdef _WIN32
    std::wstring local(32768, L'\0');
    local.resize(GetEnvironmentVariableW(L"LOCALAPPDATA", local.data(), static_cast<DWORD>(local.size())));
    const auto home = fs::path(local) / "WaifuAI";
    const bool website = websiteCopy(project);
    // Apart, so an installer that one version downloaded is never started by the other.
    return {local.empty() ? fs::path() : home / (website ? "updates-website" : "updates"), project, home / "studio-options.cfg", WAIFU_VERSION, website};
#else
    // Where Studio keeps its settings, as environmentPath in launch.cpp has it.
    const auto folder = [](const char* variable, const char* below) {
        const char* value = std::getenv(variable);
        return value && *value ? fs::path(value) / below : fs::path();
    };
    auto home = folder("LOCALAPPDATA", "WaifuAI");
    if (home.empty()) home = folder("HOME", "Library/Application Support/WaifuAI");
    return {home.empty() ? fs::path() : home / "updates", project, home / "studio-options.cfg", WAIFU_VERSION};
#endif
}

// ----- Installing ----------------------------------------------------------------------------------
std::wstring quotedArgument(std::wstring_view argument) {
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'"') out.append(slashes + 1, L'\\'); // Backslashes only need doubling before a quote.
        slashes = c == L'\\' ? slashes + 1 : 0;
        out += c;
    }
    return out.append(slashes, L'\\') + L'"';
}
std::wstring installerCommand(const fs::path& installer, const fs::path& project, bool startup) {
    return quotedArgument(installer.wstring()) + L" --update --folder " + quotedArgument(project.wstring()) + (startup ? L" --startup" : L"");
}

#ifdef _WIN32
bool startInstaller(const UpdatePlace& place, bool startup) {
    if (place.folder.empty()) return false;
    try {
        auto state = currentState(place);
        if (state.release.version.empty()) return false;
        const auto installer = place.folder / state.release.installer();
        // Held open until it runs, so nobody can put another file in its place after the check.
        auto held = openFile(installer, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN);
        if (!held) return false;
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(held.get(), &size) || static_cast<std::uint64_t>(size.QuadPart) != state.release.size ||
            sha256Of(held.get(), [] { return true; }) != state.release.sha256) {
            held.reset();
            std::error_code ignored;
            fs::remove(installer, ignored);
            return false;
        }
        state.tried = state.release.version;
        state.blocked.clear();
        state.save(place.folder); // Before it starts. Without this note a failing one could start over and over.
        auto command = installerCommand(installer, place.project, startup);
        STARTUPINFOW info{};
        info.cb = sizeof(info);
        PROCESS_INFORMATION process{};
        // Out of any job this process is in, which could take the installer down with it. Not every job allows that.
        DWORD error = 0;
        for (const DWORD flags : {static_cast<DWORD>(CREATE_BREAKAWAY_FROM_JOB), DWORD{}}) {
#ifdef UPDATE_TESTING
            if (fs::exists(place.folder / "windows-blocks-it")) {
                error = blockedByPolicy;
                continue;
            }
#endif
            if (!CreateProcessW(installer.c_str(), command.data(), nullptr, nullptr, FALSE, flags | CREATE_NEW_PROCESS_GROUP, nullptr,
                                place.folder.c_str(), &info, &process)) {
                error = GetLastError();
                continue;
            }
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return true;
        }
        if (blockedByAppControl(error)) { // Settings says so.
            state.blocked = state.release.version;
            state.save(place.folder);
        }
    } catch (const std::exception&) {
        // The app opens as it is.
    }
    return false;
}
#else
// The releases only hold an installer for Windows. A Mac runs a source folder, which is updated with Git.
bool startInstaller(const UpdatePlace&, bool) { return false; }
#endif

bool startInstallerByItself(const UpdatePlace& place, bool startup) {
    if (place.folder.empty() || !automaticUpdates(place.options)) return false;
    const auto state = currentState(place);
    return state.tried != state.release.version && downloaded(place.folder, state.release) && startInstaller(place, startup);
}

// ----- The thread ----------------------------------------------------------------------------------
struct Updates::Work {
    enum class Ending { Done, Cut, Wrong, Full, Stopped }; // Cut: worth continuing later. Wrong: not what was promised.

    UpdatePlace place;
    int delay = 0;
    mutable std::mutex lock;
    std::condition_variable wake;
    Status status;
    struct Asked { bool check = false, download = false, restart = false; } asked;
    bool look = false, restartReady = false, finished = false;
    bool elsewhere = false; // Another compAInion is checking or downloading.
    std::atomic<bool> stopping = false, automatic = true;
    bool byHand = false; // What is being done now was asked for, so the switch doesn't matter.
    // The one being waited for, which stop() closes.
#ifdef _WIN32
    HINTERNET request = nullptr;
#else
    using DWORD = std::size_t;
    std::shared_ptr<mac::HttpStream> request;
#endif
    std::int64_t retryAt = 0;

    void run();
    void turn(Asked wanted, bool mayConnect);
    void publish(Stage stage, const UpdateState& state, bool full = false);
    void publishFiles(const UpdateState& state);
    [[nodiscard]] bool keepGoing() const { return !stopping && (byHand || automatic); }
    // from: how much of it is there already. begin gets where the answer starts and how long it is, and may refuse it.
    Ending get(std::string address, std::uint64_t from, int& code, const std::function<bool(std::uint64_t, std::optional<std::uint64_t>)>& begin,
               const std::function<bool(const char*, DWORD)>& data);
    Ending fetch(const Release& release);
};

namespace {
#ifdef _WIN32
struct CloseConnection { void operator()(void* handle) const { WinHttpCloseHandle(handle); } };
using Connection = std::unique_ptr<void, CloseConnection>;

std::string headerOf(HINTERNET request, DWORD which) {
    std::wstring text(4096, L'\0');
    DWORD bytes = static_cast<DWORD>(text.size() * sizeof(wchar_t));
    if (!WinHttpQueryHeaders(request, which, WINHTTP_HEADER_NAME_BY_INDEX, text.data(), &bytes, WINHTTP_NO_HEADER_INDEX)) return {};
    text.resize(bytes / sizeof(wchar_t));
    std::string plain;
    for (const wchar_t c : text) plain += c > 0 && c < 128 ? static_cast<char>(c) : '?';
    return plain;
}
#endif
std::optional<std::uint64_t> numberIn(std::string_view text) {
    const auto digits = std::min(text.find_first_not_of("0123456789"), text.size());
    if (!digits || digits > 15) return std::nullopt;
    return std::strtoull(std::string(text.substr(0, digits)).c_str(), nullptr, 10);
}
} // namespace

#ifdef _WIN32
Updates::Work::Ending Updates::Work::get(std::string address, std::uint64_t from, int& code,
                                         const std::function<bool(std::uint64_t, std::optional<std::uint64_t>)>& begin,
                                         const std::function<bool(const char*, DWORD)>& data) {
    const Connection session(WinHttpOpen(L"compAInion", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return Ending::Cut;
    WinHttpSetTimeouts(session.get(), 10000, 10000, 15000, 30000);
    for (int hop = 0; hop < 6; ++hop) {
        if (!keepGoing()) return Ending::Stopped;
        if (!address.starts_with("https://") || address.size() > 4000) return Ending::Wrong; // Also where a redirect leads.
        const std::wstring wide(address.begin(), address.end());
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) return Ending::Wrong;
        std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        const std::wstring path = std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) + std::wstring(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        INTERNET_PORT port = parts.nPort;
        DWORD secure = WINHTTP_FLAG_SECURE;
#ifdef UPDATE_TESTING // Only in tests/updates_test.cpp: every address is answered by a server on this computer.
        wchar_t testPort[16]{};
        if (!GetEnvironmentVariableW(L"UPDATE_TEST_PORT", testPort, 16)) return Ending::Cut;
        host = L"127.0.0.1";
        port = static_cast<INTERNET_PORT>(_wtoi(testPort));
        secure = 0;
#endif
        const Connection server(WinHttpConnect(session.get(), host.c_str(), port, 0));
        if (!server) return Ending::Cut;
        const HINTERNET made = WinHttpOpenRequest(server.get(), L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure);
        if (!made) return Ending::Cut;
        {
            const std::lock_guard hold(lock);
            if (stopping) {
                WinHttpCloseHandle(made);
                return Ending::Stopped;
            }
            request = made;
        }
        struct Finish { // Closes the request, unless stop() already did.
            Work& work;
            ~Finish() {
                const std::lock_guard hold(work.lock);
                if (work.request) WinHttpCloseHandle(std::exchange(work.request, nullptr));
            }
        } finish{*this};
        DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        WinHttpSetOption(made, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof(off));
        const std::wstring range = from ? L"Range: bytes=" + std::to_wstring(from) + L"-" : L"";
        if (!WinHttpSendRequest(made, range.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : range.c_str(), static_cast<DWORD>(range.size()),
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(made, nullptr))
            return stopping ? Ending::Stopped : Ending::Cut;
        code = static_cast<int>(numberIn(headerOf(made, WINHTTP_QUERY_STATUS_CODE)).value_or(0));
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
            address = headerOf(made, WINHTTP_QUERY_LOCATION);
            continue;
        }
        if (code != 200 && !(code == 206 && from)) return code >= 500 || code == 403 || code == 429 ? Ending::Cut : Ending::Wrong;
        std::uint64_t start = 0;
        if (code == 206) {
            const auto part = headerOf(made, WINHTTP_QUERY_CONTENT_RANGE);
            const auto said = part.starts_with("bytes ") ? numberIn(std::string_view(part).substr(6)) : std::nullopt;
            if (!said) return Ending::Wrong;
            start = *said;
        }
        const auto length = numberIn(headerOf(made, WINHTTP_QUERY_CONTENT_LENGTH));
        if (!begin(start, length)) return Ending::Wrong;
        std::vector<char> block(1 << 16);
        std::uint64_t got = 0;
        for (DWORD read = 0;;) {
            if (!keepGoing()) return Ending::Stopped;
            if (!WinHttpReadData(made, block.data(), static_cast<DWORD>(block.size()), &read)) return stopping ? Ending::Stopped : Ending::Cut;
            if (!read) return length && got < *length ? Ending::Cut : Ending::Done;
            got += read;
            if (!data(block.data(), read)) return Ending::Wrong;
        }
    }
    return Ending::Wrong;
}
#else
Updates::Work::Ending Updates::Work::get(std::string address, std::uint64_t from, int& code,
                                         const std::function<bool(std::uint64_t, std::optional<std::uint64_t>)>& begin,
                                         const std::function<bool(const char*, DWORD)>& data) {
    for (int hop = 0; hop < 6; ++hop) {
        if (!keepGoing()) return Ending::Stopped;
        if (!address.starts_with("https://") || address.size() > 4000) return Ending::Wrong; // Also where a redirect leads.
        mac::HttpRequest wanted;
        wanted.url = address;
#ifdef UPDATE_TESTING // Only in tests/updates_test.cpp: every address is answered by a server on this computer.
        const char* testPort = std::getenv("UPDATE_TEST_PORT");
        if (!testPort) return Ending::Cut;
        const auto path = address.find('/', std::string_view("https://").size());
        wanted.url = std::string("http://127.0.0.1:") + testPort + (path == std::string::npos ? "/" : address.substr(path));
#endif
        wanted.followRedirects = false; // Followed here, where each one is looked at first.
        if (from) wanted.headers.push_back("Range: bytes=" + std::to_string(from) + "-");
        std::shared_ptr<mac::HttpStream> made;
        {
            const std::lock_guard hold(lock);
            if (stopping) return Ending::Stopped;
            request = made = mac::HttpStream::open(wanted);
        }
        struct Finish { // Lets go of the request, unless stop() already did.
            Work& work;
            ~Finish() {
                const std::lock_guard hold(work.lock);
                work.request.reset();
            }
        } finish{*this};
        code = made->status();
        if (!code) return stopping ? Ending::Stopped : Ending::Cut;
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
            address = made->header("Location");
            continue;
        }
        if (code != 200 && !(code == 206 && from)) return code >= 500 || code == 403 || code == 429 ? Ending::Cut : Ending::Wrong;
        std::uint64_t start = 0;
        if (code == 206) {
            const auto part = made->header("Content-Range");
            const auto said = part.starts_with("bytes ") ? numberIn(std::string_view(part).substr(6)) : std::nullopt;
            if (!said) return Ending::Wrong;
            start = *said;
        }
        const auto length = numberIn(made->header("Content-Length"));
        if (!begin(start, length)) return Ending::Wrong;
        std::uint64_t got = 0;
        for (std::string piece;;) {
            if (!keepGoing()) return Ending::Stopped;
            if (!made->read(piece)) return stopping ? Ending::Stopped : Ending::Cut;
            if (piece.empty()) return length && got < *length ? Ending::Cut : Ending::Done;
            got += piece.size();
            if (!data(piece.data(), piece.size())) return Ending::Wrong;
        }
    }
    return Ending::Wrong;
}
#endif

Updates::Work::Ending Updates::Work::fetch(const Release& release) {
    const auto installer = place.folder / release.installer(), part = partOf(installer);
    std::error_code ignored;
    if (sizeOf(part) > release.size) fs::remove(part, ignored);
    auto have = sizeOf(part);
    const auto room = fs::space(place.folder, ignored);
    if (ignored || room.available < release.size - have + spareRoom) return Ending::Full;
    {
#ifdef _WIN32
        const auto file = openFile(part, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, OPEN_ALWAYS);
#else
        const auto file = openFile(part, O_RDWR | O_CREAT);
#endif
        if (!file) return Ending::Cut;
        bool written = true;
        const auto percent = [&] {
            const std::lock_guard hold(lock);
            status.percent = static_cast<int>(have * 100 / release.size);
        };
        const auto begin = [&](std::uint64_t start, std::optional<std::uint64_t> length) {
            // From the start when the server doesn't continue downloads.
            if ((start && start != have) || (length && *length != release.size - start)) return false;
            have = start;
#ifdef _WIN32
            LARGE_INTEGER to{};
            to.QuadPart = static_cast<LONGLONG>(start);
            return SetFilePointerEx(file.get(), to, nullptr, FILE_BEGIN) && SetEndOfFile(file.get());
#else
            return lseek(file.get()->number, static_cast<off_t>(start), SEEK_SET) >= 0 && ftruncate(file.get()->number, static_cast<off_t>(start)) == 0;
#endif
        };
        const auto data = [&](const char* bytes, DWORD count) {
            if (count > release.size - have) return false;
#ifdef _WIN32
            DWORD wrote = 0;
            written = WriteFile(file.get(), bytes, count, &wrote, nullptr) && wrote == count;
#else
            DWORD wrote = 0;
            while (wrote < count) {
                const auto more = write(file.get()->number, bytes + wrote, count - wrote);
                if (more <= 0) break;
                wrote += static_cast<DWORD>(more);
            }
            written = wrote == count;
#endif
            have += wrote;
            percent();
            return written;
        };
        percent();
        if (have < release.size) {
            int code = 0;
            auto ending = get(downloadAddress(place.website) + "v" + release.version + "/" + release.installer(), have, code, begin, data);
            if (!written) return Ending::Full;
            if (ending == Ending::Done && have != release.size) ending = Ending::Cut;
            if (ending != Ending::Done) return ending;
        }
        const auto digest = sha256Of(file.get(), [&] { return keepGoing(); });
        if (digest.empty()) return keepGoing() ? Ending::Cut : Ending::Stopped;
        if (digest != release.sha256) return Ending::Wrong;
#ifdef _WIN32
        FlushFileBuffers(file.get());
#else
        fsync(file.get()->number);
#endif
    }
#ifdef _WIN32
    return MoveFileExW(part.c_str(), installer.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? Ending::Done : Ending::Cut;
#else
    fs::rename(part, installer, ignored);
    return ignored ? Ending::Cut : Ending::Done;
#endif
}

void Updates::Work::publish(Stage stage, const UpdateState& state, bool full) {
    const std::lock_guard hold(lock);
    status.stage = stage;
    status.version = state.release.version;
    status.checked = state.checked;
    status.tried = !state.release.version.empty() && state.tried == state.release.version;
    status.blocked = status.tried && state.blocked == state.release.version;
    status.full = full;
    status.restarting = false;
}
void Updates::Work::publishFiles(const UpdateState& state) {
    publish(downloaded(place.folder, state.release) ? Stage::Ready : !state.release.version.empty() ? Stage::Available
            : state.checked ? Stage::UpToDate : Stage::Unknown, state);
}

void Updates::Work::turn(Asked wanted, bool mayConnect) {
    automatic = automaticUpdates(place.options); // Another Studio may have changed it.
    byHand = wanted.check || wanted.download;
    const auto mine = lockFolder(place.folder);
    auto state = currentState(place);
    elsewhere = !mine;
    if (!mine) { // Show how far the other one is.
        const auto part = state.release.version.empty() ? 0 : sizeOf(partOf(place.folder / state.release.installer()));
        if (part && !downloaded(place.folder, state.release)) {
            publish(Stage::Downloading, state);
            const std::lock_guard hold(lock);
            status.percent = static_cast<int>(std::min(part, state.release.size) * 100 / state.release.size);
        } else publishFiles(state);
        const std::lock_guard hold(lock);
        asked.check |= wanted.check;
        asked.download |= wanted.download;
        asked.restart |= wanted.restart;
        return;
    }
    removeOthers(place.folder, state.release);

    if (wanted.restart) {
        const auto installer = place.folder / state.release.installer();
        std::string digest;
        if (downloaded(place.folder, state.release))
#ifdef _WIN32
            if (const auto file = openFile(installer, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING)) digest = sha256Of(file.get(), [&] { return !stopping; });
#else
            if (const auto file = openFile(installer, O_RDONLY)) digest = sha256Of(file.get(), [&] { return !stopping; });
#endif
        if (!digest.empty() && digest == state.release.sha256) {
            publish(Stage::Ready, state);
            const std::lock_guard hold(lock);
            status.restarting = restartReady = true;
            return;
        }
        if (stopping) return;
        std::error_code ignored;
        fs::remove(installer, ignored); // Damaged. It has to be downloaded again.
        return publish(Stage::Failed, state);
    }

    const auto now = clockNow();
    const bool due = now - state.asked >= day || state.asked > now; // Later than now: the clock was put back.
    bool failed = false, full = false, did = false;
    if (wanted.check || (mayConnect && automatic && due && now >= retryAt)) {
        publish(Stage::Checking, state);
        did = true;
        std::string answer;
        int code = 0;
        const auto ending = get(latestAddress(place.website), 0, code, [](std::uint64_t, std::optional<std::uint64_t> length) { return length.value_or(0) <= largestAnswer; },
                                [&](const char* bytes, DWORD count) {
                                    answer.append(bytes, count);
                                    return answer.size() <= largestAnswer;
                                });
        if (stopping) return;
        if (code) state.asked = now;
        Release found;
        const auto latest = ending == Ending::Done ? readLatestRelease(answer, place.running, found, place.website) : LatestRelease::Unusable;
        if (latest == LatestRelease::Unusable) {
            failed = ending != Ending::Stopped;
            retryAt = now + 60 * 60;
        } else {
            state.checked = now;
            if (found != state.release) {
                // The same version with other contents starts over.
                if (found.version == state.release.version) removeOthers(place.folder, {});
                state.release = found; // Or none, when a version was taken back.
                removeOthers(place.folder, state.release);
            }
        }
        state.save(place.folder);
    }
    if (failed) {
        // A version that is already here can still be installed.
        if (downloaded(place.folder, state.release)) return publishFiles(state);
        auto shown = state;
        shown.release = {};
        return publish(Stage::Failed, shown);
    }

    const bool missing = !state.release.version.empty() && !downloaded(place.folder, state.release);
    if (missing && (wanted.download || (automatic && (wanted.check || (mayConnect && now >= retryAt))))) {
        publish(Stage::Downloading, state);
        did = true;
        byHand = wanted.download; // After a check by hand only the switch allows this.
        const auto ending = fetch(state.release);
        if (stopping) return;
        if (ending == Ending::Wrong) {
            const auto shown = state;
            std::error_code ignored;
            fs::remove(partOf(place.folder / state.release.installer()), ignored);
            state.release = {}; // The next check finds it again, so a broken one isn't downloaded over and over.
            state.checked = 0;
            state.save(place.folder);
            return publish(Stage::Failed, shown);
        }
        failed = ending == Ending::Cut || ending == Ending::Full;
        full = ending == Ending::Full;
        if (failed) retryAt = now + 15 * 60;
    }
    if (failed) return publish(Stage::Failed, state, full);
    {
        const std::lock_guard hold(lock);
        if (!did && status.stage == Stage::Failed && !downloaded(place.folder, state.release)) return; // It still says why.
    }
    publishFiles(state);
}

void Updates::Work::run() {
    const auto connectFrom = std::chrono::steady_clock::now() + std::chrono::seconds(delay);
    std::unique_lock hold(lock);
    while (!stopping) {
        const auto wanted = std::exchange(asked, {});
        look = false;
        const bool mayConnect = std::chrono::steady_clock::now() >= connectFrom;
        hold.unlock();
        try {
            turn(wanted, mayConnect);
        } catch (const std::exception&) {
            // Such as a folder that can't be written. The next time tries again.
            const std::lock_guard again(lock);
            status.stage = Stage::Failed;
            status.version.clear();
            status.restarting = false;
        }
        hold.lock();
        const auto soon = [&] { return stopping || look; };
        if (elsewhere) wake.wait_for(hold, std::chrono::seconds(1), soon);
        else if (!mayConnect) wake.wait_until(hold, connectFrom, soon);
        else wake.wait_for(hold, std::chrono::minutes(10), soon);
    }
    finished = true;
    wake.notify_all();
}

void Updates::start(UpdatePlace place, int delaySeconds) {
    if (place.folder.empty() || !installedCopy(place.project)) return;
    work_ = std::make_shared<Work>();
    work_->place = std::move(place);
    work_->delay = delaySeconds;
    work_->status.stage = Stage::Unknown;
    std::thread([work = work_] { work->run(); }).detach();
}
void Updates::stop() {
    const auto work = std::exchange(work_, nullptr);
    if (!work) return;
    std::unique_lock hold(work->lock);
    work->stopping = true;
#ifdef _WIN32
    if (work->request) WinHttpCloseHandle(std::exchange(work->request, nullptr)); // Ends the wait for the network.
#else
    if (work->request) std::exchange(work->request, nullptr)->cancel(); // Ends the wait for the network.
#endif
    work->wake.notify_all();
    // It keeps what it needs alive, so if Windows doesn't let go in time, nobody has to wait for it.
    work->wake.wait_for(hold, std::chrono::seconds(2), [&] { return work->finished; });
}
Updates::Status Updates::status() const {
    if (!work_) return {};
    const std::lock_guard hold(work_->lock);
    return work_->status;
}
void Updates::switched() {
    if (!work_) return;
    const std::lock_guard hold(work_->lock);
    work_->automatic = automaticUpdates(work_->place.options); // Also stops a download that wasn't asked for.
    work_->look = true;
    work_->wake.notify_all();
}
void Updates::check() {
    if (!work_) return;
    const std::lock_guard hold(work_->lock);
    work_->asked.check = work_->look = true;
    work_->wake.notify_all();
}
void Updates::download() {
    if (!work_) return;
    const std::lock_guard hold(work_->lock);
    work_->asked.download = work_->look = true;
    work_->wake.notify_all();
}
void Updates::restart() {
    if (!work_) return;
    const std::lock_guard hold(work_->lock);
    work_->status.restarting = true;
    if (work_->place.folder.empty()) work_->restartReady = true; // Only a picture of one.
    work_->asked.restart = work_->look = true;
    work_->wake.notify_all();
}
bool Updates::takeRestart() {
    if (!work_) return false;
    const std::lock_guard hold(work_->lock);
    return std::exchange(work_->restartReady, false);
}
void Updates::show(Status status) {
    work_ = std::make_shared<Work>();
    work_->finished = true;
    work_->status = std::move(status);
}

} // namespace waifu
