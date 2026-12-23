#pragma once

// Installs, updates, repairs and removes compAInion. No interface here: the window and the silent mode both use it.

#include "archive.hpp"
#include "failure.hpp"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace setup {

struct Installed {
    std::filesystem::path folder;
    std::string version;
};
std::optional<Installed> findInstalled();
int compareVersions(const std::string& a, const std::string& b); // Below zero when a is older.
std::filesystem::path defaultFolder();
std::filesystem::path programIn(const std::filesystem::path& folder);
std::filesystem::path ownPath();
std::filesystem::path temporaryFolder();

// Free bytes where this folder is or would be.
std::uint64_t freeSpace(const std::filesystem::path& folder);
std::uint64_t neededSpace(const Archive& archive);
// Why it can't go there, in a sentence, or nothing. For a new install.
std::string folderProblem(const std::filesystem::path& folder, const Archive& archive);

bool appRunning(const std::filesystem::path& folder);
bool closeApp(const std::filesystem::path& folder); // False when something is still open.
void launch(const std::filesystem::path& folder);

struct Keys { std::string deepseek, fish; };
bool plausibleKey(std::string_view key);
bool hasKeys(const std::filesystem::path& folder);
bool hasSpeechModel(const std::filesystem::path& folder);
void saveKeys(const std::filesystem::path& folder, const Keys& keys);

struct Choices {
    std::filesystem::path folder;
    bool fresh = true;           // Nothing is installed there yet.
    bool desktopShortcut = false;
    bool startWithWindows = false;
};

// One run on a thread of its own.
class Job {
public:
    enum class Step { Starting, App, Runtime, Placing, Shortcuts, RemovingApp, RemovingModel, RemovingShortcuts };
    Job() = default;
    ~Job();
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;

    void install(const Archive& archive, Choices choices);
    void remove(std::filesystem::path folder, bool deleteData, const Archive& archive);

    [[nodiscard]] float progress() const { return progress_; }
    [[nodiscard]] Step step() const { return step_; }
    [[nodiscard]] bool finished() const { return finished_; }
    [[nodiscard]] bool canStop() const { return canStop_; } // Not while files are being swapped, which takes a moment.
    [[nodiscard]] const std::optional<Failure>& failure() const { return failure_; } // Once finished.
    void pause(bool on);
    void cancel(); // Puts everything back. Finishes with Failure::Kind::Cancelled.
    void wait();

private:
    void start(std::function<void()> work);
    void checkpoint();
    void doInstall(const Archive& archive, const Choices& choices);
    void doRemove(const std::filesystem::path& folder, bool deleteData, const Archive& archive);

    std::atomic<float> progress_ = 0;
    std::atomic<Step> step_ = Step::Starting;
    std::atomic<bool> finished_ = false, canStop_ = true, paused_ = false, cancelled_ = false;
    std::optional<Failure> failure_;
    std::thread thread_;
};

} // namespace setup
