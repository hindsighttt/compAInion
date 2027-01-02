// Checks characters as files: what travels, what stays, and which files are refused.
//   python tools/run_tests.py character_file
// Everything happens in a temporary folder.
#include "character_file.hpp"
#include "files.hpp"

#define CGLTF_IMPLEMENTATION
#pragma warning(push, 0)
#include <cgltf.h>
#pragma warning(pop)

#include <cstdio>
#include <cstring>

namespace fs = std::filesystem;
using namespace waifu;

namespace {

int failures = 0;
void check(bool good, const std::string& what) {
    if (good) return;
    ++failures;
    std::printf("FAILED: %s\n", what.c_str());
}
// What it says when it refuses, or nothing when it doesn't.
std::string refusal(const auto& work) {
    try {
        work();
    } catch (const std::exception& error) {
        return error.what();
    }
    return {};
}
void write(const fs::path& path, std::string_view text) { std::ofstream(path, std::ios::binary) << text; }
std::string read(const fs::path& path) {
    const auto bytes = readFile(path);
    return {bytes.begin(), bytes.end()};
}
std::size_t filesIn(const fs::path& folder) {
    std::size_t count = 0;
    if (fs::exists(folder)) for (const auto& item : fs::recursive_directory_iterator(folder)) count += item.path().filename() != "active.txt";
    return count;
}

std::string glb(std::string json, std::size_t geometry) {
    while (json.size() % 4) json += ' ';
    const auto number = [](std::size_t value) {
        std::string out;
        for (int i = 0; i < 4; ++i) out += static_cast<char>(value >> (8 * i) & 255);
        return out;
    };
    std::string bytes(geometry, '\0');
    for (std::size_t i = 0; i < geometry; ++i) bytes[i] = static_cast<char>(i * 31 >> 3);
    return "glTF" + number(2) + number(28 + json.size() + geometry) + number(json.size()) + "JSON" + json + number(geometry) + std::string("BIN\0", 4) + bytes;
}
const std::string modelText = glb(R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":3000000}]})", 3000000);
const std::string picture = [] {
    std::string png("\x89PNG\r\n\x1a\n\0\0\0\rIHDR\0\0\2\0\0\0\2\0\x08\6\0\0\0", 29);
    return png + std::string(40, 'x');
}();

CharacterProfile someone(const fs::path& model) {
    CharacterProfile profile;
    profile.model = model;
    profile.clips = {"Idle \"quoted\"", "Think", "Wave"};
    profile.clipIndex = 2;
    profile.clip = "Wave";
    profile.idle = profile.clips[0];
    profile.thinking = "Think";
    profile.rendering.lighting.exposure = 0.75f;
    profile.rendering.style.outlineWidth = 1.7f;
    profile.rendering.vsync = false;
    CharacterVoice voice;
    voice.fishVoiceReference = "0123456789abcdef0123456789abcdef";
    voice.fishSpeed = 1.15;
    voice.transitionMotion = 31;
    voice.volume = 13;
    voice.replyDelayMs = 1234;
    profile.voice = voice;
    CornerPeekSettings card;
    card.size = 512;
    card.corner = 1;
    card.opacity = 0.4f;
    card.peek = {GLFW_KEY_F9, GLFW_MOD_ALT};
    card.listenWithPeek = true;
    profile.cornerPeek = card;
    return profile;
}

void put(std::string& in, std::size_t at, std::string_view what) { in.replace(at, what.size(), what); }

} // namespace

int main() {
    const auto root = fs::temp_directory_path() / ("character-file-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "secret folder");
    const auto model = root / "secret folder" / fs::path(u8"M\u00f6del.GLB");
    write(model, modelText);
    CharacterLibrary mine(root / "mine"), theirs(root / "theirs");
    const std::string personality = "She is calm.\r\n\xe4\xbb\xaa\xe7\x8e\x84 answers briefly.";
    auto original = someone(model);
    original.entry = mine.create(original, "Yixuan", personality);
    mine.saveHeadshot(original, picture);
    const auto file = root / fs::path(u8"Y\u00ed xuan.companion");
    float reached = 0;
    exportCharacter(mine, original.entry.id, file, [&](float now) { reached = now; });
    check(reached == 1, "progress reaches the end");
    check(isCharacterFile(file) && isCharacterFile("A.COMPANION") && !isCharacterFile("a.glb"), "which files are characters");
    const std::string packed = read(file);

    // A model on its own
    check(isModelFile("a.GLB") && isModelFile("a.vrm") && isModelFile("a.gltf") && !isModelFile("a.fbx") && !isModelFile("glb"), "which files are models");
    write(root / "two.vrm", glb(R"({"asset":{"version":"2.0"},"animations":[{"channels":[],"samplers":[]},{"channels":[],"samplers":[]}]})", 8));
    const auto facts = readModelFacts(root / "two.vrm");
    check(facts.animations == 2 && facts.bytes == fs::file_size(root / "two.vrm") && readModelFacts(model).animations == 0, "a model's size and animations");
    write(root / "bad.glb", "not a model");
    check(!refusal([&] { (void)readModelFacts(root / "bad.glb"); }).empty() && !refusal([&] { (void)readModelFacts(root / "gone.glb"); }).empty(), "a file that isn't a model");
    check(nameForModel("C:/x/nova_v2.final.glb") == "Nova v2.final" && nameForModel("__.glb") == "Character" && nameForModel("A##b.glb") == "A  b", "a name from a file's");
    std::u8string longFile;
    while (longFile.size() < 90) longFile += u8"\u7384";
    check(nameForModel(fs::path(longFile + u8".glb")).size() == 78 && validName(nameForModel(fs::path(longFile + u8".glb"))).size() == 78, "a long file name is cut at a whole letter");

    // What travels
    const auto shown = readCharacterFile(file);
    check(shown.profile.entry.name == "Yixuan" && shown.personality == personality && shown.headshot == picture, "she is shown before she is added");
    const auto added = importCharacter(shown, theirs);
    const auto copy = theirs.load(added.id);
    check(added.name == "Yixuan" && copy.clips == original.clips && copy.clip == "Wave" && copy.clipIndex == 2 && copy.idle == original.idle && copy.thinking == "Think", "her animations");
    check(copy.rendering.lighting.exposure == 0.75f && copy.rendering.style.outlineWidth == 1.7f, "her look");
    check(copy.voice && copy.voice->own() == original.voice->own(), "her voice");
    check(copy.cornerPeek && copy.cornerPeek->size == 512 && copy.cornerPeek->corner == 1 && copy.cornerPeek->opacity == 0.4f, "her desktop look");
    check(readPersonality(theirs.personalityPath(added.id)) == personality, "her personality");
    check(read(copy.model) == modelText && copy.model.parent_path() == fs::absolute(root / "theirs" / added.id), "her model moves in with her");
    check(filesIn(root / "theirs") == 5, "nothing else is left"); // Her folder and four files.

    // What stays
    check(copy.voice && copy.voice->volume == 100 && copy.voice->replyDelayMs == 400, "volume and delay stay");
    check(copy.rendering.vsync, "VSync stays");
    check(copy.cornerPeek && copy.cornerPeek->peek == CornerPeekSettings{}.peek && !copy.cornerPeek->listenWithPeek, "shortcuts stay");
    check(packed.find("secret folder") == std::string::npos && packed.find("del.GLB") == std::string::npos, "folders and file names stay");

    // Names that are taken
    check(importCharacter(shown, theirs).name == "Yixuan 2" && importCharacter(shown, theirs).name == "Yixuan 3", "a taken name gets a number");
    std::string longest;
    while (longest.size() < 78) longest += "\xe7\x8e\x84";
    longest += "ab";
    (void)theirs.create(copy, longest, personality);
    const auto cut = theirs.freeName(longest);
    check(cut.size() == 80 && cut.ends_with("\xe7\x8e\x84" " 2") && cut.substr(0, 78) == longest.substr(0, 78), "a long name is cut at a whole letter");
    check(theirs.freeName("yixuan") == "yixuan 4", "small and capital letters are the same name");

    // Refused, with nothing left behind
    const auto bad = root / "bad.companion";
    CharacterLibrary empty(root / "empty");
    const auto refused = [&](const std::string& bytes) {
        write(bad, bytes);
        const auto why = refusal([&] { (void)importCharacter(readCharacterFile(bad), empty); });
        check(filesIn(root / "empty") == 0, "nothing is left after: " + why);
        return why;
    };
    const auto damaged = [&](const std::string& bytes) { return refused(bytes).find("damaged") != std::string::npos; };
    auto changed = packed;
    changed[changed.size() / 2] ^= 1;
    check(damaged(changed), "one changed byte in the model");
    for (const std::size_t size : {std::size_t{0}, std::size_t{21}, std::size_t{500}, packed.size() / 2, packed.size() - 1})
        check(!refused(packed.substr(0, size)).empty(), "cut off at " + std::to_string(size));
    for (std::size_t back = 1; back <= 420; ++back) { // The list at the end, byte by byte: refused or unharmed, never a crash.
        changed = packed;
        changed[changed.size() - back] ^= 0x7f;
        write(bad, changed);
        (void)refusal([&] { (void)readCharacterFile(bad); });
    }
    const auto everywhere = [&](std::string_view from, std::string_view to) {
        auto out = packed;
        for (auto at = out.find(from); at != std::string::npos; at = out.find(from, at + to.size())) put(out, at, to);
        return out;
    };
    for (const char* name : {"../../../x.cfg", "C:\\windows.cfg", "/etc/peek12.cfg", "a\\..\\peek.cfg"})
        check(refused(everywhere("corner-peek.cfg", std::string(name) + std::string(15 - std::strlen(name), 'x'))).find("other folders") != std::string::npos, std::string("a name that leaves the folder: ") + name);
    check(!refused(everywhere("personality.txt", "someoneelse.txt")).empty(), "no personality");
    check(!refused(everywhere("model.glb", "model.exe")).empty(), "no model");
    changed = packed;
    const auto list = changed.find("PK\x01\x02");
    put(changed, list + 10, "\x08");
    check(refused(changed).find("another program") != std::string::npos, "packed again by another program");
    check(!refused("hello").empty() && !refused(modelText).empty(), "not a character file");

    // The same file with other contents, made the way the app makes it
    const auto crafted = [&](const std::string& modelBytes) {
        write(model, modelBytes);
        const auto why = refusal([&] { exportCharacter(mine, original.entry.id, root / "new.companion"); });
        check(!fs::exists(root / "new.companion"), "no file after: " + why);
        write(model, modelText);
        return why;
    };
    for (const char* uri : {"skin.bin", "file:///C:/skin.bin", "\\\\\\\\server\\\\share\\\\skin.bin"})
        check(crafted(glb(std::string(R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":4,"uri":")") + uri + "\"}]}", 4)).find("separate files") != std::string::npos, std::string("a model that points to ") + uri);
    check(crafted(glb(R"({"asset":{"version":"2.0"},"images":[{"uri":"skin.png"}]})", 4)).find("separate files") != std::string::npos, "a model with pictures beside it");
    check(!crafted("not a model").empty(), "a model that isn't one");
    fs::rename(model, root / "away.glb");
    check(!refusal([&] { exportCharacter(mine, original.entry.id, root / "new.companion"); }).empty(), "a model that is gone");
    fs::rename(root / "away.glb", model);

    // The checksum of a small file is changed along with it, as a newer app or a careful stranger would do.
    const auto rewritten = [&](std::string_view from, std::string_view to) {
        auto out = packed;
        const auto at = out.find(from);
        put(out, at, to);
        std::size_t header = out.rfind("PK\x03\x04", at);
        const auto number = [&](std::size_t where) {
            std::uint32_t value = 0;
            for (std::size_t i = 0; i < 4; ++i) value |= static_cast<std::uint32_t>(static_cast<unsigned char>(out[where + i])) << (8 * i);
            return value;
        };
        const std::size_t name = static_cast<unsigned char>(out[header + 26]), size = number(header + 18), start = header + 30 + name;
        std::uint32_t crc = ~0u;
        for (std::size_t i = 0; i < size; ++i) {
            crc ^= static_cast<unsigned char>(out[start + i]);
            for (int bit = 0; bit < 8; ++bit) crc = crc & 1 ? 0xedb88320u ^ (crc >> 1) : crc >> 1;
        }
        crc = ~crc;
        const std::string label = out.substr(header + 30, name);
        const std::string sum{static_cast<char>(crc), static_cast<char>(crc >> 8), static_cast<char>(crc >> 16), static_cast<char>(crc >> 24)};
        put(out, header + 14, sum);
        put(out, out.rfind(label) - 46 + 16, sum);
        return out;
    };
    check(refused(rewritten("compAInion character 1", "compAInion character 2")).find("newer version") != std::string::npos, "a newer format");
    check(!refused(rewritten("\"Yixuan\"", "\"Yi\nuan\"")).empty(), "a name on two lines");
    check(!refused(rewritten("\"Yixuan\"", "\"Yi##an\"")).empty(), "a name the interface can't show");
    check(!refused(rewritten("She is calm", std::string_view("She \0s calm", 11))).empty(), "a personality that isn't text");
    write(bad, rewritten("IHDR\0", "IHDR\1"));
    check(readCharacterFile(bad).headshot.empty(), "a huge picture isn't shown");
    write(bad, rewritten(std::string_view("byteLength\":3000000"), "uri\":\"//evil/share\""));
    check(refusal([&] { (void)importCharacter(readCharacterFile(bad), empty); }).find("separate files") != std::string::npos && filesIn(root / "empty") == 0,
          "a stranger's model that points elsewhere");

    // Stopped halfway
    const auto stopping = [](float now) { if (now > 0.3f) throw std::runtime_error("stopped"); };
    check(refusal([&] { (void)importCharacter(shown, empty, stopping); }) == "stopped" && filesIn(root / "empty") == 0, "a stopped import leaves nothing");
    write(root / "kept.companion", "older");
    check(refusal([&] { exportCharacter(mine, original.entry.id, root / "kept.companion", stopping); }) == "stopped" && read(root / "kept.companion") == "older", "a stopped export keeps the older file");
    std::size_t loose = 0;
    for (const auto& item : fs::directory_iterator(root)) loose += utf8(item.path().filename()).find(".tmp-") != std::string::npos;
    check(loose == 0, "no half files");

    theirs.discard(added.id);
    check(!fs::exists(root / "theirs" / added.id) && fs::exists(model), "a discarded character is gone, and nothing else");

    if (!failures) std::printf("Character files work\n");
    fs::remove_all(root);
    return failures != 0;
}
