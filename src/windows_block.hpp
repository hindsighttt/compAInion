#pragma once

// When Windows itself refuses to load a program or a library, most often because of Smart App Control.

namespace waifu {

// Windows' errors for a file its app control policies or Microsoft's reputation service turned down.
constexpr unsigned long blockedByPolicy = 4551; // ERROR_SYSTEM_INTEGRITY_POLICY_VIOLATION. Older SDKs lack the others' names.
constexpr bool blockedByAppControl(unsigned long error) {
    return error == blockedByPolicy || (error >= 4556 && error <= 4559) || (error >= 4580 && error <= 4582);
}

} // namespace waifu
