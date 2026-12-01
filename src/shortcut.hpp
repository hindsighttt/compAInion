#pragma once

#include <GLFW/glfw3.h>

#include <array>
#include <string>

namespace waifu {

inline constexpr int shortcutModifiers = GLFW_MOD_CONTROL | GLFW_MOD_SHIFT | GLFW_MOD_ALT;
inline constexpr int legacyVoiceModifiers = -1;

struct Shortcut {
    int key = GLFW_KEY_UNKNOWN;
    int modifiers = 0;
    bool operator==(const Shortcut&) const = default;
};

inline constexpr int modifierForKey(int key) {
    switch (key) {
    case GLFW_KEY_LEFT_CONTROL: case GLFW_KEY_RIGHT_CONTROL: return GLFW_MOD_CONTROL;
    case GLFW_KEY_LEFT_SHIFT: case GLFW_KEY_RIGHT_SHIFT: return GLFW_MOD_SHIFT;
    case GLFW_KEY_LEFT_ALT: case GLFW_KEY_RIGHT_ALT: return GLFW_MOD_ALT;
    default: return 0;
    }
}

inline std::string shortcutKeyName(int key) {
    if ((key >= GLFW_KEY_A && key <= GLFW_KEY_Z) || (key >= GLFW_KEY_0 && key <= GLFW_KEY_9))
        return std::string(1, static_cast<char>(key));
    if (key >= GLFW_KEY_F1 && key <= GLFW_KEY_F24) return "F" + std::to_string(key - GLFW_KEY_F1 + 1);
    if (key >= GLFW_KEY_KP_0 && key <= GLFW_KEY_KP_9) return "Numpad " + std::to_string(key - GLFW_KEY_KP_0);
    switch (key) {
    case GLFW_KEY_UNKNOWN: return "None";
    case GLFW_KEY_LEFT_CONTROL: return "Left Ctrl";
    case GLFW_KEY_RIGHT_CONTROL: return "Right Ctrl";
    case GLFW_KEY_LEFT_SHIFT: return "Left Shift";
    case GLFW_KEY_RIGHT_SHIFT: return "Right Shift";
    case GLFW_KEY_LEFT_ALT: return "Left Alt";
    case GLFW_KEY_RIGHT_ALT: return "Right Alt";
    case GLFW_KEY_SPACE: return "Space";
    case GLFW_KEY_ESCAPE: return "Esc";
    case GLFW_KEY_ENTER: return "Enter";
    case GLFW_KEY_TAB: return "Tab";
    case GLFW_KEY_BACKSPACE: return "Backspace";
    case GLFW_KEY_INSERT: return "Insert";
    case GLFW_KEY_DELETE: return "Delete";
    case GLFW_KEY_LEFT: return "Left Arrow";
    case GLFW_KEY_RIGHT: return "Right Arrow";
    case GLFW_KEY_UP: return "Up Arrow";
    case GLFW_KEY_DOWN: return "Down Arrow";
    case GLFW_KEY_PAGE_UP: return "Page Up";
    case GLFW_KEY_PAGE_DOWN: return "Page Down";
    case GLFW_KEY_HOME: return "Home";
    case GLFW_KEY_END: return "End";
    case GLFW_KEY_CAPS_LOCK: return "Caps Lock";
    case GLFW_KEY_SCROLL_LOCK: return "Scroll Lock";
    case GLFW_KEY_NUM_LOCK: return "Num Lock";
    case GLFW_KEY_PRINT_SCREEN: return "Print Screen";
    case GLFW_KEY_PAUSE: return "Pause";
    case GLFW_KEY_APOSTROPHE: return "'";
    case GLFW_KEY_COMMA: return ",";
    case GLFW_KEY_MINUS: return "-";
    case GLFW_KEY_PERIOD: return ".";
    case GLFW_KEY_SLASH: return "/";
    case GLFW_KEY_SEMICOLON: return ";";
    case GLFW_KEY_EQUAL: return "=";
    case GLFW_KEY_LEFT_BRACKET: return "[";
    case GLFW_KEY_BACKSLASH: return "\\";
    case GLFW_KEY_RIGHT_BRACKET: return "]";
    case GLFW_KEY_GRAVE_ACCENT: return "`";
    case GLFW_KEY_WORLD_2: return "ISO extra key";
    case GLFW_KEY_KP_DECIMAL: return "Numpad Decimal";
    case GLFW_KEY_KP_DIVIDE: return "Numpad Divide";
    case GLFW_KEY_KP_MULTIPLY: return "Numpad Multiply";
    case GLFW_KEY_KP_SUBTRACT: return "Numpad Minus";
    case GLFW_KEY_KP_ADD: return "Numpad Plus";
    default: return {};
    }
}

inline bool validShortcut(Shortcut shortcut, bool optional = false, bool legacyVoice = false) {
    return (shortcut.key != GLFW_KEY_UNKNOWN ? !shortcutKeyName(shortcut.key).empty() : optional) &&
           ((legacyVoice && shortcut.modifiers == legacyVoiceModifiers) ||
            (shortcut.modifiers >= 0 && (shortcut.modifiers & ~shortcutModifiers) == 0 &&
             (shortcut.modifiers & modifierForKey(shortcut.key)) == 0));
}

inline Shortcut effectiveVoiceShortcut(Shortcut shortcut, bool live) {
    if (shortcut.modifiers == legacyVoiceModifiers)
        shortcut.modifiers = live ? (GLFW_MOD_CONTROL | GLFW_MOD_SHIFT) & ~modifierForKey(shortcut.key) : 0;
    return shortcut;
}

inline bool sameShortcut(Shortcut a, Shortcut b) {
    return a.key != GLFW_KEY_UNKNOWN && a == b;
}

inline std::string shortcutName(Shortcut shortcut) {
    if (shortcut.key == GLFW_KEY_UNKNOWN) return "None";
    std::string label;
    if (shortcut.modifiers & GLFW_MOD_CONTROL) label += "Ctrl+";
    if (shortcut.modifiers & GLFW_MOD_SHIFT) label += "Shift+";
    if (shortcut.modifiers & GLFW_MOD_ALT) label += "Alt+";
    if (shortcut.key != GLFW_KEY_SPACE &&
        ((shortcut.key >= GLFW_KEY_APOSTROPHE && shortcut.key <= GLFW_KEY_GRAVE_ACCENT) ||
         shortcut.key == GLFW_KEY_WORLD_2)) {
        if (const char* local = glfwGetKeyName(shortcut.key, 0); local && *local) {
            std::string key(local);
            if (key.size() == 1 && key[0] >= 'a' && key[0] <= 'z') key[0] -= 'a' - 'A';
            return label + key;
        }
    }
    return label + shortcutKeyName(shortcut.key);
}

template<class IsDown>
int heldShortcutModifiers(IsDown&& down) {
    int held = 0;
    if (down(GLFW_KEY_LEFT_CONTROL) || down(GLFW_KEY_RIGHT_CONTROL)) held |= GLFW_MOD_CONTROL;
    if (down(GLFW_KEY_LEFT_SHIFT) || down(GLFW_KEY_RIGHT_SHIFT)) held |= GLFW_MOD_SHIFT;
    if (down(GLFW_KEY_LEFT_ALT) || down(GLFW_KEY_RIGHT_ALT)) held |= GLFW_MOD_ALT;
    return held;
}

template<class IsDown>
bool shortcutDown(Shortcut shortcut, IsDown&& down) {
    return shortcut.key != GLFW_KEY_UNKNOWN && down(shortcut.key) &&
           !down(GLFW_KEY_LEFT_SUPER) && !down(GLFW_KEY_RIGHT_SUPER) &&
           (heldShortcutModifiers(down) & ~modifierForKey(shortcut.key)) == shortcut.modifiers;
}

enum class StudioAction { Panels, Performance, Timeline, Reload, Frame, Pause, NextClip, Exit, Count };
inline constexpr std::array studioActions{
    "Show or hide Studio panels", "Show or hide performance overlay", "Show or hide timeline",
    "Reload render settings and shaders", "Frame model", "Pause or resume animation", "Next animation", "Exit Studio"};
inline constexpr std::array defaultStudioShortcuts{
    Shortcut{GLFW_KEY_F1}, Shortcut{GLFW_KEY_F2}, Shortcut{GLFW_KEY_F3}, Shortcut{GLFW_KEY_F5},
    Shortcut{GLFW_KEY_R}, Shortcut{GLFW_KEY_SPACE}, Shortcut{GLFW_KEY_TAB}, Shortcut{GLFW_KEY_ESCAPE}};
static_assert(studioActions.size() == static_cast<std::size_t>(StudioAction::Count));

} // namespace waifu
