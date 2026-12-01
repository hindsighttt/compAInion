#include "render_settings.hpp"
#include "render_settings_fields.hpp"

#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>

namespace waifu {
namespace {

std::string_view trim(std::string_view value) {
    constexpr std::string_view space = " \t\r\n";
    const auto first = value.find_first_not_of(space);
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(space) - first + 1);
}

template<class T>
bool parse(std::string_view input, T& value) {
    if (input.empty()) return false;
    const auto end = input.data() + input.size();
    const auto result = std::from_chars(input.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end && std::isfinite(value);
}

} // namespace

RenderSettings loadRenderSettings(const std::filesystem::path& file, bool optional) {
    if (optional && !std::filesystem::exists(file)) return {};
    std::ifstream stream(file);
    if (!stream) throw std::runtime_error("Could not open rendering settings");
    return readRenderSettings(stream);
}

RenderSettings readRenderSettings(std::istream& stream) {
    RenderSettings settings;
    std::unordered_map<std::string, std::string> entries;
    std::string line;
    std::size_t lineNumber = 0;
    while (std::getline(stream, line)) {
        ++lineNumber;
        std::string_view input(line);
        if (lineNumber == 1 && input.starts_with("\xef\xbb\xbf")) input.remove_prefix(3);
        input = trim(input.substr(0, input.find('#')));
        if (input.empty()) continue;
        const auto separator = input.find('=');
        if (separator == std::string_view::npos || trim(input.substr(0, separator)).empty()) {
            throw std::runtime_error("Expected key = value on line " + std::to_string(lineNumber));
        }
        const std::string key(trim(input.substr(0, separator)));
        if (!entries.emplace(key, trim(input.substr(separator + 1))).second) {
            throw std::runtime_error("Duplicate rendering setting " + key);
        }
    }
    if (!stream.eof()) throw std::runtime_error("Could not read rendering settings");

    const auto invalid = [](const char* key) { return std::runtime_error(std::string("Invalid value for ") + key); };
    const auto number = [&](const char* key, auto& field, auto minimum, auto maximum) {
        if (auto entry = entries.extract(key); !entry.empty()) {
            if (!parse(entry.mapped(), field) || field < minimum || field > maximum) throw invalid(key);
        }
    };
    const auto flag = [&](const char* key, bool& field) {
        if (auto entry = entries.extract(key); !entry.empty()) {
            const auto& value = entry.mapped();
            if (value == "true" || value == "1") field = true;
            else if (value == "false" || value == "0") field = false;
            else throw invalid(key);
        }
    };
    const auto vector = [&](const char* key, glm::vec3& field, bool direction = false) {
        if (auto entry = entries.extract(key); !entry.empty()) {
            std::string_view rest(entry.mapped());
            for (int i = 0; i < 3; ++i) {
                const auto comma = rest.find(',');
                if ((comma == std::string_view::npos) != (i == 2) ||
                    !parse(trim(rest.substr(0, comma)), field[i])) throw invalid(key);
                if (!direction && (field[i] < 0.0f || field[i] > 1.0f)) throw invalid(key);
                if (i < 2) rest.remove_prefix(comma + 1);
            }
            if (direction) {
                if (glm::dot(field, field) <= 1e-8f || glm::any(glm::greaterThan(glm::abs(field), glm::vec3(10.0f)))) {
                    throw invalid(key);
                }
            }
        }
    };

    const auto choices = [&](const char* key, int& field, const auto& values) {
        if (auto entry = entries.extract(key); !entry.empty()) {
            if (!parse(entry.mapped(), field) || std::ranges::find(values, field) == values.end()) throw invalid(key);
        }
    };
    visitRenderSettings(settings, [](const char*) {}, number, flag, vector, choices);
    if (!entries.empty()) throw std::runtime_error("Unknown rendering setting " + entries.begin()->first);
    return settings;
}

void writeRenderSettings(std::ostream& stream, const RenderSettings& settings) {
    stream << std::setprecision(std::numeric_limits<float>::max_digits10) << std::boolalpha;
    const auto section = [&](const char* name) { stream << "\n# " << name << '\n'; };
    const auto write = [&](const char* key, auto value, auto...) { stream << key << " = " << value << '\n'; };
    const auto vector = [&](const char* key, const glm::vec3& value, bool = false) {
        stream << key << " = " << value.x << ", " << value.y << ", " << value.z << '\n';
    };
    visitRenderSettings(settings, section, write, write, vector, write);
}

void saveRenderSettings(const std::filesystem::path& file, const RenderSettings& settings) {
    auto temporary = file;
    temporary += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
                + "-" + std::to_string(std::random_device{}());
    try {
        std::ofstream stream(temporary);
        if (!stream) throw std::runtime_error("Could not write rendering settings");
        stream.imbue(std::locale::classic());
        writeRenderSettings(stream, settings);
        stream.close();
        if (!stream) throw std::runtime_error("Could not finish writing rendering settings");
        std::filesystem::rename(temporary, file);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}

} // namespace waifu
