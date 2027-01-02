#pragma once

// Which version of compAInion this copy is, and new versions of an installed copy: looking for them on GitHub, downloading them, and starting their installer.
// Everything slow happens on a thread of its own. The interface only reads status() and asks for things.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace waifu {

// There are two versions. The one on GitHub runs with the person's own keys. The one on the website only runs with an
// account: its installer adds this file (tools/package.ps1 -Website), so installing one version over the other changes
// the copy. The server gives the Free plan only to the website's version. Paid accounts also work in an app built from
// this code, with this file next to README.md.
inline constexpr const char* websiteMark = "website-version.txt";
bool websiteCopy(const std::filesystem::path& project);

struct Release {
    std::string version, sha256; // Empty when there is none.
    std::uint64_t size = 0;
    bool operator==(const Release&) const = default;
    [[nodiscard]] std::string installer() const { return "compAInion-Setup-" + version + ".exe"; }
};
// Compares number by number, so 0.10.0 is newer than 0.9.2. False when either isn't a version.
bool newerVersion(std::string_view version, std::string_view than);
// Reads GitHub's answer about the latest release. Unusable: it can't be read, or it is newer but not what we expect.
enum class LatestRelease { Newer, NothingNewer, Unusable };
LatestRelease readLatestRelease(std::string_view json, std::string_view running, Release& release, bool website = false);

// What is remembered in <updates folder>/state.cfg.
struct UpdateState {
    std::int64_t checked = 0; // When GitHub last said what the latest version is.
    std::int64_t asked = 0;   // When it last answered at all. The daily limit counts from here.
    Release release;          // Newer than the version that wrote this.
    std::string tried;        // The version whose installer was last started.
    std::string blocked;      // The version whose installer Windows refused to start.

    static UpdateState load(const std::filesystem::path& folder);
    void save(const std::filesystem::path& folder) const;
};

// Copies the installer made have both of these. A source folder never updates itself.
bool installedCopy(const std::filesystem::path& project);
// The switch in Settings, from Studio's options file. On unless it was turned off.
bool automaticUpdates(const std::filesystem::path& options);

struct UpdatePlace {
    std::filesystem::path folder;  // Where updates are kept.
    std::filesystem::path project; // The installed copy.
    std::filesystem::path options; // Studio's options file.
    std::string running;           // This version.
    bool website = false;          // Its updates come from the website's releases, never from the ones with own keys.
};
UpdatePlace updatePlace(const std::filesystem::path& project);

// One argument of a command line, quoted the way Windows programs read it.
std::wstring quotedArgument(std::wstring_view argument);
std::wstring installerCommand(const std::filesystem::path& installer, const std::filesystem::path& project, bool startup);
// Checks the downloaded installer once more and starts it. The caller then has to exit. False when it couldn't.
bool startInstaller(const UpdatePlace& place, bool startup);
// The same, but only if the switch is on and this version's installer wasn't started before.
bool startInstallerByItself(const UpdatePlace& place, bool startup);

class Updates {
public:
    enum class Stage { Source, Unknown, Checking, UpToDate, Available, Downloading, Ready, Failed };
    struct Status {
        Stage stage = Stage::Source;
        std::string version;      // The newer one. Empty while Failed when the check itself failed.
        int percent = 0;
        std::int64_t checked = 0; // 0 for never.
        bool tried = false;       // Ready, but installing it didn't work before.
        bool blocked = false;     // Tried, and Windows refused to start it.
        bool full = false;        // Failed, because the disk is.
        bool restarting = false;
    };

    Updates() = default;
    ~Updates() { stop(); }
    Updates(const Updates&) = delete;
    Updates& operator=(const Updates&) = delete;

    void start(UpdatePlace place, int delaySeconds = 20); // Nothing goes to GitHub before the delay is over.
    void stop(); // Never waits long for the network.
    [[nodiscard]] Status status() const;
    void switched(); // The switch was changed and saved.
    void check();
    void download();
    void restart();
    // True once after restart(), when the installer was found to be fine: time to quit and start it.
    [[nodiscard]] bool takeRestart();
    void show(Status status); // For pictures.

private:
    struct Work;
    std::shared_ptr<Work> work_;
};

} // namespace waifu
