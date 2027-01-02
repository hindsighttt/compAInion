#pragma once

#include "default_character.hpp"
#include "render_settings.hpp"
#if defined(_WIN32) || defined(__APPLE__)
#include "desktop_overlay.hpp"
#endif

#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace waifu {

inline constexpr std::size_t personalityByteLimit = 16 * 1024;

struct CharacterVoice {
    int volume = 100;
    int replyDelayMs = 400;
    int replyTransitionPreset = 1;
    int transitionMotion = 55;
    int fishModel = 0;
    int fishQuality = 0;
    double fishSpeed = 1.0;
    std::string fishVoiceReference = default_character::voice;
    bool bufferReply = true;
    bool animateReplies = true;
    bool waitForLoopEnd = true;
    bool emotions = true;
    bool animationControl = false;

    // What stays with the character when another one is opened. The rest is shared by all of them.
    auto own() { return std::tie(fishVoiceReference, fishSpeed, animateReplies, waitForLoopEnd, replyTransitionPreset, transitionMotion); }
    [[nodiscard]] auto own() const {
        return std::tie(fishVoiceReference, fishSpeed, animateReplies, waitForLoopEnd, replyTransitionPreset, transitionMotion);
    }
};

struct CharacterEntry {
    std::string id;
    std::string name;
    std::filesystem::path headshot; // Empty until there is one.
};

struct CharacterProfile {
    CharacterEntry entry;
    std::filesystem::path model;
    std::vector<std::string> clips;
    std::size_t clipIndex = 0;
    std::string clip;
    std::string idle;
    std::string thinking;
    float time = 0.0f;
    bool paused = false;
    bool looping = true;
    int renderView = 0;
    std::optional<CharacterVoice> voice;
#if defined(_WIN32) || defined(__APPLE__)
    std::optional<CornerPeekSettings> cornerPeek;
#endif
    RenderSettings rendering;
};

enum class CharacterAction { Open, Save, Create, Export, Import, Add };

struct CharacterRequest {
    CharacterAction action;
    std::string id; // For Create: a character this one takes the place of, or empty.
    std::string name;
    std::string personality;
    std::filesystem::path file; // For Export: where to. For Add: her model.
    CharacterVoice voice; // For Add.
};

std::optional<std::string> readPersonality(const std::filesystem::path& path);
void validatePersonality(std::string_view text);
void writePersonality(const std::filesystem::path& path, std::string_view text);
// Without spaces around it. Throws when a character can't have it.
[[nodiscard]] std::string validName(std::string name);
// This name, or with a number behind it when one of them has it.
[[nodiscard]] std::string freeName(const std::vector<CharacterEntry>& entries, const std::string& name);
// Everything in profile.cfg. The personality and the corner peek settings have files of their own.
CharacterProfile readProfile(std::istream& in, std::string_view id);
void writeProfile(std::ostream& out, const CharacterProfile& profile);

class CharacterLibrary {
public:
    explicit CharacterLibrary(std::filesystem::path directory);

    [[nodiscard]] std::vector<CharacterEntry> entries() const;
    [[nodiscard]] CharacterProfile load(std::string_view id) const;
    [[nodiscard]] std::filesystem::path personalityPath(std::string_view id) const;
#if defined(_WIN32) || defined(__APPLE__)
    [[nodiscard]] std::filesystem::path cornerPeekPath(std::string_view id) const;
#endif
    [[nodiscard]] std::string lastSelected() const;
    // The headshot file is named after everything that shapes the picture, so a changed model or look needs a new one.
    [[nodiscard]] std::filesystem::path headshotPath(const CharacterProfile& profile) const;
    // Replaces the character's older headshots.
    void saveHeadshot(const CharacterProfile& profile, std::string_view png) const;
    // With a modelFile, that file moves in with the character. It has to be on the same drive.
    CharacterEntry create(CharacterProfile profile, std::string name, std::string_view personality, const std::filesystem::path& modelFile = {});
    // Takes back a character that was only just created.
    void discard(std::string_view id) const;
    // This name, or with a number behind it when it is taken.
    [[nodiscard]] std::string freeName(const std::string& name) const;
    [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }
    // Gives a character another name and personality.
    void rename(CharacterProfile& profile, std::string name, std::string_view personality) const;
    void save(const CharacterProfile& profile) const;
    void select(std::string_view id) const;

private:
    // Without spaces around it. Throws when it can't be used. The character with this id may have it already.
    [[nodiscard]] std::string usableName(std::string name, std::string_view id = {}) const;
    std::filesystem::path directory_;
};

} // namespace waifu
