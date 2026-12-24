#pragma once

// Reads the small JSON answers of web services. Strict: anything damaged or left over is no answer at all.

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace waifu {

struct Json {
    enum class Kind { Null, Bool, Number, Text, List, Object } kind = Kind::Null;
    bool on = false;
    std::string text; // Of a number too.
    std::vector<std::pair<std::string, Json>> items;

    [[nodiscard]] const Json* find(std::string_view name, Kind wanted) const {
        if (kind != Kind::Object) return nullptr;
        for (const auto& [key, value] : items)
            if (key == name) return value.kind == wanted ? &value : nullptr;
        return nullptr;
    }
};
class JsonReader {
public:
    explicit JsonReader(std::string_view text) : rest_(text) {}
    std::optional<Json> read() {
        Json value;
        if (!any(value, 0)) return std::nullopt;
        space();
        return rest_.empty() ? std::optional(std::move(value)) : std::nullopt;
    }

private:
    void space() {
        while (!rest_.empty() && std::string_view(" \t\r\n").find(rest_.front()) != std::string_view::npos) rest_.remove_prefix(1);
    }
    bool take(std::string_view word) {
        if (!rest_.starts_with(word)) return false;
        rest_.remove_prefix(word.size());
        return true;
    }
    bool string(std::string& out) {
        if (!take("\"")) return false;
        while (!rest_.empty()) {
            const char c = rest_.front();
            rest_.remove_prefix(1);
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < ' ') return false;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (rest_.empty()) return false;
            const char escaped = rest_.front();
            rest_.remove_prefix(1);
            constexpr std::string_view names = "\"\\/bfnrt", meant = "\"\\/\b\f\n\r\t";
            if (escaped == 'u') { // Nothing we read has one, so a mark that matches nothing takes its place.
                if (rest_.size() < 4 || rest_.substr(0, 4).find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos) return false;
                rest_.remove_prefix(4);
                out += '\x1a';
            } else if (const auto at = names.find(escaped); at != std::string_view::npos) out += meant[at];
            else return false;
        }
        return false;
    }
    bool any(Json& out, int depth) {
        space();
        if (rest_.empty() || depth > 32) return false;
        const char first = rest_.front();
        if (first == '"') {
            out.kind = Json::Kind::Text;
            return string(out.text);
        }
        if (first == '{' || first == '[') {
            const bool object = first == '{';
            const std::string_view end = object ? "}" : "]";
            out.kind = object ? Json::Kind::Object : Json::Kind::List;
            rest_.remove_prefix(1);
            space();
            if (take(end)) return true;
            while (true) {
                auto& [key, value] = out.items.emplace_back();
                space();
                if (object) {
                    if (!string(key)) return false;
                    space();
                    if (!take(":")) return false;
                }
                if (!any(value, depth + 1)) return false;
                space();
                if (take(end)) return true;
                if (!take(",")) return false;
            }
        }
        if (take("null")) return true;
        if (take("true") || take("false")) {
            out.kind = Json::Kind::Bool;
            out.on = first == 't';
            return true;
        }
        const auto length = std::min(rest_.find_first_not_of("+-.0123456789eE"), rest_.size());
        if (!length) return false;
        out.kind = Json::Kind::Number;
        out.text = rest_.substr(0, length);
        rest_.remove_prefix(length);
        return true;
    }
    std::string_view rest_;
};

} // namespace waifu
