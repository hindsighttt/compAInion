#pragma once

// How compAInion.exe starts: the folders it uses, and the voice session a plain double-click opens.

#include <filesystem>
#include <vector>

namespace waifu {

// Empty when the variable is not set.
std::filesystem::path environmentPath(const char* variable);
std::filesystem::path systemPromptFile(const std::filesystem::path& executableDirectory);
std::filesystem::path characterDirectory(const std::filesystem::path& executableDirectory);

#if defined(_WIN32) || defined(__APPLE__)
std::filesystem::path runningExecutable();
// The viewer is a windowed app, so it has no console of its own. When started from a terminal without
// redirection, print there; when a parent process passed pipes or files, those are already in place.
void attachParentConsole();
// Starts the voice session without a console window. Its output goes to build\voice-chat\session.log, and
// the end of that log is shown if it stops with an error. startup: launched at sign-in, so open in Live.
// update: whether Studio was closed to install an update, which the caller then has to do.
int startVoiceSession(const std::filesystem::path& executable, bool startup, bool& update);
// Whether another process of this very file is running.
bool otherCopyRunning(const std::filesystem::path& executable);
// Starts the installer of a downloaded update, if there is one to install without being asked. Then this has to exit.
bool updateAtStart(const std::filesystem::path& executable, bool startup);
// After Studio closed for an update: tells the process that started the voice session, or starts the installer here
// when there is none. trial: for tests, which never start one here.
void finishForUpdate(const std::filesystem::path& executable, bool trial);
// Opens Studio without a voice session, in a process of its own.
void openWithoutVoice(const std::filesystem::path& executable, bool live);
// Whether a window of another process started from this file, after the call that made this, can be seen.
class OtherWindow {
public:
    explicit OtherWindow(std::filesystem::path executable);
    [[nodiscard]] bool visible() const;

private:
    [[nodiscard]] std::vector<unsigned long> processes(bool withWindow) const;
    std::filesystem::path executable_;
    std::vector<unsigned long> before_;
};
#endif

} // namespace waifu
