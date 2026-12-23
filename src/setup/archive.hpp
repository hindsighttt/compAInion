#pragma once

// The app's files, packed behind the setup program in the same exe.
//
// Files are grouped into blocks that Windows' own LZMS compression packs one by one, so several can be unpacked at
// the same time. Every block carries its SHA-256, which catches a damaged download before anything is replaced.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace setup {

struct PackedFile {
    std::string path; // Relative, with forward slashes.
    std::uint64_t size = 0, modified = 0; // Modified as a Windows file time.
    std::uint32_t block = 0, offset = 0;
};
struct PackedBlock {
    std::uint64_t at = 0; // From the start of the exe.
    std::uint32_t packed = 0, size = 0;
    std::vector<unsigned char> hash;
};
struct Archive {
    std::filesystem::path file;
    std::string version;
    std::uint64_t start = 0; // Where the program ends and the files begin.
    std::uint64_t size = 0;  // Unpacked.
    std::uint64_t appSize = 0; // What comes before the runtime.
    std::vector<PackedFile> files;
    std::vector<PackedBlock> blocks;
    bool damaged = false; // There is something behind the program, but it can't be read.
    [[nodiscard]] bool empty() const { return files.empty(); }
};

// Reads what is packed behind this exe. Empty for the uninstaller, which carries nothing.
Archive readArchive(const std::filesystem::path& exe);
// Unpacks everything. advance gets the unpacked bytes so far and is called from several threads; it may throw to stop.
void unpack(const Archive& archive, const std::filesystem::path& target, const std::function<void(std::uint64_t)>& advance);
void pack(const std::filesystem::path& program, const std::filesystem::path& folder, const std::string& version, const std::filesystem::path& output);

std::vector<unsigned char> sha256(const void* data, std::size_t size);
std::wstring wide(std::string_view text);
std::string utf8(std::wstring_view text);
std::filesystem::path under(const std::filesystem::path& folder, std::string_view relative);

} // namespace setup
