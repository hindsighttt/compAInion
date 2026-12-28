#include "overlay_keys.hpp"

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <IOKit/hidsystem/IOLLEvent.h>

#include <chrono>
#include <map>
#include <utility>

namespace waifu::mac {
namespace {

using Clock = std::chrono::steady_clock;
constexpr OSType signature = 'cAIn';
constexpr auto source = kCGEventSourceStateCombinedSessionState;

// One registration with macOS, shared by everyone who wants the same shortcut.
struct Registration {
    EventHotKeyRef reference{}; // Null when macOS refused.
    Shortcut shortcut;
    std::map<int, std::function<void()>> owners; // From reserveShortcut.
    Clock::time_point asked{};                   // By shortcutHeld.
    bool down = false;
    bool modifiersSeen = false; // Since it went down.
};
std::map<UInt32, Registration>& registrations() {
    static std::map<UInt32, Registration> all;
    return all;
}

UInt32 numberOf(Shortcut shortcut) {
    return static_cast<UInt32>(glfwGetKeyScancode(shortcut.key)) << 4 | static_cast<UInt32>(shortcut.modifiers);
}

bool canSeeKeys() {
    static bool allowed = false;
    static Clock::time_point next{};
    if (const auto now = Clock::now(); now >= next) {
        next = now + std::chrono::seconds(2);
        allowed = CGPreflightListenEventAccess(); // Only looks. It never asks the user.
    }
    return allowed;
}

bool codeDown(int code) { return code >= 0 && CGEventSourceKeyState(source, static_cast<CGKeyCode>(code)); }

// Works without a permission.
bool modifierDown(int key) {
    struct Side { int key; std::uint64_t either, bit, otherBit; };
    static constexpr Side sides[]{
        {GLFW_KEY_LEFT_CONTROL, kCGEventFlagMaskControl, NX_DEVICELCTLKEYMASK, NX_DEVICERCTLKEYMASK},
        {GLFW_KEY_RIGHT_CONTROL, kCGEventFlagMaskControl, NX_DEVICERCTLKEYMASK, NX_DEVICELCTLKEYMASK},
        {GLFW_KEY_LEFT_SHIFT, kCGEventFlagMaskShift, NX_DEVICELSHIFTKEYMASK, NX_DEVICERSHIFTKEYMASK},
        {GLFW_KEY_RIGHT_SHIFT, kCGEventFlagMaskShift, NX_DEVICERSHIFTKEYMASK, NX_DEVICELSHIFTKEYMASK},
        {GLFW_KEY_LEFT_ALT, kCGEventFlagMaskAlternate, NX_DEVICELALTKEYMASK, NX_DEVICERALTKEYMASK},
        {GLFW_KEY_RIGHT_ALT, kCGEventFlagMaskAlternate, NX_DEVICERALTKEYMASK, NX_DEVICELALTKEYMASK},
        {GLFW_KEY_LEFT_SUPER, kCGEventFlagMaskCommand, NX_DEVICELCMDKEYMASK, NX_DEVICERCMDKEYMASK},
        {GLFW_KEY_RIGHT_SUPER, kCGEventFlagMaskCommand, NX_DEVICERCMDKEYMASK, NX_DEVICELCMDKEYMASK}};
    const std::uint64_t flags = CGEventSourceFlagsState(source) | NSEvent.modifierFlags;
    for (const auto& side : sides) {
        if (side.key != key) continue;
        if (!(flags & side.either)) return false;
        if (flags & (side.bit | side.otherBit)) return (flags & side.bit) != 0;
        // Some keyboards and remote sessions don't say which side it is. That is then the left one.
        const bool left = side.bit == NX_DEVICELCTLKEYMASK || side.bit == NX_DEVICELSHIFTKEYMASK ||
                          side.bit == NX_DEVICELALTKEYMASK || side.bit == NX_DEVICELCMDKEYMASK;
        return left;
    }
    return false;
}

bool keyDown(int key) {
    // macOS may keep a registered key to itself, but it always says when it is pressed and let go.
    for (const auto& [number, registration] : registrations())
        if (registration.down && registration.shortcut.key == key) return true;
    return codeDown(glfwGetKeyScancode(key));
}

OSStatus hotKeyEvent(EventHandlerCallRef, EventRef event, void*) {
    EventHotKeyID id{};
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof(id), nullptr, &id) != noErr ||
        id.signature != signature) return eventNotHandledErr;
    const auto found = registrations().find(id.id);
    if (found == registrations().end()) return eventNotHandledErr;
    auto& registration = found->second;
    registration.down = GetEventKind(event) == kEventHotKeyPressed;
    registration.modifiersSeen = false;
    if (registration.down) {
        const auto owners = registration.owners; // A copy: one may release the shortcut.
        for (const auto& [owner, pressed] : owners)
            if (pressed) pressed();
    }
    return noErr;
}

// Alone, so other apps can't have it, or together with whoever else registered it.
bool enroll(Registration& registration, bool alone) {
    static const bool listening = [] {
        const EventTypeSpec kinds[]{{kEventClassKeyboard, kEventHotKeyPressed}, {kEventClassKeyboard, kEventHotKeyReleased}};
        return InstallApplicationEventHandler(hotKeyEvent, 2, kinds, nullptr, nullptr) == noErr;
    }();
    if (!listening) return false;
    const auto [key, held] = registration.shortcut;
    UInt32 modifiers = 0;
    if (held & GLFW_MOD_CONTROL) modifiers |= controlKey;
    if (held & GLFW_MOD_SHIFT) modifiers |= shiftKey;
    if (held & GLFW_MOD_ALT) modifiers |= optionKey;
    return RegisterEventHotKey(static_cast<UInt32>(glfwGetKeyScancode(key)), modifiers,
                               {signature, numberOf(registration.shortcut)}, GetApplicationEventTarget(),
                               alone ? kEventHotKeyExclusive : kEventHotKeyNoOptions, &registration.reference) == noErr;
}

void withdraw(Registration& registration) {
    if (const auto reference = std::exchange(registration.reference, nullptr)) UnregisterEventHotKey(reference);
    registration.down = false; // Nobody would report the release any more.
}

// Gives back the shortcuts nobody has asked about lately, also when nobody asks about any.
void tidy() {
    static bool waiting = false;
    bool asked = false;
    std::erase_if(registrations(), [&](auto& entry) {
        auto& registration = entry.second;
        if (!registration.owners.empty()) return false;
        if (Clock::now() - registration.asked < std::chrono::seconds(1)) return asked = true, false;
        withdraw(registration);
        return true;
    });
    if (!asked || std::exchange(waiting, true)) return;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 4), dispatch_get_main_queue(), ^{
        waiting = false;
        tidy();
    });
}

// Whether taking the key leaves the user's typing alone.
bool mayRegister(Shortcut shortcut) {
    const int key = shortcut.key;
    return !modifierForKey(key) && glfwGetKeyScancode(key) >= 0 &&
           ((shortcut.modifiers & (GLFW_MOD_CONTROL | GLFW_MOD_ALT)) != 0 || (key >= GLFW_KEY_F1 && key <= GLFW_KEY_F24));
}

} // namespace

bool shortcutHeld(Shortcut shortcut) {
    if (shortcut.key == GLFW_KEY_UNKNOWN || !NSThread.isMainThread) return false;
    if (canSeeKeys()) return shortcutDown(shortcut, keyDown);
    if (modifierForKey(shortcut.key)) return shortcutDown(shortcut, modifierDown);
    const auto known = registrations().find(numberOf(shortcut));
    if (known == registrations().end() && !mayRegister(shortcut)) return false;
    auto& registration = known != registrations().end() ? known->second : registrations()[numberOf(shortcut)];
    if (registration.shortcut.key == GLFW_KEY_UNKNOWN) {
        registration.shortcut = shortcut;
        enroll(registration, false);
    }
    registration.asked = Clock::now();
    tidy();
    if (!registration.down) return false;
    // It also ends when a modifier comes up before the key, which macOS doesn't report.
    const bool matches = heldShortcutModifiers(modifierDown) == shortcut.modifiers &&
                         !modifierDown(GLFW_KEY_LEFT_SUPER) && !modifierDown(GLFW_KEY_RIGHT_SUPER);
    if (matches) registration.modifiersSeen = true;
    else if (registration.modifiersSeen) return false;
    return true;
}

bool otherKeyDown(Shortcut shortcut) {
    for (int button = 0; button < 5; ++button)
        if (CGEventSourceButtonState(source, static_cast<CGMouseButton>(button))) return true;
    for (const int key : {GLFW_KEY_LEFT_CONTROL, GLFW_KEY_RIGHT_CONTROL, GLFW_KEY_LEFT_SHIFT, GLFW_KEY_RIGHT_SHIFT,
                          GLFW_KEY_LEFT_ALT, GLFW_KEY_RIGHT_ALT, GLFW_KEY_LEFT_SUPER, GLFW_KEY_RIGHT_SUPER})
        if (key != shortcut.key && !(shortcut.modifiers & modifierForKey(key)) && modifierDown(key)) return true;
    if (!canSeeKeys()) {
        // Which key it is stays hidden, but not when one last went down or up. The shortcut's own key would count too.
        if (!modifierForKey(shortcut.key)) return false;
        // A held key keeps repeating, so an old press without a release is one that was lost.
        const double pressed = CGEventSourceSecondsSinceLastEventType(source, kCGEventKeyDown);
        return pressed < 2.0 && pressed < CGEventSourceSecondsSinceLastEventType(source, kCGEventKeyUp);
    }
    const int own = shortcut.key == GLFW_KEY_UNKNOWN ? -1 : glfwGetKeyScancode(shortcut.key);
    for (int code = 0; code < 0x80; ++code) {
        // The modifiers were looked at above. Caps Lock counts as down while it is on, and Fn belongs to the function
        // keys of a laptop.
        if (code == own || (code >= kVK_RightCommand && code <= kVK_Function)) continue;
        if (codeDown(code)) return true;
    }
    return false;
}

bool reserveShortcut(int id, Shortcut shortcut, std::function<void()> pressed) {
    releaseShortcut(id);
    if (modifierForKey(shortcut.key) || shortcut.key == GLFW_KEY_UNKNOWN || glfwGetKeyScancode(shortcut.key) < 0) return false;
    auto& registration = registrations()[numberOf(shortcut)];
    registration.shortcut = shortcut;
    if (registration.owners.empty()) {
        withdraw(registration);
        if (!enroll(registration, true)) {
            // Another app has taken it, which fails as it does on Windows. Asking about it can still go on.
            enroll(registration, false);
            tidy();
            return false;
        }
    }
    registration.owners[id] = std::move(pressed);
    return true;
}

void releaseShortcut(int id) {
    for (auto& [number, registration] : registrations()) {
        if (!registration.owners.erase(id) || !registration.owners.empty()) continue;
        withdraw(registration);
        if (Clock::now() - registration.asked < std::chrono::seconds(1)) enroll(registration, false); // Still asked about.
    }
    tidy();
}

} // namespace waifu::mac
