#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>

namespace setup {

// Something that stopped an install, with what the person needs to know to fix it.
struct Failure : std::runtime_error {
    enum class Kind { Cancelled, Running, Space, Locked, Denied, Damaged, Folder, Other };
    Kind kind = Kind::Other;
    std::filesystem::path file;
    unsigned long code = 0; // Windows' error.
    std::string program;    // Who has the file open, when Windows knows.
    bool restored = true;   // Everything is back to how it was before.
    bool openingApp = false;

    explicit Failure(Kind what, std::filesystem::path where = {}, unsigned long error = 0)
        : std::runtime_error("Setup failed"), kind(what), file(std::move(where)), code(error) {}
    explicit Failure(unsigned long error, std::filesystem::path where = {});
};

} // namespace setup
