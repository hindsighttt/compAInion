#include "kit.hpp"

#include <deque>
#include <map>
#include <glad/gl.h>
#include <imgui_internal.h>
#include <stb_image.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <unordered_map>

namespace ui {

namespace fs = std::filesystem;

// ----- Color -------------------------------------------------------------------------------------
Palette theme;

ImU32 Color::u32() const {
    const auto byte = [](float v) { return static_cast<ImU32>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return IM_COL32(byte(r), byte(g), byte(b), byte(a * ImGui::GetStyle().Alpha));
}

Color lerp(Color a, Color b, float t) {
    // Premultiplied, so a fade to or from nothing keeps its hue.
    const float alpha = a.a + (b.a - a.a) * t;
    if (alpha <= 0) return {b.r, b.g, b.b, 0};
    const auto part = [&](float x, float y) { return (x * a.a * (1 - t) + y * b.a * t) / alpha; };
    return {part(a.r, b.r), part(a.g, b.g), part(a.b, b.b), alpha};
}

namespace {
struct Lab { float l, a, b; };
float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float toGamma(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; }
Lab oklab(Color c) {
    const float r = toLinear(c.r), g = toLinear(c.g), b = toLinear(c.b);
    const float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
    const float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
    const float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
    return {0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
            1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
            0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s};
}
Color fromOklab(Lab c) {
    const auto cube = [](float v) { return v * v * v; };
    const float l = cube(c.l + 0.3963377774f * c.a + 0.2158037573f * c.b);
    const float m = cube(c.l - 0.1055613458f * c.a - 0.0638541728f * c.b);
    const float s = cube(c.l - 0.0894841775f * c.a - 1.2914855480f * c.b);
    return {std::clamp(toGamma(4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s), 0.0f, 1.0f),
            std::clamp(toGamma(-1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s), 0.0f, 1.0f),
            std::clamp(toGamma(-0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s), 0.0f, 1.0f), 1};
}
} // namespace

Color mixOklab(Color a, Color b, float amount) {
    const Lab x = oklab(a), y = oklab(b);
    const auto part = [&](float p, float q) { return p * amount + q * (1 - amount); };
    return fromOklab({part(x.l, y.l), part(x.a, y.a), part(x.b, y.b)});
}

void derivePalette(Color accent, Color background, Color surface, Color panelColor, Color textColor, Color dim) {
    theme.a = accent;
    theme.bg = background;
    theme.surface = surface;
    theme.panel = panelColor;
    theme.fg = textColor;
    theme.dim = dim;
    theme.aDeep = mixOklab(accent, rgb(0x0d0509), 0.24f);
    theme.aSoft = accent.fade(0.16f);
    theme.onA = mixOklab(accent, rgb(0x0a0407), 0.14f);
    theme.line = textColor.fade(0.09f);
    theme.controlRest = textColor.fade(0.08f);
    theme.controlHover = textColor.fade(0.14f);
    theme.fill = mixOklab(accent, panelColor, 0.36f);
    theme.menu = mixOklab(panelColor, textColor, 0.98f);
}

// ----- Fonts -------------------------------------------------------------------------------------
namespace {

ImFont* faces[4]{};
ImFont* brightFaces[4]{}; // The same fonts with the heavier edges a browser gives light text.
ImFont* greyFaces[4]{}; // And the slightly heavier ones it gives grey text.
ImFont* icons = nullptr;
ImFont* input13 = nullptr;
ImFont* input14 = nullptr;
ImFont* input16 = nullptr;
ImFont* inputRelaxed = nullptr;
std::vector<std::int16_t> kerning;
constexpr double lightTextGamma = 2.6, greyTextGamma = 1.8;
float currentScale = 1, baseScale = 1;

std::vector<char> readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// The rasterizer sizes a font by ascent minus descent. Setting both makes "size" mean exactly what we want.
void setMetrics(std::vector<char>& font, int ascent, int descent) {
    const auto u16 = [&](std::size_t at) { return (static_cast<unsigned char>(font[at]) << 8) | static_cast<unsigned char>(font[at + 1]); };
    const auto u32 = [&](std::size_t at) { return (static_cast<std::size_t>(u16(at)) << 16) | static_cast<std::size_t>(u16(at + 2)); };
    for (int i = 0, tables = u16(4); i < tables; ++i) {
        const std::size_t record = 12 + static_cast<std::size_t>(i) * 16;
        if (std::memcmp(font.data() + record, "hhea", 4) != 0) continue;
        const std::size_t at = u32(record + 8);
        const auto write = [&](std::size_t offset, int value) {
            font[at + offset] = static_cast<char>((value >> 8) & 255);
            font[at + offset + 1] = static_cast<char>(value & 255);
        };
        write(4, ascent);
        write(6, descent);
        write(8, 0);
        return;
    }
}

// The usual font loader, then edge coverage raised the way browsers do for light text on a dark background.
template<int Grey>
const ImFontLoader* heavierLoader() {
    static ImFontLoader loader;
    static decltype(loader.FontBakedLoadGlyph) load = nullptr;
    if (load) return &loader;
    loader = *ImFontAtlasGetFontLoaderForStbTruetype();
    loader.Name = Grey ? "stb_truetype, grey text" : "stb_truetype, light text";
    load = loader.FontBakedLoadGlyph;
    loader.FontBakedLoadGlyph = [](ImFontAtlas* atlas, ImFontConfig* source, ImFontBaked* baked, void* data, ImWchar code, ImFontGlyph* glyph, float* advance) {
        if (!load(atlas, source, baked, data, code, glyph, advance)) return false;
        if (!glyph || !glyph->Visible || glyph->PackId < 0) return true;
        static const auto curve = [] {
            std::array<unsigned char, 256> table{};
            for (std::size_t i = 0; i < table.size(); ++i) table[i] = static_cast<unsigned char>(std::lround(255 * std::pow(static_cast<double>(i) / 255, 1 / (Grey ? greyTextGamma : lightTextGamma))));
            return table;
        }();
        const ImTextureRect* r = ImFontAtlasPackGetRect(atlas, glyph->PackId);
        ImTextureData* texture = atlas->TexData;
        for (int y = 0; y < r->h; ++y)
            for (int x = 0; x < r->w; ++x) {
                auto* pixel = static_cast<unsigned char*>(texture->GetPixelsAt(r->x + x, r->y + y));
                auto& coverage = pixel[texture->BytesPerPixel - 1];
                coverage = curve[coverage];
            }
        return true;
    };
    return &loader;
}

// Windows' own fonts are large, and every face shares them.
std::vector<char>& sharedFont(const fs::path& path) {
    static std::map<fs::path, std::vector<char>> loaded;
    const auto [it, fresh] = loaded.try_emplace(path);
    if (fresh) it->second = readFile(path);
    return it->second;
}

ImFont* addFont(const char* name, int ascent, int descent, float reference, bool fallback, int weight = 0, float spacing = 0) {
    auto& atlas = *ImGui::GetIO().Fonts;
    const auto directory = assets / "fonts";
    const auto add = [&](const fs::path& path, int up, int down, float size, ImFont* onto) -> ImFont* {
        auto bytes = readFile(path);
        if (bytes.empty()) {
            if (onto) return onto;
            throw std::runtime_error("Missing font: " + path.filename().string());
        }
        if (up) setMetrics(bytes, up, down);
        void* copy = ImGui::MemAlloc(bytes.size());
        std::memcpy(copy, bytes.data(), bytes.size());
        ImFontConfig config;
        config.MergeMode = onto != nullptr;
        config.OversampleH = 4;
        config.OversampleV = 1;
        config.GlyphExtraAdvanceX = spacing;
        if (weight) config.FontLoader = weight == 1 ? heavierLoader<1>() : heavierLoader<0>();
        return atlas.AddFontFromMemoryTTF(copy, static_cast<int>(bytes.size()), size, &config);
    };
    ImFont* font = add(directory / (std::string(name) + ".ttf"), ascent, descent, reference, nullptr);
    if (!fallback) return font;
    if (fs::exists(directory / (std::string(name) + "-Ext.ttf")))
        add(directory / (std::string(name) + "-Ext.ttf"), ascent, descent, reference, font);
    // Names and typed text can be in any script, so Windows' own fonts fill in the rest.
    const float em = reference * 1000.0f / static_cast<float>(ascent - descent);
    const bool strong = std::string_view(name).find("Regular") == std::string_view::npos;
    for (const auto& [file, total] : {std::pair{strong ? "seguisb.ttf" : "segoeui.ttf", 1.33f}, std::pair{"YuGothM.ttc", 1.0f},
                                      std::pair{"msyh.ttc", 1.32f}, std::pair{"malgun.ttf", 1.33f}, std::pair{"seguisym.ttf", 1.33f}}) {
        const fs::path path = fs::path("C:/Windows/Fonts") / file;
        if (!fs::exists(path)) continue;
        ImFontConfig config;
        config.MergeMode = true;
        config.FontDataOwnedByAtlas = false;
        if (weight) config.FontLoader = weight == 1 ? heavierLoader<1>() : heavierLoader<0>();
        auto& bytes = sharedFont(path);
        if (!bytes.empty()) atlas.AddFontFromMemoryTTF(bytes.data(), static_cast<int>(bytes.size()), em * total, &config);
    }
    return font;
}

unsigned next(std::string_view text, std::size_t& at) {
    unsigned code = 0;
    const int bytes = ImTextCharFromUtf8(&code, text.data() + at, text.data() + text.size());
    at += static_cast<std::size_t>(std::max(bytes, 1));
    return code;
}

// How far down from the top of a glyph's box the baseline is, and the browser's rounded line metrics.
constexpr float ascentOf(Face face) { return face == Face::Serif ? 0.990f : 1.005f; }
constexpr float descentOf(Face face) { return face == Face::Serif ? 0.310f : 0.295f; }

float baseline(float y, const Type& type) {
    const float ascent = std::round(ascentOf(type.face) * type.size), descent = std::round(descentOf(type.face) * type.size);
    return y + std::floor((type.lineHeight() - ascent - descent) * 0.5f + 0.001f) + ascent;
}

int kernIndex(Face face) { return static_cast<int>(face); }
float kern(Face face, unsigned a, unsigned b) {
    if (a < 32 || a > 126 || b < 32 || b > 126 || kerning.empty()) return 0;
    return kerning[static_cast<std::size_t>(kernIndex(face)) * 95 * 95 + (a - 32) * 95 + (b - 32)] / 1000.0f;
}

unsigned tabular(unsigned code) {
    static constexpr std::string_view set = "0123456789.:-+%,";
    if (code > 126) return code;
    const auto at = set.find(static_cast<char>(code));
    return at == std::string_view::npos ? code : 0xE100 + static_cast<unsigned>(at);
}

// Walks a line glyph by glyph. draw gets the glyph and its pen position.
template<class Draw>
float walk(std::string_view text, const Type& type, Draw&& draw, int weight = 0) {
    ImFontBaked* baked = (weight == 2 ? brightFaces : weight == 1 ? greyFaces : faces)[static_cast<int>(type.face)]->GetFontBaked(type.size, currentScale);
    float pen = 0;
    unsigned before = 0;
    for (std::size_t at = 0; at < text.size();) {
        const unsigned code = next(text, at);
        if (code == '\n' || code == '\r') continue;
        const bool digits = type.tabular && type.face != Face::Serif;
        if (before && !digits) pen += kern(type.face, before, code) * type.size;
        const ImFontGlyph* glyph = baked->FindGlyph(static_cast<ImWchar>(digits ? tabular(code) : code));
        if (glyph) {
            draw(*glyph, pen, baked);
            pen += glyph->AdvanceX;
        }
        pen += type.tracking * type.size;
        before = code;
    }
    return pen;
}

} // namespace

float textWidth(std::string_view text, const Type& type) {
    return walk(text, type, [](const ImFontGlyph&, float, ImFontBaked*) {});
}

float text(ImDrawList* list, float x, float y, std::string_view value, const Type& type, Color color) {
    const ImU32 tint = color.u32();
    const float light = 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
    const float base = std::round(baseline(y, type) * currentScale) / currentScale;
    list->PushTexture(ImGui::GetIO().Fonts->TexRef);
    const float width = walk(value, type, [&](const ImFontGlyph& glyph, float pen, ImFontBaked* baked) {
        if (!glyph.Visible) return;
        const float gx = x + pen, gy = base - IM_ROUND(baked->Ascent);
        list->PrimReserve(6, 4);
        list->PrimRectUV({gx + glyph.X0, gy + glyph.Y0}, {gx + glyph.X1, gy + glyph.Y1}, {glyph.U0, glyph.V0}, {glyph.U1, glyph.V1}, tint);
    }, light > 0.75f ? 2 : light > 0.3f ? 1 : 0);
    list->PopTexture();
    return x + width;
}

void textIn(ImDrawList* list, const Rect& box, std::string_view value, const Type& type, Color color, Align align) {
    float width = textWidth(value, type);
    std::string cut;
    if (width > box.w + 0.5f) {
        const float dots = textWidth("\xE2\x80\xA6", type);
        std::size_t end = 0;
        for (std::size_t at = 0; at < value.size();) {
            next(value, at);
            if (textWidth(value.substr(0, at), type) + dots > box.w) break;
            end = at;
        }
        cut = std::string(value.substr(0, end)) + "\xE2\x80\xA6";
        value = cut;
        width = textWidth(value, type);
    }
    const float x = align == Align::Left ? box.x : align == Align::Right ? box.r() - width : box.x + (box.w - width) * 0.5f;
    text(list, x, box.y + (box.h - type.lineHeight()) * 0.5f, value, type, color);
}

std::vector<std::string_view> wrap(std::string_view value, const Type& type, float width) {
    std::vector<std::string_view> lines;
    std::size_t start = 0, lastSpace = std::string_view::npos;
    const auto push = [&](std::size_t end) { lines.push_back(value.substr(start, end - start)); };
    for (std::size_t at = 0; at < value.size();) {
        const std::size_t here = at;
        const unsigned code = next(value, at);
        if (code == '\n') {
            push(here);
            start = at;
            lastSpace = std::string_view::npos;
            continue;
        }
        if (code == ' ') {
            lastSpace = here;
            continue;
        }
        if (textWidth(value.substr(start, at - start), type) > width + 0.01f && here > start) {
            if (lastSpace != std::string_view::npos && lastSpace >= start) {
                push(lastSpace);
                start = lastSpace + 1;
            } else {
                push(here);
                start = here;
            }
            lastSpace = std::string_view::npos;
        }
    }
    push(value.size());
    return lines;
}

float paragraph(ImDrawList* list, float x, float y, float width, std::string_view value, const Type& type, Color color, Align align) {
    const auto lines = wrap(value, type, width);
    if (list) {
        for (std::size_t i = 0; i < lines.size(); ++i)
            textIn(list, {x, y + static_cast<float>(i) * type.lineHeight(), width + 1, type.lineHeight()}, lines[i], type, color, align);
    }
    return static_cast<float>(lines.size()) * type.lineHeight();
}

void icon(ImDrawList* list, Icon which, float cx, float cy, float size, Color color) {
    if (which == Icon::None) return;
    ImFontBaked* baked = icons->GetFontBaked(size, currentScale);
    const ImFontGlyph* glyph = baked->FindGlyph(static_cast<ImWchar>(which));
    if (!glyph || !glyph->Visible) return;
    const auto snap = [](float v) { return std::round(v * currentScale) / currentScale; };
    // The font rounds its height up at some sizes, which would push the picture down.
    const float x = snap(cx - size * 0.5f), y = snap(cy - size * 0.5f) - (baked->Ascent - size);
    list->PushTexture(ImGui::GetIO().Fonts->TexRef);
    list->PrimReserve(6, 4);
    list->PrimRectUV({x + glyph->X0, y + glyph->Y0}, {x + glyph->X1, y + glyph->Y1}, {glyph->U0, glyph->V0}, {glyph->U1, glyph->V1}, color.u32());
    list->PopTexture();
}

ImFont* inputFont(float size) { return size == 0 ? inputRelaxed : size < 13.5f ? input13 : size < 15 ? input14 : input16; }

std::string upper(std::string_view value) {
    std::string out(value);
    for (char& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    return out;
}

// ----- Shapes ------------------------------------------------------------------------------------
namespace {
// Browsers put the edges of a box on whole pixels.
Rect sharp(const Rect& r) {
    if (r.w < 8 || r.h < 8) return r;
    const auto snap = [](float v) { return std::round(v * currentScale) / currentScale; };
    const float x = snap(r.x), y = snap(r.y);
    return {x, y, snap(r.r()) - x, snap(r.b()) - y};
}
} // namespace

void fill(ImDrawList* list, const Rect& box, Color color, float radius, ImDrawFlags corners) {
    const Rect r = sharp(box);
    if (color.a <= 0 || r.w <= 0 || r.h <= 0) return;
    list->AddRectFilled(r.min(), r.max(), color.u32(), std::min(radius, std::min(r.w, r.h) * 0.5f), corners ? corners : ImDrawFlags_RoundCornersAll);
}

void ring(ImDrawList* list, const Rect& box, Color color, float radius, float width) {
    if (color.a <= 0) return;
    const Rect r = sharp(box);
    const float h = width * 0.5f;
    list->PathRect({r.x + h, r.y + h}, {r.r() - h, r.b() - h}, std::max(std::min(radius, std::min(r.w, r.h) * 0.5f) - h, 0.0f));
    list->PathStroke(color.u32(), ImDrawFlags_Closed, width);
}

void outline(ImDrawList* list, const Rect& r, Color color, float radius, float width, float offset) {
    ring(list, r.grow(offset + width), color, radius + offset + width, width);
}

void circle(ImDrawList* list, float cx, float cy, float radius, Color color) {
    if (radius > 0 && color.a > 0) list->AddCircleFilled({cx, cy}, radius, color.u32());
}

void shadow(ImDrawList* list, const Rect& box, float dy, float blur, float spread, Color color, float radius) {
    const Rect r = Rect{box.x, box.y + dy, box.w, box.h}.grow(spread);
    if (r.w <= 0 || r.h <= 0 || color.a <= 0) return;
    const float sigma = std::max(blur * 0.5f, 0.01f), reach = sigma * 3;
    // Positions along one axis: dense where the blur changes, with the flat middle skipped.
    const auto axis = [&](float a, float b, std::vector<float>& out) {
        constexpr int steps = 14;
        const float mid = (a + b) * 0.5f, in = std::min(reach, mid - a);
        for (int i = 0; i <= steps; ++i) out.push_back(a - reach + (reach + in) * static_cast<float>(i) / steps);
        for (int i = steps; i >= 0; --i) out.push_back(b + reach - (reach + in) * static_cast<float>(i) / steps);
    };
    std::vector<float> xs, ys;
    axis(r.x, r.r(), xs);
    axis(r.y, r.b(), ys);
    const float k = 1 / (sigma * std::sqrt(2.0f));
    const auto cover = [&](float v, float a, float b) { return 0.5f * (std::erf((v - a) * k) - std::erf((v - b) * k)); };
    const float round = std::min(radius + spread, std::min(r.w, r.h) * 0.5f);
    const auto alphaAt = [&](float x, float y) {
        float value = cover(x, r.x, r.r()) * cover(y, r.y, r.b());
        if (round > sigma * 0.5f) { // Sharp shadows show their corners.
            const float qx = std::max(std::abs(x - r.cx()) - r.w * 0.5f + round, 0.0f), qy = std::max(std::abs(y - r.cy()) - r.h * 0.5f + round, 0.0f);
            const float outside = std::hypot(qx, qy) - round;
            if (qx > 0 && qy > 0) value = std::min(value, 0.5f * std::erfc(outside * k));
        }
        return value;
    };
    const int nx = static_cast<int>(xs.size()), ny = static_cast<int>(ys.size());
    list->PushTexture(ImGui::GetIO().Fonts->TexRef);
    const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
    list->PrimReserve((nx - 1) * (ny - 1) * 6, nx * ny);
    const auto base = list->_VtxCurrentIdx;
    for (int j = 0; j < ny; ++j)
        for (int i = 0; i < nx; ++i) list->PrimWriteVtx({xs[i], ys[j]}, white, color.fade(alphaAt(xs[i], ys[j])).u32());
    for (int j = 0; j + 1 < ny; ++j) {
        for (int i = 0; i + 1 < nx; ++i) {
            const auto v = base + static_cast<unsigned>(j * nx + i);
            for (const unsigned at : {v, v + 1, v + nx + 1, v, v + nx + 1, v + nx}) list->PrimWriteIdx(static_cast<ImDrawIdx>(at));
        }
    }
    list->PopTexture();
}

void gradientV(ImDrawList* list, const Rect& r, Color top, Color bottom) {
    list->AddRectFilledMultiColor(r.min(), r.max(), top.u32(), top.u32(), bottom.u32(), bottom.u32());
}
void gradientH(ImDrawList* list, const Rect& r, Color left, Color right) {
    list->AddRectFilledMultiColor(r.min(), r.max(), left.u32(), right.u32(), right.u32(), left.u32());
}

void cornerOutside(ImDrawList* list, float x, float y, float r, int corner, Color color) {
    // The box minus a quarter disc, as a fan from the corner that stays filled.
    const ImVec2 corners[]{{x, y}, {x + r, y}, {x + r, y + r}, {x, y + r}};
    const ImVec2 center = corners[(corner + 2) % 4];
    constexpr int steps = 24;
    const float start = (static_cast<float>(corner) + 2.0f) * IM_PI * 0.5f; // From the center toward that corner.
    const ImU32 solid = color.u32(), clear = color.fade(0).u32();
    const float soft = 0.5f / currentScale;
    list->PushTexture(ImGui::GetIO().Fonts->TexRef);
    const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
    list->PrimReserve(steps * 9, (steps + 1) * 2 + 1);
    const auto base = list->_VtxCurrentIdx;
    list->PrimWriteVtx(corners[corner], white, solid);
    for (int i = 0; i <= steps; ++i) {
        const float angle = start + IM_PI * 0.5f * static_cast<float>(i) / steps;
        const float c = std::cos(angle), s = std::sin(angle);
        list->PrimWriteVtx({center.x + c * (r + soft), center.y + s * (r + soft)}, white, solid);
        list->PrimWriteVtx({center.x + c * (r - soft), center.y + s * (r - soft)}, white, clear);
    }
    for (int i = 0; i < steps; ++i) {
        const auto v = base + 1 + static_cast<unsigned>(i) * 2;
        for (const unsigned at : {base, v, v + 2, v, v + 1, v + 3, v, v + 3, v + 2}) list->PrimWriteIdx(static_cast<ImDrawIdx>(at));
    }
    list->PopTexture();
}

void image(ImDrawList* list, ImTextureID texture, const Rect& r, ImVec2 uv0, ImVec2 uv1, float radius, Color tint) {
    list->AddImageRounded(texture, r.min(), r.max(), uv0, uv1, tint.u32(), std::min(radius, std::min(r.w, r.h) * 0.5f));
}

void imageCover(ImDrawList* list, ImTextureID texture, ImVec2 size, const Rect& r, float radius, float anchorY, Color tint) {
    const float zoom = std::max(r.w / size.x, r.h / size.y);
    const float u = r.w / (size.x * zoom), v = r.h / (size.y * zoom);
    const float u0 = (1 - u) * 0.5f, v0 = (1 - v) * anchorY;
    image(list, texture, r, {u0, v0}, {u0 + u, v0 + v}, radius, tint);
}

void gradientBall(ImDrawList* list, float cx, float cy, float radius, const std::array<Color, 3>& colors) {
    const int from = list->VtxBuffer.Size;
    list->AddCircleFilled({cx, cy}, radius, IM_COL32_WHITE, 72);
    // The fan has no points inside, so the bands between the colors get their own.
    const int until = list->VtxBuffer.Size;
    const auto shade = [&](ImVec2 p) {
        const float t = std::clamp((((p.x - cx) + (p.y - cy)) / radius + 2) / 4, 0.0f, 1.0f);
        return t < 0.55f ? lerp(colors[0], colors[1], t / 0.55f) : lerp(colors[1], colors[2], (t - 0.55f) / 0.45f);
    };
    for (int i = from; i < until; ++i) {
        auto& v = list->VtxBuffer[i];
        v.col = (shade(v.pos).u32() & 0x00ffffffu) | (v.col & 0xff000000u);
    }
    constexpr int around = 72, rings = 12;
    list->PrimReserve(around * rings * 6, (around + 1) * (rings + 1));
    const auto base = list->_VtxCurrentIdx;
    for (int i = 0; i <= rings; ++i)
        for (int k = 0; k <= around; ++k) {
            const float a = static_cast<float>(k) / around * 2 * IM_PI, r = (radius - 0.5f) * static_cast<float>(i) / rings;
            const ImVec2 at{cx + std::cos(a) * r, cy + std::sin(a) * r};
            list->PrimWriteVtx(at, list->_Data->TexUvWhitePixel, shade(at).u32());
        }
    for (int i = 0; i < rings; ++i)
        for (int k = 0; k < around; ++k) {
            const auto a = base + static_cast<unsigned>(i * (around + 1) + k), b = a + around + 1;
            for (const unsigned v : {a, a + 1, b + 1, a, b + 1, b}) list->PrimWriteIdx(static_cast<ImDrawIdx>(v));
        }
}
void panel(ImDrawList* list, const Rect& r, float radius) {
    shadow(list, r, 24, 60, -24, {0, 0, 0, 0.55f}, radius);
    fill(list, r, theme.surface, radius);
    ring(list, r, theme.line, radius);
}

namespace {
// Text areas draw into a list of their own, which has to move with the group around them.
struct Inner { ImDrawList *around, *own; int at; };
std::vector<Inner> inners;

void change(ImDrawList* list, int first, float amount, ImVec2 origin, ImVec2 shift, float alpha) {
    for (int i = first; i < list->VtxBuffer.Size; ++i) {
        auto& v = list->VtxBuffer[i];
        v.pos = {origin.x + (v.pos.x - origin.x) * amount + shift.x, origin.y + (v.pos.y - origin.y) * amount + shift.y};
        if (alpha < 1) {
            const auto a = static_cast<float>(v.col >> IM_COL32_A_SHIFT) * std::max(alpha, 0.0f);
            v.col = (v.col & ~IM_COL32_A_MASK) | (static_cast<ImU32>(a + 0.5f) << IM_COL32_A_SHIFT);
        }
    }
}
} // namespace

void moveClips(ImDrawList* list, float amount, ImVec2 origin, ImVec2 shift) {
    for (auto& command : list->CmdBuffer) {
        auto& c = command.ClipRect;
        c = {origin.x + (c.x - origin.x) * amount + shift.x, origin.y + (c.y - origin.y) * amount + shift.y,
             origin.x + (c.z - origin.x) * amount + shift.x, origin.y + (c.w - origin.y) * amount + shift.y};
    }
}

namespace {
std::deque<float> opacities; // Read when the frame is drawn, and thrown away when the next one starts.
}
Group::Group(ImDrawList* target, bool whole) : list(target), first(target->VtxBuffer.Size) {
    if (!whole) return;
    opacity = &opacities.emplace_back(1.0f);
    list->AddCallback(wholeBegin, opacity);
}
void Group::end(float amount, ImVec2 origin, ImVec2 shift, float alpha) const {
    if (opacity) {
        *opacity = std::clamp(alpha, 0.0f, 1.0f);
        list->AddCallback(wholeEnd, opacity);
        list->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
    }
    if (amount == 1 && shift.x == 0 && shift.y == 0 && alpha >= 1) return;
    change(list, first, amount, origin, shift, opacity ? 1.0f : alpha);
    for (const auto& inner : inners)
        if (inner.around == list && inner.at >= first) {
            change(inner.own, 0, amount, origin, shift, alpha);
            moveClips(inner.own, amount, origin, shift);
        }
}

// ----- Motion ------------------------------------------------------------------------------------
bool still = false;
Playback playback;

namespace {
struct Motion {
    float value = 0, velocity = 0;        // spring
    float from = 0, to = 0;               // tween
    double start = 0;
    int seen = -1;
};
std::unordered_map<Id, Motion> motions;
bool anyMoving = false, wasMoving = false;
} // namespace

Id id(std::string_view name) { return ImGui::GetID(name.data(), name.data() + name.size()); }
Id id(Id parent, std::string_view name) { return ImHashStr(name.data(), name.size(), parent); }
Id id(Id parent, int index) { return ImHashData(&index, sizeof(index), parent); }

double now() { return playback.on ? playback.clock : ImGui::GetTime(); }
float dt() { return std::min(ImGui::GetIO().DeltaTime, 0.05f); }

float bezier(float t, float x1, float y1, float x2, float y2) {
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    const auto at = [](float s, float a, float b) { return ((1 - 3 * b + 3 * a) * s + (3 * b - 6 * a)) * s * s + 3 * a * s; };
    float low = 0, high = 1, s = t;
    for (int i = 0; i < 22; ++i) {
        const float x = at(s, x1, x2);
        if (std::abs(x - t) < 1e-5f) break;
        (x < t ? low : high) = s;
        s = (low + high) * 0.5f;
    }
    return at(s, y1, y2);
}
float ease(float t) { return bezier(t, 0.22f, 1, 0.36f, 1); }

float tween(Id key, float target, float seconds, Curve curve, float from) {
    auto [it, fresh] = motions.try_emplace(key);
    Motion& m = it->second;
    // A control that comes back after being away starts where it should be, not where it left off.
    if (fresh || m.seen < ImGui::GetFrameCount() - 2) {
        m = {};
        m.from = m.to = m.value = std::isnan(from) ? target : from;
        m.start = now() - 100;
    }
    m.seen = ImGui::GetFrameCount();
    if (still) return m.from = m.to = m.value = target;
    if (target != m.to) {
        m.from = m.value;
        m.to = target;
        m.start = now();
    }
    const float t = static_cast<float>((now() - m.start) / std::max(seconds, 1e-4f));
    if (t < 1) anyMoving = true;
    return m.value = t >= 1 ? m.to : m.from + (m.to - m.from) * bezier(t, curve.x1, curve.y1, curve.x2, curve.y2);
}

float spring(Id key, float target, float stiffness, float damping, float from) {
    auto [it, fresh] = motions.try_emplace(key);
    Motion& m = it->second;
    if (fresh || m.seen < ImGui::GetFrameCount() - 2) {
        m = {};
        m.value = std::isnan(from) ? target : from;
    }
    const bool stepped = m.seen == ImGui::GetFrameCount();
    m.seen = ImGui::GetFrameCount();
    if (still) {
        m.velocity = 0;
        return m.value = target;
    }
    if (!stepped) {
        const float range = std::max(std::abs(target - m.value), 1e-6f);
        constexpr int steps = 8;
        const float h = dt() / steps;
        for (int i = 0; i < steps; ++i) {
            m.velocity += (stiffness * (target - m.value) - damping * m.velocity) * h;
            m.value += m.velocity * h;
        }
        if (range < 0.0005f * std::max(1.0f, std::abs(target)) && std::abs(m.velocity) < 0.01f) {
            m.value = target;
            m.velocity = 0;
        } else {
            anyMoving = true;
        }
    }
    return m.value;
}

Shown presence(Id key, bool on, float leave, float stiffness, float damping, bool startShown) {
    struct State { bool on = false; float value = 0, velocity = 0, from = 0; double left = 0; int seen = -10; };
    static std::unordered_map<Id, State> states;
    State& s = states[key];
    const int frame = ImGui::GetFrameCount();
    if (s.seen < frame - 2) {
        s = {};
        if (startShown && on) s.value = 1;
    }
    s.seen = frame;
    if (on != s.on) {
        s.on = on;
        s.velocity = 0;
        s.from = s.value;
        s.left = now();
    }
    if (still) s.value = on ? 1.0f : 0.0f;
    else if (on) {
        for (int i = 0; i < 8; ++i) {
            s.velocity += (stiffness * (1 - s.value) - damping * s.velocity) * dt() / 8;
            s.value += s.velocity * dt() / 8;
        }
        if (std::abs(1 - s.value) < 0.0005f && std::abs(s.velocity) < 0.01f) s.value = 1;
        else anyMoving = true;
    } else if (s.value > 0) {
        const float t = static_cast<float>((now() - s.left) / std::max(leave, 1e-4f));
        s.value = t >= 1 ? 0 : s.from * (1 - bezier(t, 0, 0, 0.58f, 1));
        anyMoving = true;
    }
    return {on || s.value > 0, !on, s.value};
}

void resetMotion(Id key) { motions.erase(key); }
float motionNow(Id key) {
    const auto it = motions.find(key);
    return it == motions.end() ? 0 : it->second.value;
}
bool moving() { return wasMoving; }

// ----- Setup -------------------------------------------------------------------------------------
namespace {

struct Art { std::vector<std::pair<float, unsigned>> sizes; ImVec2 size; };
std::array<Art, 2> art;
std::vector<Named> named, namedBefore;
ImGuiID patchedEvents = 0;

// Runs at the start of ImGui's frame, after the window backend filled in its values in physical pixels.
void beforeFrame(ImGuiContext* context, ImGuiContextHook*) {
    opacities.clear();
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsKeyPressed(ImGuiKey_Tab, false)) returnFocus(0);
    ImGuiContext& g = *context;
    ImGuiIO& io = g.IO;
    // Below the design's smallest size everything is drawn smaller instead of falling apart.
    currentScale = baseScale;
    if (io.DisplaySize.x > 1 && io.DisplaySize.y > 1)
        currentScale = std::min({baseScale, io.DisplaySize.x / 1240, io.DisplaySize.y / 700});
    io.DisplaySize = {io.DisplaySize.x / currentScale, io.DisplaySize.y / currentScale};
    io.DisplayFramebufferScale = {currentScale, currentScale};
    if (playback.on) {
        g.InputEventsQueue.clear();
        io.DeltaTime = playback.step;
        playback.clock += playback.step;
        io.AddFocusEvent(true);
        io.AddMousePosEvent(playback.mouse.x, playback.mouse.y);
        for (const auto& event : std::exchange(playback.events, {})) event();
    } else {
        for (auto& event : g.InputEventsQueue) {
            if (event.Type != ImGuiInputEventType_MousePos || event.EventId < patchedEvents) continue;
            if (event.MousePos.PosX > -FLT_MAX * 0.5f) {
                event.MousePos.PosX /= currentScale;
                event.MousePos.PosY /= currentScale;
            }
        }
    }
    patchedEvents = g.InputEventsNextEventId;
    wasMoving = std::exchange(anyMoving, false);
    std::swap(named, namedBefore);
    inners.clear();
    named.clear();
}

} // namespace

void setup() {
    auto& io = ImGui::GetIO();
    io.Fonts->TexGlyphPadding = 2;
    faces[0] = addFont("Geist-Regular", 772, -228, 16, true);
    faces[1] = addFont("Geist-Medium", 772, -228, 16, true);
    faces[2] = addFont("Geist-SemiBold", 772, -228, 16, true);
    faces[3] = addFont("InstrumentSerif-Italic", 772, -228, 16, true);
    int face = 0;
    for (const char* name : {"Geist-Regular", "Geist-Medium", "Geist-SemiBold", "InstrumentSerif-Italic"}) {
        greyFaces[face] = addFont(name, 772, -228, 16, true, 1);
        brightFaces[face++] = addFont(name, 772, -228, 16, true, 2);
    }
    icons = addFont("Icons", 1000, 0, 16, false);
    // ImGui draws its own text fields, so their line height is part of the font.
    // Its fields know no kerning either, so their letters are set a little closer.
    input13 = addFont("Geist-Regular", 990, -395, 18, true, 2, -0.2f);      // 18 / 13
    input14 = addFont("Geist-Regular", 1030, -399, 20, true, 2, -0.2f);      // 20 / 14
    input16 = addFont("Geist-Regular", 960, -415, 22, true, 2, -0.2f);      // 22 / 16
    inputRelaxed = addFont("Geist-Regular", 1176, -467, 23, true, 2, -0.2f); // 23 / 14
    io.FontDefault = faces[0];
    const auto pairs = readFile(assets / "fonts" / "kerning.bin");
    kerning.resize(pairs.size() / 2);
    std::memcpy(kerning.data(), pairs.data(), kerning.size() * 2);

    auto& style = ImGui::GetStyle();
    style = {};
    style.WindowPadding = style.FramePadding = style.ItemSpacing = style.ItemInnerSpacing = {0, 0};
    style.WindowBorderSize = style.ChildBorderSize = style.PopupBorderSize = style.FrameBorderSize = 0;
    style.WindowMinSize = {1, 1};
    style.ScrollbarSize = 8;
    style.ScrollbarRounding = 4;
    style.DisabledAlpha = 0.4f;
    io.ConfigNavCaptureKeyboard = false;
    io.ConfigInputTextCursorBlink = true;
    io.MouseDoubleClickTime = 0.3f;

    ImGuiContextHook hook;
    hook.Type = ImGuiContextHookType_NewFramePre;
    hook.Callback = beforeFrame;
    ImGui::AddContextHook(ImGui::GetCurrentContext(), &hook);
}

void setScale(float value) { currentScale = baseScale = value > 0 ? value : 1; }
float scale() { return currentScale; }
ImVec2 screen() { return ImGui::GetIO().DisplaySize; }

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

unsigned artTexture(int index, ImVec2* size, float shownWidth) {
    Art& a = art[static_cast<std::size_t>(index)];
    static bool missing = false; // Her picture is optional.
    if (index == 1 && missing) return 0;
    if (a.sizes.empty()) {
        const auto bytes = readFile(assets / "art" / (index == 0 ? "hills.png" : "cissia.png"));
        if (index == 1 && bytes.empty()) {
            missing = true;
            return 0;
        }
        int w = 0, h = 0, channels = 0;
        auto* pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()), &w, &h, &channels, 4);
        if (!pixels) throw std::runtime_error("Could not read the interface art");
        a.size = {static_cast<float>(w), static_cast<float>(h)};
        std::vector<unsigned char> now(pixels, pixels + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
        stbi_image_free(pixels);
        a.sizes.push_back({static_cast<float>(w), uploadTexture(now.data(), w, h)});
        // ImGui reads only the full picture, so small versions of the portrait are pictures of their own.
        while (index == 1 && w > 64) {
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
            a.sizes.push_back({static_cast<float>(w), uploadTexture(now.data(), w, h)});
        }
    }
    if (size) *size = a.size;
    unsigned best = a.sizes.front().second;
    if (shownWidth > 0)
        for (const auto& [width, texture] : a.sizes)
            if (width >= shownWidth * currentScale) best = texture;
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

// ----- Layers ------------------------------------------------------------------------------------
ImDrawList* beginLayer(const char* name, const Rect& r, bool input) {
    ImGui::GetCurrentContext()->DrawListSharedData.InitialFringeScale = 1 / currentScale;
    ImGui::SetNextWindowPos(r.min());
    ImGui::SetNextWindowSize({std::max(r.w, 1.0f), std::max(r.h, 1.0f)});
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoScrollWithMouse |
                             ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing;
    if (!input) flags |= ImGuiWindowFlags_NoInputs;
    ImGui::Begin(name, nullptr, flags);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImGui::PushClipRect({-100, -100}, {screen().x + 100, screen().y + 100}, false); // Shadows reach outside.
    return ImGui::GetWindowDrawList();
}
void endLayer() {
    ImGui::PopClipRect();
    ImGui::End();
}

Id returned = 0; // The control a menu was closed from with Escape. It shows the keyboard's ring until the next press.
void returnFocus(Id key) { returned = key; }
Hit hit(Id key, const Rect& r, std::string_view label, bool enabled, ImGuiButtonFlags flags) {
    Hit result;
    const ImRect box(r.min(), r.max());
    if (!label.empty()) named.push_back({std::string(label), r});
    if (!enabled) ImGui::BeginDisabled();
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha);
    if (ImGui::ItemAdd(box, key, nullptr, ImGuiItemFlags_None)) {
        result.clicked = ImGui::ButtonBehavior(box, key, &result.hovered, &result.held, flags);
        ImGuiContext& g = *ImGui::GetCurrentContext();
        result.focused = ((g.NavId == key && g.NavCursorVisible) || returned == key) && enabled;
        result.doubleClicked = result.hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        if (result.hovered && enabled) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImGui::PopStyleVar();
    if (!enabled) {
        ImGui::EndDisabled();
        result = {};
    }
    return result;
}

void focusRing(const Rect& r, float radius) { outline(ImGui::GetWindowDrawList(), r, theme.a, radius, 2, 2); }

bool pointerIn(const Rect& r) {
    return ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
           ImGui::IsMouseHoveringRect(r.min(), r.max());
}

namespace {
struct Tip { Id key = 0; Rect box; std::string text; int side = 0; double since = 0; int seen = 0; };
Tip shownTip;
} // namespace

void tip(const Hit& state, Id key, const Rect& r, std::string_view value, int side) {
    if (!(state.hovered || state.focused)) return;
    if (shownTip.key != key || shownTip.seen < ImGui::GetFrameCount() - 1) shownTip = {key, r, std::string(value), side, now()};
    shownTip.box = r;
    shownTip.text = value;
    shownTip.seen = ImGui::GetFrameCount();
}

void drawTips() {
    const bool wanted = shownTip.key && shownTip.seen >= ImGui::GetFrameCount() && now() - shownTip.since >= 0.35;
    if (!shownTip.key) return;
    const float t = tween(id(shownTip.key, "tip"), wanted ? 1.0f : 0.0f, 0.16f, {}, 0);
    if (t <= 0) return;
    const float w = textWidth(shownTip.text, medium12) + 20, h = 5 + 5 + 18;
    const Rect& a = shownTip.box;
    Rect box{a.cx() - w * 0.5f, a.b() + 8 - 4 * (1 - t), w, h};
    if (shownTip.side == 1) box.y = a.y - 8 - h - 4 * (1 - t);
    if (shownTip.side == 2) box = {a.r() + 10 - 4 * (1 - t), a.cy() - h * 0.5f, w, h};
    auto* list = beginLayer("##tip", box, false);
    fill(list, box, theme.fg.fade(t), 9);
    textIn(list, box, shownTip.text, medium12, theme.bg.fade(t), Align::Center);
    endLayer();
}

// ----- Scrolling ---------------------------------------------------------------------------------
namespace {
struct ScrollState { float offset = 0, target = 0, content = 0, grab = -1; int seen = -1; bool fades = false; };
std::unordered_map<Id, ScrollState> scrolls;
} // namespace

bool reachesBottom(const Rect& box) { return std::abs(ImGui::GetWindowPos().y + ImGui::GetWindowSize().y - box.b()) < 2; }

Scroll beginScroll(Id key, const Rect& box) {
    ScrollState& s = scrolls[key];
    if (s.seen < ImGui::GetFrameCount() - 2 && s.seen >= 0) s.offset = s.target = 0;
    s.seen = ImGui::GetFrameCount();
    const float limit = std::max(0.0f, s.content - box.h);
    auto& io = ImGui::GetIO();
    if (pointerIn(box) && io.MouseWheel != 0 && !io.KeyCtrl) {
        s.target = std::clamp(s.target - io.MouseWheel * 100, 0.0f, limit);
        io.MouseWheel = 0;
    }
    s.target = std::clamp(s.target, 0.0f, limit);
    if (still) s.offset = s.target;
    else {
        s.offset += (s.target - s.offset) * (1 - std::exp(-dt() * 18));
        if (std::abs(s.target - s.offset) < 0.3f) s.offset = s.target;
    }
    // A panel's bottom corners are round. Nothing scrolls into its last pixels, which the fade covers anyway.
    ImGui::PushClipRect(box.min(), {box.r(), box.b() - (s.fades && reachesBottom(box) ? 3.0f : 0.0f)}, true);
    return {key, box, box.y - std::round(s.offset * currentScale) / currentScale, limit > 0.5f ? 10.0f : 0.0f, &s.offset};
}

void endScroll(const Scroll& scroll, float contentEnd, float fadeHeight, Color fadeColor) {
    ScrollState& s = scrolls[scroll.id];
    s.content = contentEnd - scroll.y;
    s.fades = fadeHeight > 0;
    const Rect& box = scroll.box;
    auto* list = ImGui::GetWindowDrawList();
    // Bring the control that has the keyboard into view.
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.NavCursorVisible && g.NavWindow == g.CurrentWindow && g.NavId && g.NavIdIsAlive && g.NavJustMovedToId == g.NavId) {
        const ImRect rect = ImGui::WindowRectRelToAbs(g.NavWindow, g.NavWindow->NavRectRel[0]);
        if (rect.GetCenter().x > box.x && rect.GetCenter().x < box.r()) {
            if (rect.Min.y < box.y + 8) s.target += rect.Min.y - box.y - 8;
            if (rect.Max.y > box.b() - 36) s.target += rect.Max.y - box.b() + 36;
        }
    }
    if (fadeHeight > 0) {
        // Panels have round bottom corners, so the fade narrows with them.
        const bool atBottom = reachesBottom(box);
        constexpr float round = 28;
        for (float y = 0; y < fadeHeight; ++y) {
            const float below = std::max(0.0f, round - (fadeHeight - y - 0.5f));
            const float inset = atBottom ? round - std::sqrt(std::max(0.0f, round * round - below * below)) + 1 : 0;
            fill(list, {box.x + inset, box.b() - fadeHeight + y, box.w - 2 * inset, 1}, fadeColor.fade((y + 0.5f) / fadeHeight), 0);
        }
        if (atBottom) { // The panel's own edge stays in front.
            ImGui::PushClipRect({box.x, box.b() - fadeHeight}, box.max(), true);
            ring(list, {box.x, box.y - round, box.w, box.h + round}, theme.line, round);
            ImGui::PopClipRect();
        }
    }
    const float limit = s.content - box.h;
    if (limit > 0.5f) {
        // The browser's thin scrollbar: a track of 11 pixels with a 6 pixel bar.
        const Rect track{box.r() - 11, box.y, 11, box.h};
        constexpr float arrow = 12; // Each end keeps room for the browser's little arrow.
        const float length = std::max(18.0f, (box.h - 2 * arrow) * box.h / s.content), way = box.h - 2 * arrow - length;
        const Rect bar{track.x, box.y + arrow + way * (s.offset / limit), 11, length};
        const Hit h = hit(id(scroll.id, "bar"), bar, {}, true, ImGuiButtonFlags_NoNavFocus);
        if (h.held) {
            const float y = ImGui::GetIO().MousePos.y;
            if (s.grab < 0) s.grab = y - bar.y;
            s.offset = s.target = std::clamp((y - s.grab - box.y - arrow) / std::max(way, 1.0f), 0.0f, 1.0f) * limit;
        } else {
            s.grab = -1;
        }
        // Its ends are round, and cut off where the panel's own corner is.
        const auto window = ImGui::GetCurrentWindow();
        const bool upper = std::abs(window->Pos.y - box.y) < 2, lower = std::abs(window->Pos.y + window->Size.y - box.b()) < 2;
        const auto corner = [](float radius, float in) { return in >= radius ? 0 : radius - std::sqrt(std::max(0.0f, radius * radius - (radius - in) * (radius - in))); };
        constexpr int steps = 8;
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i <= steps; ++i) {
                const float along = 6 * static_cast<float>(side ? steps - i : i) / steps, x = bar.x + 2.5f + along;
                const float end = corner(3, std::min(along, 6 - along)), cut = corner(28, box.r() - x);
                list->PathLineTo({x, side ? std::min(bar.b() - end, lower ? box.b() - cut : box.b()) : std::max(bar.y + end, upper ? box.y + cut : box.y)});
            }
        list->PathFillConvex(theme.controlHover.u32());
        const float middle = bar.x + 5.5f;
        if (!upper) list->AddTriangleFilled({middle, box.y + 4}, {middle + 3, box.y + 8}, {middle - 3, box.y + 8}, theme.controlHover.u32());
        if (!lower) list->AddTriangleFilled({middle, box.b() - 4}, {middle - 3, box.b() - 8}, {middle + 3, box.b() - 8}, theme.controlHover.u32());
    }
    ImGui::PopClipRect();
}

void scrollTo(Id key, float offset, bool smooth) {
    ScrollState& s = scrolls[key];
    s.target = offset;
    if (!smooth) s.offset = offset;
}

// ----- Text fields -------------------------------------------------------------------------------
namespace {
void pushFieldStyle(Color color, float selection) {
    const Color clear{0, 0, 0, 0};
    for (const auto which : {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive, ImGuiCol_NavCursor, ImGuiCol_ChildBg, ImGuiCol_ScrollbarBg})
        ImGui::PushStyleColor(which, clear.u32());
    ImGui::PushStyleColor(ImGuiCol_Text, color.u32());
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, theme.a.fade(selection).u32());
    ImGui::PushStyleColor(ImGuiCol_InputTextCursor, color.u32());
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, theme.controlHover.u32());
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, theme.controlHover.u32());
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, theme.controlHover.u32());
}
constexpr int fieldColors = 12;
} // namespace

bool inputLine(Id key, const Rect& r, char* buffer, std::size_t size, std::string_view placeholder, const Type& type,
               ImGuiInputTextFlags flags, Align align, bool focus, Color color) {
    if (!placeholder.empty()) named.push_back({std::string(placeholder), r});
    if (color.r < 0) color = theme.fg;
    ImFont* font = inputFont(type.size);
    const float line = type.size < 13.5f ? 18.0f : type.size < 15 ? 20.0f : 22.0f;
    ImGui::PushFont(font, line);
    const bool hidden = (flags & ImGuiInputTextFlags_Password) != 0;
    pushFieldStyle(color, hidden ? 0.55f : 1);
    ImGui::PushID(static_cast<int>(key));
    float x = r.x, width = r.w;
    if (align != Align::Left) { // ImGui only aligns left, so the field itself moves.
        constexpr float caret = 2; // Room for it behind the last letter.
        const float w = ImGui::CalcTextSize(buffer).x;
        x = align == Align::Right ? std::max(r.x, r.r() - w) : std::max(r.x, r.x + (r.w - w - caret) * 0.5f);
        width = r.r() - x + (align == Align::Right ? caret : 0);
    }
    ImGui::SetCursorScreenPos({x, r.y});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, (r.h - line) * 0.5f});
    ImGui::SetNextItemWidth(width);
    if (focus) ImGui::SetKeyboardFocusHere();
    const bool changed = ImGui::InputText("##field", buffer, size, flags);
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    if (const auto* state = ImGui::GetInputTextState(ImGui::GetItemID()); state && !hidden && ImGui::IsItemActive() && state->HasSelection()) {
        // Selected letters are dark on the accent. ImGui only colours what is behind them.
        const int length = static_cast<int>(std::strlen(buffer)), a = state->GetSelectionStart(), b = state->GetSelectionEnd();
        const char *first = buffer + std::clamp(std::min(a, b), 0, length), *last = buffer + std::clamp(std::max(a, b), 0, length);
        const float left = x - state->Scroll.x + ImGui::CalcTextSize(buffer, first).x, top = r.y + (r.h - line) * 0.5f;
        auto* list = ImGui::GetWindowDrawList();
        list->PushClipRect({x, r.y}, {x + width, r.b()}, true);
        list->AddRectFilled({left, top}, {left + ImGui::CalcTextSize(first, last).x, top + line}, theme.a.u32());
        list->AddText({left, top}, theme.onA.u32(), first, last);
        list->PopClipRect();
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    ImGui::PopStyleColor(fieldColors);
    ImGui::PopFont();
    if (!buffer[0] && !placeholder.empty()) textIn(ImGui::GetWindowDrawList(), r, placeholder, type, theme.dim, align);
    return changed;
}

bool inputArea(Id key, const Rect& r, char* buffer, std::size_t size, std::string_view placeholder, float textSize, float padding) {
    if (!placeholder.empty()) named.push_back({std::string(placeholder), r});
    ImGui::PushFont(inputRelaxed, textSize * 23 / 14);
    pushFieldStyle(theme.fg, 0.55f);
    ImGui::PushID(static_cast<int>(key));
    ImGui::SetCursorScreenPos(r.min());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {padding, padding});
    const bool changed = ImGui::InputTextMultiline("##area", buffer, size, {r.w, r.h}, ImGuiInputTextFlags_WordWrap);
    if (const auto& children = ImGui::GetCurrentWindow()->DC.ChildWindows; !children.empty())
        inners.push_back({ImGui::GetWindowDrawList(), children.back()->DrawList, ImGui::GetWindowDrawList()->VtxBuffer.Size});
    ImGui::PopStyleVar();
    ImGui::PopID();
    ImGui::PopStyleColor(fieldColors);
    ImGui::PopFont();
    if (!buffer[0] && !placeholder.empty())
        textIn(ImGui::GetWindowDrawList(), {r.x + 20, r.y + 20, r.w - 40, 23}, placeholder, {Face::Regular, 14, 23}, theme.dim);
    return changed;
}

const std::vector<Named>& controls() { return namedBefore; }

} // namespace ui
