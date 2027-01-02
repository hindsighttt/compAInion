#pragma once

// What the first start does behind its window: remembering how far it got, checking the parts and the API keys,
// and the helper that listens to the microphone and downloads the speech model. The window is ui/first_start.cpp.

#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace waifu {

// The app folder a voice session would use, and the Python in it. The Python may not exist yet.
std::filesystem::path projectFolder(const std::filesystem::path& executable);
std::filesystem::path projectPython(const std::filesystem::path& project);

struct FirstStartProgress {
    bool done = false;
    int step = 0, reached = 0;
    std::string you, her, personality;
    std::string character; // The id of the one it made.
    std::filesystem::path model;
    bool sample = false;

    static std::optional<FirstStartProgress> load(const std::filesystem::path& file);
    void save(const std::filesystem::path& file) const;
};

enum class FirstStartNeed { No, Setup, KeysMissing, SignIn };
// Whether a plain start should open the first start. A copy that has been used before never gets it, only Studio
// without voice when its keys are missing. The website's version only talks through an account, so it asks to sign in instead.
FirstStartNeed firstStartNeed(const std::filesystem::path& progress, const std::filesystem::path& characters, const std::filesystem::path& voice,
                              bool website = false);

struct KeyInfo {
    const char *name, *file, *variable, *purpose;
    const wchar_t* url;
    bool required;
};
inline constexpr std::array<KeyInfo, 4> keyInfo{{
    {"DeepSeek", "deepseek.key", "DEEPSEEK_API_KEY", "Writes her replies.", L"https://platform.deepseek.com/api_keys", true},
    {"Fish Audio", "fish.key", "FISH_API_KEY", "Gives her a voice.", L"https://fish.audio/app/api-keys/", true},
    {"Tavily", "tavily.key", "TAVILY_API_KEY", "Used for web search when set.", L"https://app.tavily.com/home", false},
    {"Brave Search", "brave.key", "BRAVE_SEARCH_API_KEY", "Used for web search when Tavily isn't set.", L"https://api-dashboard.search.brave.com/app/keys", false}}};
std::string readKeyFile(const std::filesystem::path& path);
void writeSmallFile(const std::filesystem::path& path, std::string_view text);
bool keyFromEnvironment(const KeyInfo& key);

// Asks a service whether it knows a key, without using any credit. The key goes to that service only.
class KeyCheck {
public:
    enum class Result { None, Checking, Good, Bad, Unknown }; // Unknown: the service couldn't be reached.
    void start(std::size_t service, std::string key); // Forgets an earlier check. service: in keyInfo, the first three.
    void clear() { shared_.reset(); }
    [[nodiscard]] Result result() const { return shared_ ? shared_->load() : Result::None; }
    void show(Result result) { shared_ = std::make_shared<std::atomic<Result>>(result); }

private:
    std::shared_ptr<std::atomic<Result>> shared_; // The thread keeps its own, so nobody waits for the network.
};

// Python and Node.js, looked for on another thread.
struct PartsCheck {
    enum class State { Waiting, Good, Missing };
    struct Part { std::atomic<State> state{State::Waiting}; std::string found; bool blocked = false; }; // state is written last. blocked: Windows refused to start it.
    Part python, node, voice; // voice: play_lipsync.mjs, which a Release build puts next to the app.
};
std::shared_ptr<PartsCheck> checkParts(const std::filesystem::path& project);

// tools/first_start.py. Every line it says comes out of read(), split at its tabs.
class FirstStartHelper {
public:
    FirstStartHelper(const std::filesystem::path& project, const std::filesystem::path& voice);
    ~FirstStartHelper(); // It stops by itself when the pipe closes.
    FirstStartHelper(const FirstStartHelper&) = delete;
    FirstStartHelper& operator=(const FirstStartHelper&) = delete;
    void tell(std::string_view command);
    [[nodiscard]] std::vector<std::vector<std::string>> read();
    [[nodiscard]] bool running() const { return running_; }

private:
#ifdef _WIN32
    void* process_ = nullptr;
    void* input_ = nullptr;
    void* output_ = nullptr;
#else
    int process_ = 0; // Its number, and our ends of its pipes.
    int input_ = -1, output_ = -1;
#endif
    std::thread reader_;
    std::mutex lock_;
    std::vector<std::vector<std::string>> said_;
    std::atomic<bool> running_ = false;
};

} // namespace waifu
