#include "account.hpp"

#include "files.hpp"
#include "json_reader.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dpapi.h>
#include <winhttp.h>
#else
#include "mac/system_http.hpp"
#include "mac/system_secret.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace waifu {

#ifdef WAIFU_WEBSITE_BUILD
std::string websiteHeaders(); // Not in this repository: see WAIFU_WEBSITE_SOURCE in CMakeLists.txt.
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using std::chrono::seconds;

namespace {

#ifdef _WIN32
constexpr const wchar_t* serverHost = L"ztqnusugdvlwrttfgdti.supabase.co";
#else
constexpr const char* serverAddress = "https://ztqnusugdvlwrttfgdti.supabase.co";
#endif
constexpr std::string_view serverPath = "/functions/v1/api";
constexpr std::size_t largestAnswer = 64u << 10;
constexpr seconds lookEvery = std::chrono::hours(6), lookAgain = std::chrono::minutes(10);

// Codes and tokens go into requests, so they may only hold what the server makes them of.
bool plainWord(std::string_view word, std::size_t longest) {
    return !word.empty() && word.size() <= longest &&
           std::ranges::all_of(word, [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; });
}
std::optional<int> wholeNumber(const Json& answer, std::string_view name) {
    const auto* found = answer.find(name, Json::Kind::Number);
    if (!found || found->text.size() > 9 || found->text.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    return std::atoi(found->text.c_str());
}
std::string wordIn(const Json& answer, std::string_view name, std::size_t longest) {
    const auto* found = answer.find(name, Json::Kind::Text);
    return found && plainWord(found->text, longest) ? found->text : std::string();
}

#ifdef _WIN32
std::string computerName() {
    std::wstring name(256, L'\0');
    DWORD size = static_cast<DWORD>(name.size());
    if (!GetComputerNameExW(ComputerNamePhysicalDnsHostname, name.data(), &size) || !size) return "Windows PC";
    name.resize(std::min<std::size_t>(size, 60)); // The server's limit.
    return utf8(fs::path(name));
}
#else
std::string computerName() {
    auto name = mac::computerName();
    if (name.empty()) return "Mac";
    if (name.size() > 60) name.resize(60); // The server's limit.
    return name;
}
#endif

#ifdef _WIN32
struct CloseConnection { void operator()(void* handle) const { WinHttpCloseHandle(handle); } };
using Connection = std::unique_ptr<void, CloseConnection>;
struct FreeLocal { void operator()(void* memory) const { LocalFree(memory); } };
#else
// What the token in account.key is encrypted with.
std::string tokenKey([[maybe_unused]] bool create) {
#ifdef ACCOUNT_TESTING // Only in tests/account_test.cpp, which must not touch this person's keychain.
    return std::string(32, 'k');
#else
    return mac::keychainKey(create);
#endif
}
#endif

} // namespace

std::string jsonText(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        if (static_cast<unsigned char>(c) < ' ') continue;
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + '"';
}

static std::optional<AccountPlan> planIn(const Json& answer) {
    const auto voice = wholeNumber(answer, "voice_seconds"), voiceUsed = wholeNumber(answer, "voice_seconds_used"),
               replies = wholeNumber(answer, "replies"), repliesUsed = wholeNumber(answer, "replies_used");
    const auto* resets = answer.find("resets_at", Json::Kind::Text);
    AccountPlan plan;
    plan.id = wordIn(answer, "plan_id", 20);
    std::tm time{};
    // The database works in UTC.
    if (plan.id.empty() || !voice || !voiceUsed || !replies || !repliesUsed || !resets ||
#ifdef _WIN32
        sscanf_s(resets->text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &time.tm_year, &time.tm_mon, &time.tm_mday, &time.tm_hour, &time.tm_min, &time.tm_sec) != 6)
#else
        std::sscanf(resets->text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &time.tm_year, &time.tm_mon, &time.tm_mday, &time.tm_hour, &time.tm_min, &time.tm_sec) != 6)
#endif
        return std::nullopt;
    time.tm_year -= 1900;
    --time.tm_mon;
#ifdef _WIN32
    plan.resetsAt = _mkgmtime64(&time);
#else
    plan.resetsAt = timegm(&time);
#endif
    if (plan.resetsAt < 0) return std::nullopt;
    plan.voiceSeconds = *voice;
    plan.voiceSecondsUsed = *voiceUsed;
    plan.replies = *replies;
    plan.repliesUsed = *repliesUsed;
    return plan;
}
std::optional<AccountPlan> readAccountPlan(std::string_view json) {
    const auto answer = JsonReader(json).read();
    return answer ? planIn(*answer) : std::nullopt;
}

// ----- The token -----------------------------------------------------------------------------------
#ifdef _WIN32
std::string loadAccountToken(const fs::path& file) {
    auto kept = readFile(file);
    if (kept.empty() || kept.size() > 8192) return {};
    DATA_BLOB in{static_cast<DWORD>(kept.size()), reinterpret_cast<BYTE*>(kept.data())}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    const std::unique_ptr<BYTE, FreeLocal> freed(out.pbData);
    std::string token(reinterpret_cast<const char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    return plainWord(token, 200) ? token : std::string();
}
void saveAccountToken(const fs::path& file, std::string_view token) {
    std::string plain(token);
    DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(plain.data())}, out{};
    if (!CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) throw std::runtime_error("Windows could not encrypt the account's token");
    const std::unique_ptr<BYTE, FreeLocal> freed(out.pbData);
    fs::create_directories(file.parent_path());
    replaceFile(file, "Could not save the account's token", [&](auto& stream) { stream.write(reinterpret_cast<const char*>(out.pbData), out.cbData); }, std::ios::binary);
}
#else
std::string loadAccountToken(const fs::path& file) {
    const auto kept = readFile(file);
    if (kept.empty() || kept.size() > 8192) return {};
    const auto token = mac::unseal({kept.data(), kept.size()}, tokenKey(false));
    return token && plainWord(*token, 200) ? *token : std::string();
}
void saveAccountToken(const fs::path& file, std::string_view token) {
    const auto sealed = mac::seal(token, tokenKey(true));
    if (sealed.empty()) throw std::runtime_error("macOS could not encrypt the account's token");
    fs::create_directories(file.parent_path());
    replaceFile(file, "Could not save the account's token", [&](auto& stream) { stream.write(sealed.data(), static_cast<std::streamsize>(sealed.size())); }, std::ios::binary);
}
#endif

// ----- The thread ----------------------------------------------------------------------------------
struct Account::Work {
    struct Answer {
        int code = 0; // 0: there was none.
        std::optional<Json> body;
        [[nodiscard]] bool says(std::string_view error) const {
            const auto* said = body ? body->find("error", Json::Kind::Text) : nullptr;
            return said && said->text == error;
        }
    };

    fs::path file;
    std::string version;
    mutable std::mutex lock;
    std::condition_variable wake;
    Status status;
    std::optional<std::string> page;
    // What the interface asked for. An answer that arrives after a cancel or a sign-out no longer counts.
    struct Asked { bool cancel = false, signOut = false, connect = false, look = false; } asked;
    Clock::time_point lookedAt{};
    std::atomic<bool> stopping = false;
    bool finished = false;
    // The one being waited for, which stop() closes.
#ifdef _WIN32
    HINTERNET request = nullptr;
#else
    std::shared_ptr<mac::HttpStream> request;
#endif

    // Only the thread uses these.
    std::string token, deviceCode;
    Clock::time_point lookAt, pollAt, expiresAt;
    seconds interval{5};

#ifdef _WIN32
    using Method = const wchar_t*;
    static constexpr Method post = L"POST", get = L"GET";
#else
    using Method = const char*;
    static constexpr Method post = "POST", get = "GET";
#endif
    Answer ask(Method method, std::string_view path, const std::string& body, std::string_view bearer);
    void run();
    void begin();
    void poll();
    void look();
    void tellSignedOut(const std::string& old);
    // Shows it, unless the person changed their mind in the meantime. Says whether it did.
    bool publish(Status next) {
        const std::lock_guard hold(lock);
        if (asked.cancel || asked.signOut) return false;
        status = std::move(next);
        return true;
    }
};

#ifdef _WIN32
Account::Work::Answer Account::Work::ask(const wchar_t* method, std::string_view path, const std::string& body, std::string_view bearer) {
    Answer answer;
    const Connection session(WinHttpOpen(L"compAInion", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return answer;
    WinHttpSetTimeouts(session.get(), 10000, 10000, 15000, 20000);
    const wchar_t* host = serverHost;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    DWORD secure = WINHTTP_FLAG_SECURE;
#ifdef ACCOUNT_TESTING // Only in tests/account_test.cpp: a server on this computer answers.
    wchar_t testPort[16]{};
    if (!GetEnvironmentVariableW(L"ACCOUNT_TEST_PORT", testPort, 16)) return answer;
    host = L"127.0.0.1";
    port = static_cast<INTERNET_PORT>(_wtoi(testPort));
    secure = 0;
#endif
    const Connection server(WinHttpConnect(session.get(), host, port, 0));
    if (!server) return answer;
    const std::string whole = std::string(serverPath) + std::string(path);
    const HINTERNET made = WinHttpOpenRequest(server.get(), method, std::wstring(whole.begin(), whole.end()).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure);
    if (!made) return answer;
    {
        const std::lock_guard hold(lock);
        if (stopping) {
            WinHttpCloseHandle(made);
            return answer;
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
    // Without redirects: the token must not follow one to somewhere else.
    DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    WinHttpSetOption(made, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof(off));
    std::wstring headers = L"Content-Type: application/json\r\n";
#ifdef WAIFU_WEBSITE_BUILD
    static const std::string ours = websiteHeaders();
    headers.append(ours.begin(), ours.end());
#endif
    if (!bearer.empty()) headers += L"Authorization: Bearer " + std::wstring(bearer.begin(), bearer.end()) + L"\r\n";
    if (!WinHttpSendRequest(made, headers.c_str(), static_cast<DWORD>(headers.size()), const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                            static_cast<DWORD>(body.size()), 0) || !WinHttpReceiveResponse(made, nullptr)) return answer;
    DWORD code = 0, size = sizeof(code);
    if (!WinHttpQueryHeaders(made, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX)) return answer;
    std::string text;
    char block[4096];
    for (DWORD read = 0;;) {
        if (!WinHttpReadData(made, block, sizeof(block), &read)) return answer;
        if (!read) break;
        text.append(block, read);
        if (text.size() > largestAnswer) return answer;
    }
    answer.code = static_cast<int>(code);
    answer.body = JsonReader(text).read();
    return answer;
}
#else
Account::Work::Answer Account::Work::ask(const char* method, std::string_view path, const std::string& body, std::string_view bearer) {
    Answer answer;
    std::string server = serverAddress;
#ifdef ACCOUNT_TESTING // Only in tests/account_test.cpp: a server on this computer answers.
    const char* testPort = std::getenv("ACCOUNT_TEST_PORT");
    if (!testPort) return answer;
    server = std::string("http://127.0.0.1:") + testPort;
#endif
    mac::HttpRequest wanted;
    wanted.method = method;
    wanted.url = server + std::string(serverPath) + std::string(path);
    wanted.headers = {"Content-Type: application/json"};
    if (!bearer.empty()) wanted.headers.push_back("Authorization: Bearer " + std::string(bearer));
    wanted.body = body;
    wanted.timeoutSeconds = 20;
    wanted.followRedirects = false; // The token must not follow one to somewhere else.
    std::shared_ptr<mac::HttpStream> made;
    {
        const std::lock_guard hold(lock);
        if (stopping) return answer;
        request = made = mac::HttpStream::open(wanted);
    }
    struct Finish { // Lets go of the request, unless stop() already did.
        Work& work;
        ~Finish() {
            const std::lock_guard hold(work.lock);
            work.request.reset();
        }
    } finish{*this};
    const int code = made->status();
    if (!code) return answer;
    std::string text;
    for (std::string piece;;) {
        if (!made->read(piece)) return answer;
        if (piece.empty()) break;
        text += piece;
        if (text.size() > largestAnswer) return answer;
    }
    answer.code = code;
    answer.body = JsonReader(text).read();
    return answer;
}
#endif

void Account::Work::begin() {
    const auto answer = ask(post, "/device/start", "{\"name\":" + jsonText(computerName()) + ",\"app_version\":" + jsonText(version) + "}", {});
    const auto word = [&](std::string_view name) { return answer.code == 200 && answer.body ? wordIn(*answer.body, name, 200) : std::string(); };
    const std::string secret = word("device_code"), code = word("user_code");
    if (secret.empty() || code.empty() || code.size() > 12) {
        publish({Stage::SignedOut, answer.says("slow_down") ? Problem::Busy : Problem::Offline, {}, {}});
        return;
    }
    if (!publish({Stage::Waiting, Problem::None, code, {}})) return;
    deviceCode = secret;
    interval = seconds(std::clamp(wholeNumber(*answer.body, "interval").value_or(5), 1, 60));
    expiresAt = Clock::now() + seconds(std::clamp(wholeNumber(*answer.body, "expires_in").value_or(600), 1, 3600));
    pollAt = Clock::now() + interval;
    const std::lock_guard hold(lock);
    if (!asked.cancel) page = pageFor(code);
}

void Account::Work::poll() {
    if (Clock::now() >= expiresAt) {
        deviceCode.clear();
        publish({Stage::SignedOut, Problem::Expired, {}, {}});
        return;
    }
    const auto answer = ask(post, "/device/poll", "{\"device_code\":" + jsonText(deviceCode) + "}", {});
    if (stopping) return;
    pollAt = Clock::now() + interval;
    if (answer.code == 410 && answer.says("expired")) {
        deviceCode.clear();
        publish({Stage::SignedOut, Problem::Expired, {}, {}});
        return;
    }
    const auto given = answer.code == 200 && answer.body ? wordIn(*answer.body, "token", 200) : std::string();
    if (given.empty()) return; // Not approved yet, or the network is gone for a moment.
    deviceCode.clear();
    {
        // Kept and shown as one step, so a cancel comes either before both or after both.
        const std::lock_guard hold(lock);
        if (!asked.cancel) {
            try {
                saveAccountToken(file, given);
                token = given;
                status = {Stage::Connected, Problem::None, {}, {}};
                lookAt = Clock::now();
                return;
            } catch (const std::exception&) {
                status = {Stage::SignedOut, Problem::NotSaved, {}, {}};
            }
        }
    }
    tellSignedOut(given); // Nobody has this one, so it shouldn't take one of the plan's places.
}

void Account::Work::look() {
    {
        const std::lock_guard hold(lock);
        lookedAt = Clock::now();
        asked.look = false;
    }
    const auto answer = ask(get, "/me?app_version=" + version, {}, token);
    if (stopping) return;
    // Only our own server's word counts. Any other refusal, such as a hotel's sign-in page, isn't about this PC.
    if (answer.code == 401 && answer.says("signed_out")) {
        {
            const std::lock_guard hold(lock);
            if (asked.signOut) return;
            std::error_code ignored;
            fs::remove(file, ignored);
            status = {Stage::SignedOut, Problem::Removed, {}, {}};
        }
        token.clear();
        return;
    }
    const auto plan = answer.code == 200 && answer.body ? planIn(*answer.body) : std::nullopt;
    lookAt = Clock::now() + (plan ? lookEvery : lookAgain);
    const std::lock_guard hold(lock);
    if (asked.signOut) return;
    status.problem = plan ? Problem::None : Problem::Offline;
    if (plan) status.plan = plan; // Otherwise the last known one stays.
}

void Account::Work::tellSignedOut(const std::string& old) {
    const auto answer = ask(post, "/device/sign-out", "{}", old);
    if (stopping || answer.code == 200 || (answer.code == 401 && answer.says("signed_out"))) return;
    const std::lock_guard hold(lock);
    if (status.stage == Stage::SignedOut && status.problem == Problem::None) status.problem = Problem::StillListed;
}

void Account::Work::run() {
    std::unique_lock hold(lock);
    while (!stopping) {
        const auto wanted = std::exchange(asked, {});
        const auto now = Clock::now();
        hold.unlock();
        try {
            if (wanted.cancel) deviceCode.clear();
            if (wanted.signOut && !token.empty()) tellSignedOut(std::exchange(token, {}));
            if (wanted.connect && token.empty()) begin();
            else if (!deviceCode.empty() && now >= std::min(pollAt, expiresAt)) poll();
            else if (!token.empty() && (wanted.look || now >= lookAt)) look();
        } catch (const std::exception&) {
            pollAt = Clock::now() + interval;
            lookAt = Clock::now() + lookAgain;
        }
        hold.lock();
        auto next = Clock::now() + std::chrono::hours(1);
        if (!deviceCode.empty()) next = std::min({next, pollAt, expiresAt});
        else if (!token.empty()) next = std::min(next, lookAt);
        wake.wait_until(hold, next, [&] { return stopping || asked.cancel || asked.signOut || asked.connect || asked.look; });
    }
    finished = true;
    wake.notify_all();
}

// ----- From outside --------------------------------------------------------------------------------
void Account::start(fs::path file, std::string version, int delaySeconds) {
    stop();
    work_ = std::make_shared<Work>();
    work_->token = loadAccountToken(file);
    work_->file = std::move(file);
    work_->version = std::move(version);
    work_->status.stage = work_->token.empty() ? Stage::SignedOut : Stage::Connected;
    work_->lookAt = Clock::now() + seconds(delaySeconds);
    std::thread([work = work_] { work->run(); }).detach();
}
void Account::stop() {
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
    work->wake.wait_for(hold, seconds(2), [&] { return work->finished; });
}
Account::Status Account::status() const {
    if (!work_) return {};
    const std::lock_guard hold(work_->lock);
    return work_->status;
}
void Account::connect() {
    if (!work_) return;
    const std::lock_guard hold(work_->lock);
    if (work_->status.stage != Stage::SignedOut) return;
    work_->status = {Stage::Starting, Problem::None, {}, {}};
    work_->asked.connect = true;
    work_->wake.notify_all();
}
void Account::cancel() {
    if (!work_) return;
    const std::lock_guard hold(work_->lock);
    if (work_->status.stage != Stage::Starting && work_->status.stage != Stage::Waiting) return;
    work_->status = {Stage::SignedOut, Problem::None, {}, {}};
    work_->page.reset();
    work_->asked.connect = false;
    work_->asked.cancel = true;
    work_->wake.notify_all();
}
void Account::refresh() {
    if (!work_) return;
    const std::lock_guard hold(work_->lock);
    if (work_->status.stage != Stage::Connected || work_->asked.look || Clock::now() - work_->lookedAt < seconds(60)) return;
    work_->asked.look = true;
    work_->wake.notify_all();
}
void Account::signOut() {
    if (!work_) return;
    const std::lock_guard hold(work_->lock);
    if (work_->status.stage != Stage::Connected) return;
    if (!work_->file.empty()) fs::remove(work_->file); // First here. This PC is signed out even if the server can't be told.
    work_->status = {Stage::SignedOut, Problem::None, {}, {}};
    work_->asked.look = false;
    work_->asked.signOut = true;
    work_->wake.notify_all();
}
std::optional<std::string> Account::takePage() {
    if (!work_) return std::nullopt;
    const std::lock_guard hold(work_->lock);
    return std::exchange(work_->page, std::nullopt);
}
std::string Account::pageFor(std::string_view code) { return "https://compainion.cc/connect?code=" + std::string(code); }
void Account::show(Status status) {
    stop();
    work_ = std::make_shared<Work>();
    work_->finished = true;
    work_->status = std::move(status);
}

} // namespace waifu
