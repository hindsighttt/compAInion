#pragma once

// The approval prompt's letters and pixels on macOS: Core Text and Core Graphics in place of DirectWrite and Direct2D.
// Sizes are the design's own pixels. y grows downwards.

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct CGContext;

namespace waifu::mac::approval {

using Color = std::array<float, 4>;

enum class Face { Regular, Medium, Mono, Icons };

struct FontData;
struct Font {
    std::shared_ptr<const FontData> data;
    float line = 0.0f;
};

// Lines of wrapped text, all of the same height.
struct TextData;
class TextLayout {
public:
    TextLayout() = default;
    explicit TextLayout(std::shared_ptr<const TextData> data) : data_(std::move(data)) {}
    [[nodiscard]] const TextData* Get() const { return data_.get(); }

private:
    std::shared_ptr<const TextData> data_;
};
[[nodiscard]] float heightOf(const TextData* layout);
[[nodiscard]] float widthOf(const TextData* layout);

class Fonts {
public:
    explicit Fonts(const std::filesystem::path& folder);
    [[nodiscard]] Font font(Face face, float size, float line) const;
    [[nodiscard]] TextLayout layout(const Font& font, std::wstring_view text, float width, float tracking = 0.0f) const;

private:
    std::shared_ptr<const void> regular_, medium_, icons_; // Font descriptors. Empty when a file is missing.
};

// Premultiplied BGRA with the bottom row first, as the pictures of the Windows version are.
struct Bitmap {
    struct Size {
        long cx = 0, cy = 0;
    };
    std::vector<std::uint8_t> memory;
    void* pixels = nullptr;
    Size size;
    void resize(long width, long height);
};

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
};

// Draws into a bitmap until it is destroyed.
class Painter {
public:
    Painter(Bitmap& bitmap, float scale, bool clear = true);
    ~Painter();
    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;

    void fill(const Rect& box, float radius, const Color& color);
    void outline(const Rect& box, float radius, float width, const Color& color);
    // Solid from 70% of the way down, and see-through at the top.
    void fade(const Rect& box, const Color& color);
    // The first dimUntil characters are drawn in the other color.
    void words(const TextData* layout, float x, float y, const Color& color, std::size_t dimUntil = 0, const Color& dim = {});
    void clip(const Rect& box, float radius); // Until restore.
    void enlarge(float size, float x, float y); // Around this point, until restore.
    void restore();

private:
    CGContext* context_ = nullptr;
};

[[nodiscard]] std::wstring wide(std::string_view text);
[[nodiscard]] std::string narrow(std::wstring_view text);

} // namespace waifu::mac::approval
