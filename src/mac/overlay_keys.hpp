#pragma once

// Keys while another app has the keyboard. All of this is for the main thread.
//
// Seeing every key needs the Input Monitoring permission. Without it, combinations with Ctrl or Option and function keys
// still work because macOS reports those to whoever registers them, and so do lone modifiers. A plain typing key does
// not: registering it would take it away from the app the user types in.

#include "../shortcut.hpp"

#include <functional>

namespace waifu::mac {

// Whether exactly this shortcut is held. Without the permission, asking keeps it registered for a second.
[[nodiscard]] bool shortcutHeld(Shortcut shortcut);
// A key or mouse button that is not part of the shortcut is down. Without the permission, typing keys are only noticed
// when the shortcut is a lone modifier.
[[nodiscard]] bool otherKeyDown(Shortcut shortcut);

// Takes the shortcut away from every other app, which needs no permission. pressed runs on the main thread.
// A lone modifier or a key this keyboard lacks can't be taken; that returns false.
bool reserveShortcut(int id, Shortcut shortcut, std::function<void()> pressed = {});
void releaseShortcut(int id);

} // namespace waifu::mac
