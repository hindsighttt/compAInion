#include "kit.hpp"

#include <glad/gl.h>
#include <stb_image.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>

// Studio's pictures and gradients, as OpenGL textures.
namespace ui {

namespace {
std::vector<char> readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

struct Pixels {
    std::unique_ptr<unsigned char, decltype(&stbi_image_free)> data{nullptr, stbi_image_free};
    int w = 0, h = 0;
};
Pixels decode(const std::vector<char>& file) {
    Pixels picture;
    int channels = 0;
    if (!file.empty())
        picture.data.reset(stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(file.data()), static_cast<int>(file.size()), &picture.w, &picture.h, &channels, 4));
    return picture;
}

unsigned uploadTexture(const unsigned char* pixels, int w, int h) {
    unsigned texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}
} // namespace

unsigned hillsTexture(ImVec2* size) {
    static unsigned texture = 0;
    static ImVec2 shape;
    if (!texture) {
        const Pixels picture = decode(readFile(assets / "art" / "hills.png"));
        if (!picture.data) throw std::runtime_error("Could not read the interface art");
        shape = {static_cast<float>(picture.w), static_cast<float>(picture.h)};
        texture = uploadTexture(picture.data.get(), picture.w, picture.h);
    }
    *size = shape;
    return texture;
}

unsigned pictureTexture(const std::filesystem::path& file, float shownWidth) {
    static std::map<std::filesystem::path, std::vector<std::pair<float, unsigned>>> pictures;
    if (file.empty()) return 0;
    const auto [it, fresh] = pictures.try_emplace(file);
    auto& sizes = it->second; // Stays empty for a file that can't be read.
    if (fresh) {
        const Pixels picture = decode(readFile(file));
        if (!picture.data) return 0;
        int w = picture.w, h = picture.h;
        std::vector<unsigned char> now(picture.data.get(), picture.data.get() + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
        sizes.push_back({static_cast<float>(w), uploadTexture(now.data(), w, h)});
        // ImGui reads only the full picture, so small versions are pictures of their own.
        while (w > 32) {
            const int half = w / 2, tall = std::max(1, h / 2);
            std::vector<unsigned char> less(static_cast<std::size_t>(half) * static_cast<std::size_t>(tall) * 4);
            for (int y = 0; y < tall; ++y)
                for (int x = 0; x < half; ++x) {
                    int sum[4]{};
                    for (int k = 0; k < 4; ++k) {
                        const auto* from = &now[(static_cast<std::size_t>(std::min(2 * y + k / 2, h - 1)) * static_cast<std::size_t>(w) + static_cast<std::size_t>(2 * x + k % 2)) * 4];
                        for (int c = 0; c < 3; ++c) sum[c] += from[c] * from[3];
                        sum[3] += from[3];
                    }
                    auto* to = &less[(static_cast<std::size_t>(y) * static_cast<std::size_t>(half) + static_cast<std::size_t>(x)) * 4];
                    for (int c = 0; c < 3; ++c) to[c] = static_cast<unsigned char>(sum[3] ? (sum[c] + sum[3] / 2) / sum[3] : 0);
                    to[3] = static_cast<unsigned char>((sum[3] + 2) / 4);
                }
            now = std::move(less);
            w = half;
            h = tall;
            sizes.push_back({static_cast<float>(w), uploadTexture(now.data(), w, h)});
        }
    }
    unsigned best = sizes.empty() ? 0 : sizes.front().second;
    for (const auto& [width, texture] : sizes)
        if (width >= shownWidth * scale()) best = texture;
    return best;
}

unsigned gradientTexture(const std::array<Color, 3>& colors, float middle) {
    static std::map<std::array<ImU32, 4>, unsigned> made;
    const auto [it, fresh] = made.try_emplace({colors[0].u32(), colors[1].u32(), colors[2].u32(), static_cast<ImU32>(middle * 1000)}, 0u);
    if (fresh) {
        std::array<ImU32, 256> column{};
        for (std::size_t i = 0; i < column.size(); ++i) {
            const float t = (static_cast<float>(i) + 0.5f) / static_cast<float>(column.size());
            column[i] = (t < middle ? lerp(colors[0], colors[1], t / middle) : lerp(colors[1], colors[2], (t - middle) / std::max(1 - middle, 1e-4f))).u32();
        }
        it->second = uploadTexture(reinterpret_cast<const unsigned char*>(column.data()), 1, static_cast<int>(column.size()));
    }
    return it->second;
}

} // namespace ui
