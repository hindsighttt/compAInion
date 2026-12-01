#pragma once

#include <filesystem>
#include <memory>

namespace waifu {

// Lowers other apps' volume (per-app WASAPI sessions) while she speaks, then restores it.
// A worker thread owns all COM work, so the render loop only flips an atomic flag.
class AppDucker {
public:
    // recoveryFile remembers the original volumes so a crash can't leave other apps quiet.
    explicit AppDucker(std::filesystem::path recoveryFile);
    ~AppDucker();
    AppDucker(const AppDucker&) = delete;
    AppDucker& operator=(const AppDucker&) = delete;

    // wanted: true while she is speaking. level: fraction of each app's own volume to keep (0..1).
    void set(bool wanted, float level);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace waifu
