#pragma once

#include "shortcut.hpp"

#include <utility>

namespace waifu {

// Pasting the words sends this, so reserving it would swallow them.
inline constexpr Shortcut pasteShortcut{GLFW_KEY_V, GLFW_MOD_CONTROL};

// None, a lone modifier, a key nothing is typed with, or a combination with Ctrl or Alt.
inline bool validDictationShortcut(Shortcut shortcut) {
    const int key = shortcut.key;
    return validShortcut(shortcut, true) && shortcut != pasteShortcut &&
           (key == GLFW_KEY_UNKNOWN || modifierForKey(key) || (key >= GLFW_KEY_F1 && key <= GLFW_KEY_F24) ||
            key == GLFW_KEY_INSERT || key == GLFW_KEY_PAUSE || key == GLFW_KEY_SCROLL_LOCK ||
            (shortcut.modifiers & (GLFW_MOD_CONTROL | GLFW_MOD_ALT)) != 0);
}

enum class DictationEvent { None, Start, Stop, Cancel };

// Turns the state of the shortcut into the start and end of recordings. A new one ignores a key already held.
class DictationTrigger {
public:
    // toggle: false Hold, true Toggle. otherKey: a key that is not part of the shortcut is down.
    DictationEvent update(bool down, bool otherKey, bool modifierOnly, bool toggle, double now) {
        const bool pressed = down && !wasDown_;
        const bool released = !down && wasDown_;
        wasDown_ = down;
        if (!down && !otherKey) latched_ = false;
        if (modifierOnly && otherKey) {
            // The modifier belongs to another shortcut, such as Right Ctrl+C. Wait until everything is up again.
            latched_ = true;
            stopping_ = false;
            if (!std::exchange(starting_, false)) return DictationEvent::None;
            recording_ = false;
            return DictationEvent::Cancel;
        }
        if (latched_) return DictationEvent::None;
        if (!recording_) {
            if (!pressed) return DictationEvent::None;
            recording_ = starting_ = true;
            startedAt_ = now;
            return DictationEvent::Start;
        }
        if (!toggle) {
            if (down) return DictationEvent::None;
            recording_ = starting_ = false;
            return now - startedAt_ < 0.3 ? DictationEvent::Cancel : DictationEvent::Stop;
        }
        if (released) starting_ = false;
        if (modifierOnly) {
            // Only the release shows that the modifier was pressed alone.
            if (pressed) stopping_ = true;
            if (!released || !stopping_) return DictationEvent::None;
        } else if (!pressed) {
            return DictationEvent::None;
        }
        recording_ = stopping_ = false;
        return DictationEvent::Stop;
    }
    [[nodiscard]] bool recording() const { return recording_; }
    // A lone modifier is down that will stop a toggled recording if it is released alone.
    [[nodiscard]] bool stopping() const { return stopping_; }

private:
    bool wasDown_ = true;
    bool recording_ = false;
    bool starting_ = false; // The press that started the recording is still held.
    bool stopping_ = false; // A lone modifier is down to end a toggled recording.
    bool latched_ = false;  // Another key joined the modifier.
    double startedAt_ = 0.0;
};

} // namespace waifu
