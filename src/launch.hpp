#pragma once

// How compAInion.exe starts: the folders it uses, and the voice session a plain double-click opens.

#include <filesystem>

namespace waifu {

// Empty when the variable is not set.
std::filesystem::path environmentPath(const char* variable);
std::filesystem::path systemPromptFile(const std::filesystem::path& executableDirectory);
std::filesystem::path characterDirectory(const std::filesystem::path& executableDirectory);

#ifdef _WIN32
std::filesystem::path runningExecutable();
// The viewer is a windowed app, so it has no console of its own. When started from a terminal without
// redirection, print there; when a parent process passed pipes or files, those are already in place.
void attachParentConsole();
// Starts the voice session without a console window. Its output goes to build\voice-chat\session.log, and
// the end of that log is shown if it stops with an error. startup: launched at sign-in, so open in Live.
int startVoiceSession(const std::filesystem::path& executable, bool startup = false);
#endif

} // namespace waifu
