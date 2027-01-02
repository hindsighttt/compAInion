#pragma once

// Keeping a secret in a file only this person can read, as Windows does with CryptProtectData: the file holds the
// encrypted secret and the login keychain holds the key to it.

#include <optional>
#include <string>
#include <string_view>

namespace waifu::mac {

// 32 bytes. Made and put in the keychain when there is none and create is true. Empty when the keychain can't be used.
[[nodiscard]] std::string keychainKey(bool create);
[[nodiscard]] std::string seal(std::string_view secret, std::string_view key); // Empty when it failed.
[[nodiscard]] std::optional<std::string> unseal(std::string_view sealed, std::string_view key); // Nothing when it was changed.

} // namespace waifu::mac
