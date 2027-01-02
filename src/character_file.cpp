#include "character_file.hpp"
#include "files.hpp"

#pragma warning(push, 0)
#include <cgltf.h>
#pragma warning(pop)

#include <algorithm>
#include <array>
#include <cstring>
#include <locale>
#include <memory>
#include <sstream>

namespace waifu {
namespace fs = std::filesystem;
namespace {

constexpr std::string_view formatLine = "compAInion character ";
constexpr int formatVersion = 1;
constexpr std::uint64_t modelLimit = 2ull << 30, textLimit = 4 << 20, pictureLimit = 8 << 20;

// ----- Zip -----------------------------------------------------------------------------------------
std::uint32_t crc32(std::uint32_t crc, const char* data, std::size_t size) {
    static const auto table = [] {
        std::array<std::array<std::uint32_t, 256>, 8> made{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t value = i;
            for (int bit = 0; bit < 8; ++bit) value = value & 1 ? 0xedb88320u ^ (value >> 1) : value >> 1;
            made[0][i] = value;
        }
        for (std::size_t i = 0; i < 256; ++i)
            for (std::size_t k = 1; k < 8; ++k) made[k][i] = (made[k - 1][i] >> 8) ^ made[0][made[k - 1][i] & 255];
        return made;
    }();
    const auto* bytes = reinterpret_cast<const unsigned char*>(data);
    crc = ~crc;
    for (; size >= 8; size -= 8, bytes += 8) { // Eight bytes at a time, since models are large.
        const std::uint32_t low = crc ^ (bytes[0] | bytes[1] << 8 | bytes[2] << 16 | static_cast<std::uint32_t>(bytes[3]) << 24);
        crc = table[7][low & 255] ^ table[6][low >> 8 & 255] ^ table[5][low >> 16 & 255] ^ table[4][low >> 24] ^
              table[3][bytes[4]] ^ table[2][bytes[5]] ^ table[1][bytes[6]] ^ table[0][bytes[7]];
    }
    while (size--) crc = table[0][(crc ^ *bytes++) & 255] ^ (crc >> 8);
    return ~crc;
}

struct Stored {
    std::string name;
    std::uint32_t crc = 0, size = 0, at = 0; // at: its header in the file.
};

void put(std::string& to, std::uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) to += static_cast<char>(value >> (8 * i) & 255);
}
std::uint32_t get(const std::string& from, std::size_t at, int bytes) {
    std::uint32_t value = 0;
    for (int i = 0; i < bytes; ++i) value |= static_cast<std::uint32_t>(static_cast<unsigned char>(from.at(at + static_cast<std::size_t>(i)))) << (8 * i);
    return value;
}
// The part a file's own header and the list at the end have in common.
std::string details(const Stored& file) {
    std::string out;
    put(out, 20, 2);     // Zip 2.0
    put(out, 0x800, 2);  // Names in UTF-8
    put(out, 0, 2);      // Stored
    put(out, 0, 2);
    put(out, 0x21, 2);   // 1 January 1980, so the file doesn't tell when it was made.
    put(out, file.crc, 4);
    put(out, file.size, 4);
    put(out, file.size, 4);
    put(out, static_cast<std::uint32_t>(file.name.size()), 2);
    put(out, 0, 2);
    return out;
}

class ZipWriter {
public:
    explicit ZipWriter(std::ostream& out) : out_(out) {}
    // read fills the buffer and returns how much it got, and 0 at the end.
    void add(const std::string& name, const std::function<std::size_t(char*, std::size_t)>& read) {
        Stored file{name, 0, 0, static_cast<std::uint32_t>(out_.tellp())};
        const auto header = [&] {
            std::string text;
            put(text, 0x04034b50, 4);
            write(text + details(file) + name);
        };
        header();
        std::vector<char> buffer(1 << 20);
        while (const std::size_t got = read(buffer.data(), buffer.size())) {
            if (file.size + std::uint64_t{got} > modelLimit) throw std::runtime_error("Her model is too large for a character file.");
            file.crc = crc32(file.crc, buffer.data(), got);
            file.size += static_cast<std::uint32_t>(got);
            out_.write(buffer.data(), static_cast<std::streamsize>(got));
            if (!out_) throw std::runtime_error("Could not write the character file. Is the disk full?");
        }
        const auto end = out_.tellp();
        out_.seekp(file.at);
        header(); // Now with its size and checksum.
        out_.seekp(end);
        files_.push_back(std::move(file));
    }
    void add(const std::string& name, std::string_view text) {
        add(name, [text](char* to, std::size_t size) mutable {
            const auto got = text.copy(to, size);
            text.remove_prefix(got);
            return got;
        });
    }
    void finish() {
        const auto start = static_cast<std::uint32_t>(out_.tellp());
        std::string list;
        for (const auto& file : files_) {
            put(list, 0x02014b50, 4);
            put(list, 20, 2);
            list += details(file);
            put(list, 0, 2); // No comment
            put(list, 0, 4); // First disk, no attributes
            put(list, 0, 4);
            put(list, file.at, 4);
            list += file.name;
        }
        const auto size = static_cast<std::uint32_t>(list.size());
        put(list, 0x06054b50, 4);
        put(list, 0, 4);
        put(list, static_cast<std::uint32_t>(files_.size()), 2);
        put(list, static_cast<std::uint32_t>(files_.size()), 2);
        put(list, size, 4);
        put(list, start, 4);
        put(list, 0, 2);
        write(list);
    }

private:
    void write(const std::string& text) { out_.write(text.data(), static_cast<std::streamsize>(text.size())); }
    std::ostream& out_;
    std::vector<Stored> files_;
};

[[noreturn]] void damaged() { throw std::runtime_error("This character file is damaged or incomplete. Ask for it again."); }

class ZipReader {
public:
    explicit ZipReader(const fs::path& path) : in_(path, std::ios::binary) {
        if (!in_) throw std::runtime_error("Could not open the character file.");
        in_.seekg(0, std::ios::end);
        size_ = static_cast<std::uint64_t>(in_.tellg());
        const std::uint64_t reach = std::min<std::uint64_t>(size_, 22 + 65535);
        const std::string tail = bytes(size_ - reach, reach);
        const auto end = tail.rfind("PK\x05\x06");
        if (end == std::string::npos || tail.size() - end < 22) damaged();
        const std::uint32_t count = get(tail, end + 10, 2), length = get(tail, end + 12, 4), start = get(tail, end + 16, 4);
        if (count > 64 || length > 65536) damaged();
        const std::string list = bytes(start, length);
        for (std::size_t at = 0, i = 0; i < count; ++i) {
            if (list.size() - at < 46 || get(list, at, 4) != 0x02014b50) damaged();
            const std::uint32_t flags = get(list, at + 8, 2), method = get(list, at + 10, 2);
            const std::size_t name = get(list, at + 28, 2), rest = get(list, at + 30, 2) + std::size_t{get(list, at + 32, 2)};
            if (list.size() - at < 46 + name + rest) damaged();
            Stored file{list.substr(at + 46, name), get(list, at + 16, 4), get(list, at + 24, 4), get(list, at + 42, 4)};
            const bool folder = file.name.empty() || file.name.find_first_of(std::string_view("/\\:\0", 4)) != std::string::npos || file.name.find("..") != std::string::npos;
            if (folder) throw std::runtime_error("This character file isn't safe to open: it reaches into other folders.");
            if (flags & 1 || method != 0 || get(list, at + 20, 4) != file.size)
                throw std::runtime_error("This character file was packed again by another program. Ask for the original one.");
            if (find(file.name)) damaged();
            files_.push_back(std::move(file));
            at += 46 + name + rest;
        }
    }
    [[nodiscard]] const std::vector<Stored>& files() const { return files_; }
    [[nodiscard]] const Stored* find(std::string_view name) const {
        const auto it = std::ranges::find(files_, name, &Stored::name);
        return it == files_.end() ? nullptr : &*it;
    }
    // Where its contents start. Everything is there.
    [[nodiscard]] std::uint64_t contents(const Stored& file) {
        const std::string header = bytes(file.at, 30);
        if (get(header, 0, 4) != 0x04034b50) damaged();
        const std::uint64_t at = std::uint64_t{file.at} + 30 + get(header, 26, 2) + get(header, 28, 2);
        if (at + file.size > size_) damaged();
        return at;
    }
    void read(const Stored& file, const std::function<void(const char*, std::size_t)>& take) {
        const auto at = contents(file);
        std::vector<char> buffer(1 << 20);
        std::uint32_t crc = 0;
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(at));
        for (std::uint64_t left = file.size; left;) {
            const auto part = static_cast<std::size_t>(std::min<std::uint64_t>(left, buffer.size()));
            if (!in_.read(buffer.data(), static_cast<std::streamsize>(part))) damaged();
            crc = crc32(crc, buffer.data(), part);
            take(buffer.data(), part);
            left -= part;
        }
        if (crc != file.crc) damaged();
    }
    [[nodiscard]] std::optional<std::string> text(std::string_view name, std::uint64_t limit) {
        const auto* file = find(name);
        if (!file) return std::nullopt;
        if (file->size > limit) damaged();
        std::string out;
        read(*file, [&](const char* data, std::size_t size) { out.append(data, size); });
        return out;
    }

private:
    std::string bytes(std::uint64_t at, std::uint64_t count) {
        if (at > size_ || count > size_ - at) damaged();
        std::string out(static_cast<std::size_t>(count), '\0');
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(at));
        if (count && !in_.read(out.data(), static_cast<std::streamsize>(count))) damaged();
        return out;
    }
    std::ifstream in_;
    std::uint64_t size_ = 0;
    std::vector<Stored> files_;
};

// ----- What goes in --------------------------------------------------------------------------------
// A file that only exists while something is written or read.
struct Temporary {
    fs::path path;
    explicit Temporary(const fs::path& folder, std::string_view extension) {
        static std::atomic<unsigned> count{};
        path = folder / ("character-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                         std::to_string(count++) + std::string(extension));
    }
    ~Temporary() {
        std::error_code ignored;
        fs::remove(path, ignored);
    }
    Temporary(const Temporary&) = delete;
    Temporary& operator=(const Temporary&) = delete;
};

using ModelData = std::unique_ptr<cgltf_data, decltype(&cgltf_free)>;
ModelData describeModel(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Could not open her model, " + utf8(path.filename()) + ".");
    std::string head(20, '\0');
    in.read(head.data(), 20);
    std::uint64_t length = fs::file_size(path);
    if (in.gcount() == 20 && head.starts_with("glTF")) { // Only the description, not the geometry behind it.
        if (get(head, 12, 4) > length - 20) throw std::runtime_error("Her model is damaged.");
        length = get(head, 12, 4);
    } else {
        in.clear();
        in.seekg(0);
    }
    if (length > modelLimit) throw std::runtime_error("Her model is too large for a character file.");
    std::string json(static_cast<std::size_t>(length), '\0');
    if (!in.read(json.data(), static_cast<std::streamsize>(length))) throw std::runtime_error("Could not read her model.");
    cgltf_options options{};
    options.type = cgltf_file_type_gltf;
    cgltf_data* parsed = nullptr;
    if (cgltf_parse(&options, json.data(), json.size(), &parsed) != cgltf_result_success) throw std::runtime_error("Her model is damaged, or isn't a GLB, glTF or VRM model.");
    return {parsed, cgltf_free};
}

// A model can name files anywhere, even on other computers. Only one that has everything in itself can travel.
void checkModel(const fs::path& path) {
    const auto data = describeModel(path);
    const auto outside = [](const char* uri) { return uri && std::strncmp(uri, "data:", 5) != 0; };
    bool separate = false;
    for (std::size_t i = 0; i < data->buffers_count; ++i) separate |= outside(data->buffers[i].uri);
    for (std::size_t i = 0; i < data->images_count; ++i) separate |= outside(data->images[i].uri);
    if (separate) throw std::runtime_error("Her model keeps parts in separate files. Save it as a GLB, which has everything in one file, and use that.");
}

// The same on every computer: what the person set for all characters goes back to how it was.
CharacterProfile portable(CharacterProfile profile) {
    if (profile.voice) {
        CharacterVoice voice;
        voice.own() = profile.voice->own();
        voice.fishSpeed = std::clamp(voice.fishSpeed, 0.5, 2.0);
        profile.voice = voice;
    }
    profile.rendering.vsync = RenderSettings{}.vsync;
#if defined(_WIN32) || defined(__APPLE__)
    if (profile.cornerPeek) {
        const CornerPeekSettings standard;
        profile.cornerPeek->peek = standard.peek;
        profile.cornerPeek->activation = standard.activation;
        profile.cornerPeek->listenWithPeek = standard.listenWithPeek;
    }
#endif
    return profile;
}

std::string modelExtension(const fs::path& model) {
    const auto extension = lower(utf8(model.extension()));
    return extension == ".gltf" || extension == ".vrm" ? extension : ".glb";
}

// Drawn before anyone agreed to anything, so only a picture like the ones the app makes.
bool plausiblePicture(const std::string& png) {
    if (png.size() < 33 || !png.starts_with("\x89PNG\r\n\x1a\n") || png.compare(12, 4, "IHDR") != 0) return false;
    const auto side = [&](std::size_t at) {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < 4; ++i) value = value << 8 | static_cast<unsigned char>(png[at + i]);
        return value;
    };
    return side(16) >= 1 && side(16) <= 2048 && side(20) >= 1 && side(20) <= 2048;
}

} // namespace

bool isCharacterFile(const fs::path& file) { return lower(utf8(file.extension())) == characterFileExtension; }

bool isModelFile(const fs::path& file) {
    const auto extension = lower(utf8(file.extension()));
    return extension == ".glb" || extension == ".gltf" || extension == ".vrm";
}

ModelFacts readModelFacts(const fs::path& file) {
    const auto data = describeModel(file);
    return {fs::file_size(file), data->animations_count};
}

std::string nameForModel(const fs::path& file) {
    std::string name = utf8(file.stem());
    std::ranges::replace_if(name, [](unsigned char c) { return c < ' ' || c == '_' || c == '-' || c == '#'; }, ' ');
    name = trimmed(name);
    if (name.size() > 80) { // As long as a name can be, in whole letters.
        std::size_t length = 80;
        while (length && (static_cast<unsigned char>(name[length]) & 0xc0) == 0x80) --length;
        name = trimmed(name.substr(0, length));
    }
    if (name.empty()) return "Character";
    if (name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
    return name;
}

void exportCharacter(const CharacterLibrary& library, std::string_view id, const fs::path& target, const FileProgress& progress) {
    const auto saved = library.load(id);
    const auto personality = readPersonality(library.personalityPath(id));
    checkModel(saved.model);
    auto profile = portable(saved);
    const std::string model = "model" + modelExtension(saved.model);
    profile.model = model;
    std::ostringstream settings;
    settings.imbue(std::locale::classic());
    writeProfile(settings, profile);
    std::string card;
#if defined(_WIN32) || defined(__APPLE__)
    if (profile.cornerPeek) {
        const Temporary file(fs::temp_directory_path(), ".cfg");
        profile.cornerPeek->save(file.path);
        const auto bytes = readFile(file.path);
        card.assign(bytes.begin(), bytes.end());
    }
#endif
    std::vector<char> picture;
    for (const auto& entry : library.entries())
        if (entry.id == id && !entry.headshot.empty()) picture = readFile(entry.headshot);

    std::ifstream in(saved.model, std::ios::binary);
    if (!in) throw std::runtime_error("Could not open her model.");
    const auto size = std::max<std::uint64_t>(1, fs::file_size(saved.model));
    replaceFile(target, "Could not write the character file. Is the disk full?", [&](std::ostream& out) {
        ZipWriter zip(out);
        zip.add("companion.txt", std::string(formatLine) + std::to_string(formatVersion) + "\nDrop this file on compAInion to add " + profile.entry.name + ".\n");
        zip.add("profile.cfg", settings.str());
        zip.add("personality.txt", personality.value_or(""));
        if (!card.empty()) zip.add("corner-peek.cfg", card);
        if (!picture.empty() && picture.size() <= pictureLimit) zip.add("headshot.png", std::string_view(picture.data(), picture.size()));
        std::uint64_t done = 0;
        zip.add(model, [&](char* to, std::size_t room) {
            in.read(to, static_cast<std::streamsize>(room));
            if (in.bad()) throw std::runtime_error("Could not read her model.");
            const auto got = static_cast<std::size_t>(in.gcount());
            done += got;
            if (progress) progress(std::min(1.0f, static_cast<float>(done) / static_cast<float>(size)));
            return got;
        });
        if (done != size) throw std::runtime_error("Her model changed while it was being copied. Try again.");
        zip.finish();
    }, std::ios::binary);
}

CharacterFile readCharacterFile(const fs::path& file) {
    ZipReader zip(file);
    const auto about = zip.text("companion.txt", textLimit);
    if (!about || !about->starts_with(formatLine)) throw std::runtime_error("This isn't a compAInion character file.");
    const int version = std::atoi(about->c_str() + formatLine.size());
    if (version > formatVersion) throw std::runtime_error("This character file was made with a newer version of compAInion. Update the app and try again.");
    if (version < 1) damaged();
    const auto settings = zip.text("profile.cfg", textLimit);
    const auto personality = zip.text("personality.txt", personalityByteLimit);
    if (!settings || !personality) damaged();
    CharacterFile character;
    character.file = file;
    std::istringstream in(*settings);
    character.profile = readProfile(in, {});
    character.profile.entry.name = validName(character.profile.entry.name);
    character.personality = *personality;
    validatePersonality(character.personality);
    if (const auto card = zip.text("corner-peek.cfg", textLimit)) {
#if defined(_WIN32) || defined(__APPLE__)
        const Temporary copy(fs::temp_directory_path(), ".cfg");
        replaceFile(copy.path, "Could not read her desktop look.", [&](std::ostream& out) { out << *card; }, std::ios::binary);
        character.profile.cornerPeek = CornerPeekSettings::load(copy.path);
#endif
    }
    character.profile = portable(std::move(character.profile));
    character.profile.model.clear();
    for (const char* name : {"model.glb", "model.vrm", "model.gltf"})
        if (const auto* model = zip.find(name)) {
            if (model->size > modelLimit) damaged();
            (void)zip.contents(*model);
            character.profile.model = name;
            break;
        }
    if (character.profile.model.empty()) damaged();
    if (auto picture = zip.text("headshot.png", pictureLimit); picture && plausiblePicture(*picture)) character.headshot = std::move(*picture);
    return character;
}

CharacterEntry importCharacter(const CharacterFile& character, CharacterLibrary library, const FileProgress& progress) {
    ZipReader zip(character.file);
    const auto* model = zip.find(utf8(character.profile.model));
    if (!model) damaged();
    fs::create_directories(library.directory());
    // Beside the characters, so it only has to move once everything is there.
    const Temporary copy(library.directory(), utf8(character.profile.model.extension()));
    {
        std::ofstream out(copy.path, std::ios::binary);
        std::uint64_t done = 0;
        zip.read(*model, [&](const char* data, std::size_t size) {
            if (!out.write(data, static_cast<std::streamsize>(size))) throw std::runtime_error("Could not copy her model. Is the disk full?");
            done += size;
            if (progress) progress(static_cast<float>(done) / static_cast<float>(model->size));
        });
        out.close();
        if (!out) throw std::runtime_error("Could not copy her model. Is the disk full?");
    }
    checkModel(copy.path);
    return library.create(character.profile, library.freeName(character.profile.entry.name), character.personality, copy.path);
}

} // namespace waifu
