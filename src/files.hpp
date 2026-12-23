#pragma once

// Small helpers for text and files that several parts of the app share.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace waifu {

inline std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

inline std::filesystem::path pathFromUtf8(std::string_view text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

// Letters outside ASCII stay as they are.
inline std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// Without spaces, line breaks and other control characters around it.
inline std::string trimmed(std::string_view text) {
    const auto space = [](unsigned char ch) { return ch <= ' '; };
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
    return std::string(text);
}

// API keys are single tokens of visible ASCII. Anything else is a paste mistake, such as a whole sentence or two keys.
inline bool plausibleKey(std::string_view key) {
    return key.size() >= 8 && std::ranges::all_of(key, [](unsigned char c) { return c > ' ' && c < 127; });
}

// Empty when the file can't be read.
inline std::vector<char> readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Writes the new contents next to the file and then swaps them in, so nobody ever reads half a file and a failed
// save keeps the old one. write gets the stream. Throws with this message when writing fails, or what the file
// system reports when the swap does.
void replaceFile(const std::filesystem::path& path, const char* failure, const auto& write,
                 std::ios::openmode mode = std::ios::out) {
    static std::atomic<unsigned> count{};
    auto staging = path;
    staging += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
               std::to_string(count++);
    try {
        std::ofstream out(staging, mode);
        write(out);
        out.close();
        if (!out) throw std::runtime_error(failure);
        std::filesystem::rename(staging, path);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(staging, ignored);
        throw;
    }
}

} // namespace waifu
