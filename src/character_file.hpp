#pragma once

// A whole character in one file, to share her or take her to another computer.
//
// It is an ordinary zip whose files are stored as they are, under fixed names. What belongs to this computer or to the
// person stays out: folders, shortcuts, volume, keys and permissions.

#include "character_profile.hpp"

#include <cstdint>
#include <functional>

namespace waifu {

inline constexpr const char* characterFileExtension = ".companion";

struct CharacterFile {
    std::filesystem::path file;
    CharacterProfile profile; // Without an ID, and its model is only a file name.
    std::string personality;
    std::string headshot; // A PNG, or empty.
};

// From 0 to 1. Called on the thread that does the work, and may throw to stop it.
using FileProgress = std::function<void(float)>;

[[nodiscard]] bool isCharacterFile(const std::filesystem::path& file);

// What a model's file says about it, without loading its geometry. Throws when it isn't a model.
struct ModelFacts {
    std::uintmax_t bytes = 0;
    std::size_t animations = 0;
};
[[nodiscard]] bool isModelFile(const std::filesystem::path& file); // By its ending: GLB, glTF or VRM.
[[nodiscard]] ModelFacts readModelFacts(const std::filesystem::path& file);
// A name to suggest for who is in it, from what the file is called.
[[nodiscard]] std::string nameForModel(const std::filesystem::path& file);
// Writes the character as she was last saved.
void exportCharacter(const CharacterLibrary& library, std::string_view id, const std::filesystem::path& target, const FileProgress& progress = {});
// Reads everything except the model, so she can be shown before anything is added.
[[nodiscard]] CharacterFile readCharacterFile(const std::filesystem::path& file);
// Adds her, with a number behind her name when it is taken. The library gets a copy of the model.
CharacterEntry importCharacter(const CharacterFile& character, CharacterLibrary library, const FileProgress& progress = {});

} // namespace waifu
