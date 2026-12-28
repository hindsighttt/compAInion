#pragma once

// What the app asks macOS for, where Windows has functions of its own. No Objective-C here, so any file can use it.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct GLFWwindow;

namespace waifu::mac {

[[nodiscard]] std::filesystem::path executablePath();
[[nodiscard]] std::string computerName();
// A web address, a file or a folder, opened as Finder would. Returns whether macOS took it.
bool open(const std::string& target);
void showError(const std::string& message); // A window, for when there is no terminal to read.
// Files are chosen in a sheet-less panel. Extensions come without a dot. Nothing when cancelled.
[[nodiscard]] std::optional<std::filesystem::path> chooseFile(const std::string& title, const std::vector<std::string>& extensions);
[[nodiscard]] std::optional<std::filesystem::path> chooseSaveFile(const std::string& title, const std::string& name, const std::string& extension);

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::vector<std::string> headers; // "Name: value"
    std::string body;
    double timeoutSeconds = 30;
    bool followRedirects = true;
};
struct HttpResponse {
    int status = 0; // 0 when there was no answer. Then error says why.
    std::string body;
    std::string error;
};
// Waits for the answer. For a thread that may block, never the one that draws.
[[nodiscard]] HttpResponse fetch(const HttpRequest& request);

} // namespace waifu::mac
