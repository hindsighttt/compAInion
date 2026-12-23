// Reads and writes desktop.cfg and each character's own desktop look.

#include "desktop_overlay.hpp"
#include "files.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>

namespace waifu {
namespace {

bool readAppearance(std::istream& in, CornerPeekSettings& value) {
    if (!(in >> value.size >> value.opacity >> value.feather) ||
        !std::isfinite(value.opacity) || !std::isfinite(value.feather)) return false;
    for (auto* color : {&value.centerColor, &value.edgeColor}) {
        for (auto& channel : *color) {
            if (!(in >> channel) || !std::isfinite(channel)) return false;
            channel = std::clamp(channel, 0.0f, 1.0f);
        }
    }
    value.corner = std::clamp(value.corner, 0, 3);
    value.size = std::clamp(value.size, 260, 640);
    value.opacity = std::clamp(value.opacity, 0.0f, 1.0f);
    value.feather = std::clamp(value.feather, 0.2f, 1.0f);
    return true;
}

bool readShortcut(std::istream& in, Shortcut& binding) {
    Shortcut candidate;
    if (!(in >> candidate.key >> candidate.modifiers) || !validShortcut(candidate)) return false;
    binding = candidate;
    return true;
}

void readPeekOptions(std::istream& in, CornerPeekSettings& value) {
    int activation{}, listen{};
    if (in >> activation && activation >= static_cast<int>(PeekActivation::ToggleShortcut) &&
        activation <= static_cast<int>(PeekActivation::HoldShortcut))
        value.activation = static_cast<PeekActivation>(activation);
    if (in >> listen) value.listenWithPeek = listen == 1;
    const auto readFloat = [&](float& field, float low, float high) {
        float setting{};
        if (in >> setting && std::isfinite(setting)) field = std::clamp(setting, low, high);
    };
    readFloat(value.gradientSize, 0.25f, 1.65f);
    readFloat(value.portraitZoom, 0.60f, 1.65f);
    readFloat(value.portraitHeight, -0.32f, 0.32f);
    readFloat(value.portraitBottomFade, 0.0f, 0.50f);
    auto& bubble = value.thoughtBubble;
    int enabled{}, tail{};
    if (!(in >> enabled >> tail)) return;
    bubble.enabled = enabled == 1;
    bubble.tail = tail == 1;
    const auto readInt = [&](int& field, int low, int high) {
        int setting{};
        if (in >> setting) field = std::clamp(setting, low, high);
    };
    readInt(bubble.widthPercent, 45, 100);
    readInt(bubble.textSize, 12, 32);
    readInt(bubble.padding, 4, 24);
    readInt(bubble.rounding, 0, 40);
    readInt(bubble.gap, 0, 45);
    readInt(bubble.borderWidth, 0, 5);
    readInt(bubble.typeface, 0, ThoughtBubbleSettings::interTypeface);
    readFloat(bubble.opacity, 0.15f, 1.0f);
    for (auto* color : {&bubble.background, &bubble.text, &bubble.border})
        for (auto& channel : *color) readFloat(channel, 0.0f, 1.0f);
    int microphoneStyle{};
    if (!(in >> microphoneStyle)) return;
    bubble.microphoneStyle = microphoneStyle == 1;
    readInt(bubble.offsetX, -ThoughtBubbleSettings::maxOffsetX, ThoughtBubbleSettings::maxOffsetX);
    readInt(bubble.offsetY, -ThoughtBubbleSettings::maxLower, ThoughtBubbleSettings::maxRaise);
    // Appended after the bubble spot so older files simply stop early and keep the defaults.
    readFloat(value.gradientAlphaFalloff, 0.25f, 4.0f);
    readFloat(value.gradientColorFalloff, 0.25f, 4.0f);
    // Card mode comes last, so files from before it simply stop here and keep the defaults.
    auto& card = value.card;
    int cardEnabled{}, cardPeek{};
    if (!(in >> cardEnabled >> cardPeek)) return;
    card.enabled = cardEnabled == 1;
    card.peek = cardPeek == 1;
    readInt(card.size, CardSettings::minSize, CardSettings::maxSize);
    readInt(card.rounding, 0, 120);
    readInt(card.padding, 0, 24);
    int graphite{}, shadow{}, outline{};
    if (!(in >> graphite >> shadow >> outline)) return;
    card.graphite = graphite == 1;
    card.shadow = shadow == 1;
    card.innerOutline = outline == 1;
    readInt(card.borderWidth, 0, 5);
    readFloat(card.opacity, 0.15f, 1.0f);
    readFloat(card.backdropOpacity, 0.0f, 1.0f);
    for (auto* color : {&card.frame, &card.border, &card.backdrop})
        for (auto& channel : *color) readFloat(channel, 0.0f, 1.0f);
}

void writeAppearance(std::ostream& out, const CornerPeekSettings& value) {
    out << value.size << '\n' << value.opacity << ' ' << value.feather << '\n';
    for (const auto& color : {value.centerColor, value.edgeColor})
        out << color[0] << ' ' << color[1] << ' ' << color[2] << '\n';
}

void writeShortcut(std::ostream& out, Shortcut binding) {
    out << binding.key << ' ' << binding.modifiers << '\n';
}

void writePeekOptions(std::ostream& out, const CornerPeekSettings& value) {
    out << static_cast<int>(value.activation) << ' ' << value.listenWithPeek << '\n'
        << value.gradientSize << ' ' << value.portraitZoom << ' ' << value.portraitHeight << ' '
        << value.portraitBottomFade << '\n';
    const auto& bubble = value.thoughtBubble;
    out << bubble.enabled << ' ' << bubble.tail << ' ' << bubble.widthPercent << ' ' << bubble.textSize
        << ' ' << bubble.padding << ' ' << bubble.rounding << ' ' << bubble.gap << ' ' << bubble.borderWidth
        << ' ' << bubble.typeface << ' ' << bubble.opacity << '\n';
    for (const auto& color : {bubble.background, bubble.text, bubble.border})
        out << color[0] << ' ' << color[1] << ' ' << color[2] << '\n';
    out << bubble.microphoneStyle << '\n' << bubble.offsetX << ' ' << bubble.offsetY << '\n'
        << value.gradientAlphaFalloff << ' ' << value.gradientColorFalloff << '\n';
    const auto& card = value.card;
    out << card.enabled << ' ' << card.peek << ' ' << card.size << ' ' << card.rounding << ' ' << card.padding << ' '
        << card.graphite << ' ' << card.shadow << ' ' << card.innerOutline << ' ' << card.borderWidth << ' '
        << card.opacity << ' ' << card.backdropOpacity << '\n';
    for (const auto& color : {card.frame, card.border, card.backdrop})
        out << color[0] << ' ' << color[1] << ' ' << color[2] << '\n';
}

void writeDesktopFile(const std::filesystem::path& path, const auto& write) {
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
    try {
        replaceFile(path, "Could not save desktop settings", [&](auto& out) {
            out.imbue(std::locale::classic());
            out << std::setprecision(std::numeric_limits<float>::max_digits10);
            write(out);
        });
    } catch (const std::filesystem::filesystem_error& error) {
        throw std::runtime_error("Could not replace the desktop settings file (Windows error " +
                                 std::to_string(error.code().value()) + ")");
    }
}

} // namespace

DesktopPresentation DesktopPresentation::load(const std::filesystem::path& path) {
    std::ifstream in(path);
    in.imbue(std::locale::classic());
    DesktopPresentation value;
    std::string version;
    int functionKey{};
    if (!(in >> version >> value.cornerPeek >> value.corner) ||
        (version != "desktop-v1" && version != "desktop-v2")) return {};
    if (version == "desktop-v1" && !(in >> functionKey)) return {};
    if (!readAppearance(in, value)) return {};
    if (version == "desktop-v1") {
        value.peek.key = GLFW_KEY_F1 + std::clamp(functionKey, 6, 12) - 1;
    } else {
        readShortcut(in, value.peek);
        readShortcut(in, value.openStudio);
        for (auto& binding : value.studio) readShortcut(in, binding);
        readPeekOptions(in, value);
    }
    if (value.card.enabled) value.cornerPeek = false; // One portrait style at a time.
    return value;
}

void DesktopPresentation::save(const std::filesystem::path& path) const {
    writeDesktopFile(path, [&](auto& out) {
        out << "desktop-v2 " << cornerPeek << ' ' << corner << ' ';
        writeAppearance(out, *this);
        writeShortcut(out, peek);
        writeShortcut(out, openStudio);
        for (const auto& binding : studio) writeShortcut(out, binding);
        writePeekOptions(out, *this);
    });
}

std::optional<CornerPeekSettings> CornerPeekSettings::load(const std::filesystem::path& path) {
    std::ifstream in(path);
    in.imbue(std::locale::classic());
    CornerPeekSettings value;
    std::string version;
    if (!(in >> version >> value.cornerPeek >> value.corner) || version != "corner-peek-v1" ||
        !readAppearance(in, value) || !readShortcut(in, value.peek)) return std::nullopt;
    readPeekOptions(in, value);
    if (value.card.enabled) value.cornerPeek = false;
    return value;
}

void CornerPeekSettings::save(const std::filesystem::path& path) const {
    writeDesktopFile(path, [&](auto& out) {
        out << "corner-peek-v1 " << cornerPeek << ' ' << corner << ' ';
        writeAppearance(out, *this);
        writeShortcut(out, peek);
        writePeekOptions(out, *this);
    });
}

} // namespace waifu
