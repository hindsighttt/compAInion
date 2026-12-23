#pragma once

#include "default_character.hpp"
#include "render_settings.hpp"
#ifdef _WIN32
#include "desktop_overlay.hpp"
#endif

#include <filesystem>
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
#ifdef _WIN32
    std::optional<CornerPeekSettings> cornerPeek;
#endif
    RenderSettings rendering;
};

enum class CharacterAction { Open, Save, Create };

struct CharacterRequest {
    CharacterAction action;
    std::string id; // For Create: a character this one takes the place of, or empty.
    std::string name;
    std::string personality;
};

std::optional<std::string> readPersonality(const std::filesystem::path& path);
void validatePersonality(std::string_view text);
void writePersonality(const std::filesystem::path& path, std::string_view text);

class CharacterLibrary {
public:
    explicit CharacterLibrary(std::filesystem::path directory);

    [[nodiscard]] std::vector<CharacterEntry> entries() const;
    [[nodiscard]] CharacterProfile load(std::string_view id) const;
    [[nodiscard]] std::filesystem::path personalityPath(std::string_view id) const;
#ifdef _WIN32
    [[nodiscard]] std::filesystem::path cornerPeekPath(std::string_view id) const;
#endif
    [[nodiscard]] std::string lastSelected() const;
    // The headshot file is named after everything that shapes the picture, so a changed model or look needs a new one.
    [[nodiscard]] std::filesystem::path headshotPath(const CharacterProfile& profile) const;
    // Replaces the character's older headshots.
    void saveHeadshot(const CharacterProfile& profile, std::string_view png) const;
    CharacterEntry create(CharacterProfile profile, std::string name, std::string_view personality);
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
