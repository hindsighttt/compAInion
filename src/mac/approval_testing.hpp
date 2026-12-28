#pragma once

// Clicks and keys for the prompt of this very process, for tests/approval_prompt_test.cpp. In a file of its own, so
// the app, which never asks for it, is linked without it.

#include <string>

namespace waifu::mac::approval {

// On the main thread: "down x y" and "up x y" in screen pixels from the prompt's top left, "key <code> <characters>"
// with a Mac's key code, "close", or "picture <file.png>", which saves what the window shows.
void act(const std::string& what);

} // namespace waifu::mac::approval
