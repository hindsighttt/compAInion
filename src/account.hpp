#pragma once

// The person's compAInion account: connecting this PC to it, what its plan allows, and signing out again.
// The server's side is the website's api function. Everything slow happens on a thread of its own. The interface only
// reads status() and asks for things. The token that proves which PC this is is encrypted for this Windows user in
// account.key, and only ever sent to our own server: from here, and from the voice session, which reads it with
// tools/account.py.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace waifu {

struct AccountPlan {
    std::string id; // free, plus or pro.
    int voiceSeconds = 0, voiceSecondsUsed = 0, replies = 0, repliesUsed = 0;
    std::int64_t resetsAt = 0;
    bool operator==(const AccountPlan&) const = default;
};
// Reads the server's answer about a connected PC. Nothing when it isn't one.
std::optional<AccountPlan> readAccountPlan(std::string_view json);
std::string jsonText(std::string_view text); // In quotes.

// The token, encrypted for this Windows user. Empty when there is none, or it was made by someone else or elsewhere.
std::string loadAccountToken(const std::filesystem::path& file);
void saveAccountToken(const std::filesystem::path& file, std::string_view token);

class Account {
public:
    enum class Stage { Off, SignedOut, Starting, Waiting, Connected }; // Off: not started.
    enum class Problem {
        None,
        Offline,     // The server couldn't be reached, or didn't understand.
        Busy,        // Too many codes were asked for from this network.
        Expired,     // Nobody approved the code in time.
        Removed,     // This PC was signed out on the website.
        NotSaved,    // The token couldn't be written.
        StillListed, // Signed out here, but the website couldn't be told.
    };
    struct Status {
        Stage stage = Stage::Off;
        Problem problem = Problem::None;
        std::string code;                // While Waiting: what the website asks for.
        std::optional<AccountPlan> plan; // Once the server has said it.
    };

    Account() = default;
    ~Account() { stop(); }
    Account(const Account&) = delete;
    Account& operator=(const Account&) = delete;

    // Nothing goes to the server before the delay is over, unless it is asked for. Without an account, nothing at all.
    void start(std::filesystem::path file, std::string version, int delaySeconds = 5);
    void stop(); // Never waits long for the network.
    [[nodiscard]] Status status() const;
    void connect();
    void cancel();
    void refresh(); // Can be called all the time: it asks once a minute at most.
    void signOut(); // Throws when the token can't be removed.
    // The website's page to approve this PC on, once for every new code.
    [[nodiscard]] std::optional<std::string> takePage();
    static std::string pageFor(std::string_view code);
    void show(Status status); // For pictures.

private:
    struct Work;
    std::shared_ptr<Work> work_;
};

} // namespace waifu
