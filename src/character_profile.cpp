#include "character_profile.hpp"
#include "files.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <random>
#include <sstream>
#include <stdexcept>

namespace waifu {
namespace fs = std::filesystem;
namespace {

bool validId(std::string_view id) {
    return !id.empty() && id.size() <= 64 &&
           id.find_first_not_of("0123456789abcdef-") == std::string_view::npos;
}

std::string newId() {
    std::ostringstream result;
    result << std::hex << std::chrono::steady_clock::now().time_since_epoch().count()
           << '-' << std::random_device{}();
    return result.str();
}

void writeFile(const fs::path& file, const auto& write) {
    replaceFile(file, "Could not save character data.", [&](auto& out) {
        out.imbue(std::locale::classic());
        write(out);
    }, std::ios::binary);
}

CharacterEntry readEntry(std::istream& in, std::string_view id, std::string& version) {
    std::string name;
    if (!(in >> version >> std::quoted(name)) ||
        (version != "waifu-character-1" && version != "waifu-character-2") || name.empty()) {
        throw std::runtime_error("Invalid character preset.");
    }
    return {std::string(id), std::move(name)};
}

void writeVoice(std::ostream& out, const CharacterVoice& voice) {
    out << voice.volume << ' ' << voice.replyDelayMs << ' ' << voice.replyTransitionPreset << ' '
        << voice.transitionMotion << ' ' << voice.fishModel << ' ' << voice.fishQuality << ' '
        << std::setprecision(std::numeric_limits<double>::max_digits10) << voice.fishSpeed << ' '
        << std::quoted(voice.fishVoiceReference) << ' ' << voice.bufferReply << ' '
        << voice.animateReplies << ' ' << voice.waitForLoopEnd << ' ' << voice.emotions << ' '
        << voice.animationControl << '\n';
}

CharacterVoice readVoice(std::istream& in) {
    CharacterVoice voice;
    if (!(in >> voice.volume >> voice.replyDelayMs >> voice.replyTransitionPreset >> voice.transitionMotion
          >> voice.fishModel >> voice.fishQuality >> voice.fishSpeed >> std::quoted(voice.fishVoiceReference)
          >> voice.bufferReply >> voice.animateReplies >> voice.waitForLoopEnd >> voice.emotions >> voice.animationControl)
        || voice.volume < 0 || voice.volume > 100 || voice.replyDelayMs < 0 || voice.replyDelayMs > 3000 ||
        voice.replyTransitionPreset < 0 || voice.replyTransitionPreset > 1 || voice.transitionMotion < 0 ||
        voice.transitionMotion > 100 || voice.fishModel < 0 || voice.fishQuality < 0 ||
        !std::isfinite(voice.fishSpeed) || voice.fishVoiceReference.size() != 32 ||
        voice.fishVoiceReference.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
        throw std::runtime_error("Invalid character voice settings.");
    }
    return voice;
}

bool isHeadshot(const fs::path& file) {
    return file.extension() == ".png" && utf8(file.filename()).starts_with("headshot-");
}

} // namespace

std::optional<std::string> readPersonality(const fs::path& path) {
    if (!fs::exists(path)) return std::nullopt;
    if (!fs::is_regular_file(path)) throw std::runtime_error("Choose a regular personality prompt file.");
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Could not open the personality prompt.");
    std::string text(personalityByteLimit + 1, '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (in.bad() || (in.fail() && !in.eof())) throw std::runtime_error("Could not read the personality prompt.");
    text.resize(static_cast<std::size_t>(in.gcount()));
    if (text.size() > personalityByteLimit) throw std::runtime_error("The personality prompt exceeds 16 KiB.");
    if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);
    return text;
}

void validatePersonality(std::string_view text) {
    if (text.size() > personalityByteLimit || text.find_first_not_of(" \t\r\n\f\v") == std::string_view::npos ||
        text.find('\0') != std::string_view::npos) {
        throw std::runtime_error("Enter a nonempty personality prompt of up to 16 KiB.");
    }
    const char* end = text.data() + text.size();
    for (const char* cursor = text.data(); cursor < end;) {
        unsigned int codepoint = 0;
        const int length = ImTextCharFromUtf8(&codepoint, cursor, end);
        if (!length || (codepoint == 0xfffd &&
            (length != 3 || std::string_view(cursor, 3) != "\xef\xbf\xbd"))) {
            throw std::runtime_error("The personality prompt must be valid UTF-8.");
        }
        cursor += length;
    }
}

void writePersonality(const fs::path& path, std::string_view text) {
    validatePersonality(text);
    writeFile(path, [&](auto& out) { out << text; });
}

CharacterLibrary::CharacterLibrary(fs::path directory) : directory_(std::move(directory)) {}

std::vector<CharacterEntry> CharacterLibrary::entries() const {
    std::vector<CharacterEntry> result;
    if (!fs::exists(directory_)) return result;
    for (const auto& item : fs::directory_iterator(directory_)) {
        const auto id = utf8(item.path().filename());
        if (!validId(id) || !item.is_directory()) continue;
        std::ifstream in(item.path() / "profile.cfg", std::ios::binary);
        if (in) {
            try {
                std::string version;
                auto entry = readEntry(in, id, version);
                std::error_code ignored;
                for (const auto& file : fs::directory_iterator(item.path(), ignored))
                    if (isHeadshot(file.path())) entry.headshot = file.path();
                result.push_back(std::move(entry));
            } catch (const std::runtime_error&) {
                // Ignore directories without a readable preset header.
            }
        }
    }
    std::ranges::sort(result, {}, &CharacterEntry::name);
    return result;
}

CharacterProfile CharacterLibrary::load(std::string_view id) const {
    if (!validId(id)) throw std::runtime_error("Invalid character preset ID.");
    std::ifstream in(directory_ / id / "profile.cfg", std::ios::binary);
    auto profile = readProfile(in, id);
    const auto prompt = readPersonality(personalityPath(id));
    validatePersonality(prompt.value_or(""));
#if defined(_WIN32) || defined(__APPLE__)
    profile.cornerPeek = CornerPeekSettings::load(cornerPeekPath(id));
#endif
    return profile;
}

CharacterProfile readProfile(std::istream& in, std::string_view id) {
    in.imbue(std::locale::classic());
    CharacterProfile profile;
    std::string version;
    profile.entry = readEntry(in, id, version);
    std::string modelText;
    bool hasVoice;
    if (!(in >> std::quoted(modelText) >> std::quoted(profile.clip) >> std::quoted(profile.idle)
          >> std::quoted(profile.thinking) >> profile.time >> profile.paused >> profile.looping
          >> profile.renderView >> hasVoice) || modelText.empty() || !std::isfinite(profile.time) ||
        profile.time < 0.0f || profile.renderView < 0 || profile.renderView > 4) {
        throw std::runtime_error("Invalid character model or animation settings.");
    }
    profile.model = fs::path(std::u8string(modelText.begin(), modelText.end()));
    if (hasVoice) profile.voice = readVoice(in);
    if (version == "waifu-character-2") {
        std::size_t count;
        if (!(in >> profile.clipIndex >> count) || count > 10000 ||
            (count == 0 ? profile.clipIndex != 0 : profile.clipIndex >= count)) {
            throw std::runtime_error("Invalid character animation list.");
        }
        profile.clips.resize(count);
        for (auto& name : profile.clips) {
            if (!(in >> std::quoted(name))) throw std::runtime_error("Invalid character animation name.");
        }
    }
    in.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    profile.rendering = readRenderSettings(in);
    return profile;
}

fs::path CharacterLibrary::personalityPath(std::string_view id) const {
    if (!validId(id)) throw std::runtime_error("Invalid character preset ID.");
    return directory_ / id / "personality.txt";
}

#if defined(_WIN32) || defined(__APPLE__)
fs::path CharacterLibrary::cornerPeekPath(std::string_view id) const {
    if (!validId(id)) throw std::runtime_error("Invalid character preset ID.");
    return directory_ / id / "corner-peek.cfg";
}
#endif

std::string CharacterLibrary::lastSelected() const {
    std::ifstream in(directory_ / "active.txt");
    std::string id;
    return in >> id && validId(id) ? id : std::string{};
}

std::string validName(std::string name) {
    const auto start = name.find_first_not_of(" \t");
    if (start == std::string::npos || name.size() > 80 || name.find_first_of("\r\n") != std::string::npos ||
        name.find("##") != std::string::npos)
        throw std::runtime_error("Enter a character name of up to 80 bytes on one line, without ##.");
    return name.substr(start, name.find_last_not_of(" \t") - start + 1);
}

std::string CharacterLibrary::usableName(std::string name, std::string_view id) const {
    name = validName(std::move(name));
    if (std::ranges::any_of(entries(), [&](const CharacterEntry& entry) { return entry.name == name && entry.id != id; }))
        throw std::runtime_error("A character already has that name.");
    return name;
}

void CharacterLibrary::rename(CharacterProfile& profile, std::string name, std::string_view personality) const {
    name = usableName(std::move(name), profile.entry.id);
    validatePersonality(personality);
    writePersonality(personalityPath(profile.entry.id), personality);
    profile.entry.name = std::move(name);
    save(profile);
}

CharacterEntry CharacterLibrary::create(CharacterProfile profile, std::string name, std::string_view personality, const fs::path& modelFile) {
    name = usableName(std::move(name));
    validatePersonality(personality);
    fs::create_directories(directory_);
    profile.entry = {newId(), std::move(name)};
    const auto folder = directory_ / profile.entry.id;
    if (!fs::create_directory(folder)) throw std::runtime_error("Could not create the character directory.");
    try {
        if (!modelFile.empty()) {
            profile.model = fs::absolute(folder / ("model" + utf8(modelFile.extension())));
            fs::rename(modelFile, profile.model);
        }
        writePersonality(personalityPath(profile.entry.id), personality);
        save(profile);
    } catch (...) {
        discard(profile.entry.id);
        throw;
    }
    return profile.entry;
}

void CharacterLibrary::discard(std::string_view id) const {
    if (!validId(id)) return;
    const auto folder = directory_ / id;
    std::error_code ignored;
    std::vector<fs::path> made;
    for (const auto& file : fs::directory_iterator(folder, ignored)) {
        const auto name = utf8(file.path().filename());
        if (name == "personality.txt" || name == "profile.cfg" || name == "corner-peek.cfg" || utf8(file.path().stem()) == "model" ||
            isHeadshot(file.path())) made.push_back(file.path());
    }
    for (const auto& file : made) fs::remove(file, ignored);
    fs::remove(folder, ignored); // Only when nothing else is in it.
}

std::string CharacterLibrary::freeName(const std::string& name) const { return waifu::freeName(entries(), name); }

std::string freeName(const std::vector<CharacterEntry>& known, const std::string& name) {
    const auto taken = [&](const std::string& other) {
        return std::ranges::any_of(known, [&](const CharacterEntry& entry) { return lower(entry.name) == lower(other); });
    };
    std::string result = name;
    for (int number = 2; taken(result); ++number) {
        const std::string suffix = " " + std::to_string(number);
        std::size_t length = std::min(name.size(), 80 - suffix.size());
        while (length < name.size() && length && (static_cast<unsigned char>(name[length]) & 0xc0) == 0x80) --length; // Whole letters.
        result = name.substr(0, length) + suffix;
    }
    return result;
}

void writeProfile(std::ostream& out, const CharacterProfile& profile) {
    out << "waifu-character-2\n" << std::quoted(profile.entry.name) << '\n' << std::quoted(utf8(profile.model))
        << '\n' << std::quoted(profile.clip) << '\n' << std::quoted(profile.idle) << '\n'
        << std::quoted(profile.thinking) << '\n' << std::setprecision(std::numeric_limits<float>::max_digits10)
        << profile.time << ' ' << profile.paused << ' ' << profile.looping << ' ' << profile.renderView
        << ' ' << profile.voice.has_value() << '\n';
    if (profile.voice) writeVoice(out, *profile.voice);
    out << profile.clipIndex << ' ' << profile.clips.size() << '\n';
    for (const auto& clip : profile.clips) out << std::quoted(clip) << '\n';
    writeRenderSettings(out, profile.rendering);
}

void CharacterLibrary::save(const CharacterProfile& profile) const {
    if (!validId(profile.entry.id)) throw std::runtime_error("Invalid character preset ID.");
    writeFile(directory_ / profile.entry.id / "profile.cfg", [&](auto& out) {
        writeProfile(out, profile);
    });
#if defined(_WIN32) || defined(__APPLE__)
    if (profile.cornerPeek) profile.cornerPeek->save(cornerPeekPath(profile.entry.id));
#endif
}

fs::path CharacterLibrary::headshotPath(const CharacterProfile& profile) const {
    if (!validId(profile.entry.id)) throw std::runtime_error("Invalid character preset ID.");
    std::error_code ignored;
    std::ostringstream shape;
    shape.imbue(std::locale::classic());
    // The first number counts changes to how headshots are drawn.
    shape << "1\n" << utf8(profile.model) << '\n' << fs::file_size(profile.model, ignored) << '\n'
          << static_cast<long long>(fs::last_write_time(profile.model, ignored).time_since_epoch().count()) << '\n' << profile.idle << '\n';
    auto look = profile.rendering;
    look.vsync = true; // Shared by everyone and invisible.
    writeRenderSettings(shape, look);
    std::uint64_t hash = 14695981039346656037ull; // FNV-1a
    for (const char c : shape.str()) hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    std::ostringstream name;
    name << "headshot-" << std::hex << std::setw(16) << std::setfill('0') << hash << ".png";
    return directory_ / profile.entry.id / name.str();
}

void CharacterLibrary::saveHeadshot(const CharacterProfile& profile, std::string_view png) const {
    const auto path = headshotPath(profile);
    writeFile(path, [&](auto& out) { out.write(png.data(), static_cast<std::streamsize>(png.size())); });
    std::vector<fs::path> older;
    std::error_code ignored;
    for (const auto& file : fs::directory_iterator(path.parent_path(), ignored))
        if (isHeadshot(file.path()) && file.path().filename() != path.filename()) older.push_back(file.path());
    for (const auto& file : older) fs::remove(file, ignored);
}

void CharacterLibrary::select(std::string_view id) const {
    if (!validId(id)) throw std::runtime_error("Invalid character preset ID.");
    writeFile(directory_ / "active.txt", [&](auto& out) { out << id << '\n'; });
}

} // namespace waifu
