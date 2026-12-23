#pragma once

namespace waifu {

// Whether "Start with Windows" is registered, and turning it on or off.
bool startupRegistered(bool refresh);
void setStartupRegistered(bool enabled);

} // namespace waifu
