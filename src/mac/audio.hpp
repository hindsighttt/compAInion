#pragma once

// The parts of Core Audio that several files need.

#include <string>

namespace waifu::mac {

// Core Audio's lasting name for the output device macOS plays to. Empty when there is none.
[[nodiscard]] std::string defaultOutput();

// Whether the user lets compAInion record what other apps play (Privacy & Security, Screen & System Audio Recording).
enum class AudioCapture { Allowed, Refused, NotAsked, Unknown };
[[nodiscard]] AudioCapture audioCapture();

} // namespace waifu::mac
