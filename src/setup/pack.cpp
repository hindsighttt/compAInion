// Puts the app's files behind the setup program. Used by tools/package.ps1, never shipped.
//
//   setup-pack <setup program> <folder> <version> <output exe>

#include "archive.hpp"
#include "failure.hpp"

#include <iostream>

int wmain(int argc, wchar_t** argv) {
    if (argc != 5) {
        std::cerr << "Usage: setup-pack <setup program> <folder> <version> <output exe>\n";
        return 2;
    }
    try {
        setup::pack(argv[1], argv[2], setup::utf8(argv[3]), argv[4]);
        const auto made = setup::readArchive(argv[4]);
        if (made.damaged || made.empty()) throw std::runtime_error("The packed setup can't be read back");
        std::cout << made.files.size() << " files, " << made.size / 1048576 << " MB unpacked, "
                  << std::filesystem::file_size(argv[4]) / 1048576 << " MB packed\n";
        return 0;
    } catch (const setup::Failure& failure) {
        std::cerr << "Packing failed: " << setup::utf8(failure.file.native()) << " (Windows error " << failure.code << ")\n";
    } catch (const std::exception& error) {
        std::cerr << "Packing failed: " << error.what() << '\n';
    }
    return 1;
}
