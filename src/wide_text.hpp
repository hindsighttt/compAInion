#pragma once

// UTF-8 to the text Windows' own functions take. Include after windows.h. Elsewhere, one wchar_t per character.

#include <string>
#include <string_view>

namespace waifu {

#ifdef _WIN32
inline std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    const int length = static_cast<int>(text.size());
    std::wstring result(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), length, result.data(), static_cast<int>(result.size()));
    return result;
}
#else
inline std::wstring wide(std::string_view text) {
    std::wstring result;
    for (std::size_t at = 0; at < text.size();) {
        const auto first = static_cast<unsigned char>(text[at++]);
        const int more = first < 0x80 ? 0 : first >= 0xC2 && first < 0xE0 ? 1 : (first & 0xF0) == 0xE0 ? 2 : first >= 0xF0 && first < 0xF5 ? 3 : -1;
        char32_t character = more <= 0 ? first : first & (0x3F >> more);
        bool whole = more >= 0;
        for (int i = 0; i < more && whole; ++i) {
            whole = at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80;
            if (whole) character = character << 6 | (static_cast<unsigned char>(text[at++]) & 0x3F);
        }
        // Broken text shows the same sign as on Windows.
        whole = whole && character <= 0x10FFFF && (character < 0xD800 || character > 0xDFFF) &&
                !(more == 2 && character < 0x800) && !(more == 3 && character < 0x10000);
        result.push_back(whole ? static_cast<wchar_t>(character) : L'\xFFFD');
    }
    return result;
}
#endif

} // namespace waifu
