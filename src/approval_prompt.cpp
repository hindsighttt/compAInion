// The window that asks before she changes files, runs commands or uses other apps. Drawn with Direct2D into two
// layered windows: the prompt itself, and behind it its shadow, which lets the mouse through. On macOS, src/mac has the
// window and the drawing functions.

#include "approval_prompt.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#endif

#include "files.hpp"
#include "json_reader.hpp"
#include "ui/icons.hpp"
#ifdef _WIN32
#include "overlay_drawing.hpp"
#include "wide_text.hpp"

#include <d2d1.h>
#include <dwrite_3.h>
#include <windowsx.h>
#include <wrl/client.h>
#else
#include "mac/approval_text.hpp"
#include "mac/approval_window.hpp"

#include <condition_variable>
#include <unistd.h>
#endif

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <iostream>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>

namespace waifu {
namespace {

#ifdef _WIN32
using Microsoft::WRL::ComPtr;
using TextLayout = ComPtr<IDWriteTextLayout>;
using Point = D2D1_POINT_2F;

void insist(HRESULT result, const char* what) {
    if (FAILED(result)) throw std::runtime_error(std::string(what) + " (" + std::to_string(static_cast<unsigned long>(result)) + ")");
}
#else
using namespace mac::approval;
using DWORD = unsigned int;
using LONG = long;
using UINT32 = std::uint32_t;
using RECT = PixelRect;
using POINT = PixelPoint;
using LayeredBitmap = Bitmap;
struct Point {
    float x = 0, y = 0;
};
#endif

float bezier(float t, float x1, float y1, float x2, float y2) {
    const auto at = [](float s, float a, float b) { return 3 * (1 - s) * (1 - s) * s * a + 3 * (1 - s) * s * s * b + s * s * s; };
    float low = 0.0f, high = 1.0f;
    for (int i = 0; i < 20; ++i) {
        const float middle = (low + high) * 0.5f;
        (at(middle, x1, x2) < t ? low : high) = middle;
    }
    return at((low + high) * 0.5f, y1, y2);
}

// ----- The request ---------------------------------------------------------------------------------

struct Request {
    enum class Block { None, Diff, Code, Text, Values };
    using Pairs = std::vector<std::pair<std::wstring, std::wstring>>;
    std::string id;
    DWORD process = 0; // Who asks. Without it nobody waits for the answer.
    std::wstring title, before, main, caution, allow;
    Pairs facts, values;
    Block block = Block::None;
    std::wstring text;
};

struct Message {
    Request request;
    std::string closed; // "yes" or "no" when answered on the phone, "cancelled" otherwise. Empty while it is open.
};

std::optional<Message> readMessage(std::string_view contents) {
    using Kind = Json::Kind;
    const auto root = JsonReader(contents).read();
    if (!root) return std::nullopt;
    const auto text = [](const Json& from, std::string_view name) {
        const auto* found = from.find(name, Kind::Text);
        return found ? found->text : std::string();
    };
    const auto pairs = [](const Json* list) {
        Request::Pairs out;
        if (list) for (const auto& [unused, pair] : list->items)
            if (pair.kind == Kind::List && pair.items.size() == 2) out.emplace_back(wide(pair.items[0].second.text), wide(pair.items[1].second.text));
        return out;
    };
    Message message;
    auto& request = message.request;
    request.id = text(*root, "id");
    if (request.id.empty() || request.id.find_first_of(" \r\n\t") != std::string::npos) return std::nullopt;
    if (message.closed = text(*root, "closed"); !message.closed.empty()) return message;
    if (const auto* process = root->find("process", Kind::Number))
        std::from_chars(process->text.data(), process->text.data() + process->text.size(), request.process);
    request.title = wide(text(*root, "title"));
    request.allow = wide(text(*root, "allow"));
    request.caution = wide(text(*root, "caution"));
    request.facts = pairs(root->find("facts", Kind::List));
    if (const auto* target = root->find("target", Kind::List); target && target->items.size() == 2) {
        request.before = wide(target->items[0].second.text);
        request.main = wide(target->items[1].second.text);
    }
    if (const auto* block = root->find("block", Kind::Object)) {
        const auto type = text(*block, "type");
        using enum Request::Block;
        request.block = type == "diff" ? Diff : type == "code" ? Code : type == "text" ? Text : type == "values" ? Values : None;
        // A kind this version doesn't know can't be shown, so the question isn't asked here.
        if (request.block == None) return std::nullopt;
        request.text = wide(text(*block, "text"));
        request.values = pairs(block->find("values", Kind::List));
    }
    if (request.title.empty() || request.allow.empty()) return std::nullopt;
    return message;
}

// ----- Drawing -------------------------------------------------------------------------------------

#ifdef _WIN32
enum class Face { Regular, Medium, Mono, Icons };
#endif
enum class Ink { Text, Dim, Added, Removed, Caution, CautionIcon, Good, OnLight, OnAccent };

#ifdef _WIN32
struct Font {
    ComPtr<IDWriteTextFormat> format;
    float line = 0.0f;
};

class Fonts {
public:
    explicit Fonts(const std::filesystem::path& folder) {
        insist(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory5), reinterpret_cast<IUnknown**>(factory_.GetAddressOf())),
               "Could not start DirectWrite");
        regular_ = load(folder / "Geist-Regular.ttf");
        medium_ = load(folder / "Geist-Medium.ttf");
        icons_ = load(folder / "Icons.ttf");
    }

    Font font(Face face, float size, float line) const {
        const auto& own = face == Face::Regular ? regular_ : face == Face::Medium ? medium_ : icons_;
        const bool found = face != Face::Mono && own;
        const wchar_t* family = face == Face::Mono ? L"Consolas" : !found ? L"Segoe UI" : face == Face::Icons ? L"compAInion Icons" : L"Geist";
        ComPtr<IDWriteFontCollection> collection;
        if (found) collection = own;
        else insist(factory_->GetSystemFontCollection(&collection), "Could not read the fonts");
        Font out;
        out.line = line;
        const auto weight = face == Face::Medium && !found ? DWRITE_FONT_WEIGHT_MEDIUM : DWRITE_FONT_WEIGHT_NORMAL;
        insist(factory_->CreateTextFormat(family, collection.Get(), weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &out.format),
               "Could not use a font");
        // Centers the letters in the line, as browsers do.
        float ascent = 0.9f, descent = 0.25f;
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(collection->FindFamilyName(family, &index, &exists)) && exists) {
            ComPtr<IDWriteFontFamily> members;
            ComPtr<IDWriteFont> member;
            if (SUCCEEDED(collection->GetFontFamily(index, &members)) &&
                SUCCEEDED(members->GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &member))) {
                DWRITE_FONT_METRICS metrics{};
                member->GetMetrics(&metrics);
                ascent = static_cast<float>(metrics.ascent) / metrics.designUnitsPerEm;
                descent = static_cast<float>(metrics.descent) / metrics.designUnitsPerEm;
            }
        }
        insist(out.format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, line, std::floor(line * 0.5f + (ascent - descent) * size * 0.5f)), "Could not space the lines");
        return out;
    }

    ComPtr<IDWriteTextLayout> layout(const Font& font, std::wstring_view text, float width, float tracking = 0.0f) const {
        ComPtr<IDWriteTextLayout> out;
        insist(factory_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), font.format.Get(), width, 100000.0f, &out), "Could not lay out the text");
        if (tracking != 0.0f) {
            ComPtr<IDWriteTextLayout1> spaced;
            if (SUCCEEDED(out.As(&spaced))) spaced->SetCharacterSpacing(0.0f, tracking, 0.0f, {0, static_cast<UINT32>(text.size())});
        }
        return out;
    }

private:
    ComPtr<IDWriteFontCollection> load(const std::filesystem::path& file) const {
        std::error_code ignored;
        if (!std::filesystem::is_regular_file(file, ignored)) return {};
        ComPtr<IDWriteFontSetBuilder1> builder;
        ComPtr<IDWriteFontFile> source;
        ComPtr<IDWriteFontSet> set;
        ComPtr<IDWriteFontCollection1> collection;
        if (FAILED(factory_->CreateFontSetBuilder(&builder)) || FAILED(factory_->CreateFontFileReference(file.c_str(), nullptr, &source)) ||
            FAILED(builder->AddFontFile(source.Get())) || FAILED(builder->CreateFontSet(&set)) ||
            FAILED(factory_->CreateFontCollectionFromFontSet(set.Get(), &collection))) return {};
        return collection;
    }

    ComPtr<IDWriteFactory5> factory_;
    ComPtr<IDWriteFontCollection> regular_, medium_, icons_;
};

float heightOf(IDWriteTextLayout* layout) {
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    return std::ceil(metrics.height);
}
float widthOf(IDWriteTextLayout* layout) {
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    return std::ceil(metrics.widthIncludingTrailingWhitespace);
}
#endif

struct Piece {
    TextLayout layout;
    float x = 0, y = 0;
    Ink ink = Ink::Text;
    UINT32 dimUntil = 0; // The first characters are dimmed.
};
struct Band {
    float y = 0, height = 0;
    bool added = false;
};
struct Box {
    float x = 0, y = 0, w = 0, h = 0;
    [[nodiscard]] bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
#ifdef _WIN32
    [[nodiscard]] D2D1_RECT_F rect() const { return {x, y, x + w, y + h}; }
#endif
};

constexpr float cardWidth = 460.0f, cardRadius = 30.0f, frameWidth = 10.0f;
constexpr float blockLeft = 26.0f, blockWidth = cardWidth - 2 * blockLeft, textLeft = 32.0f, textWidth = cardWidth - 2 * textLeft;
constexpr float detailLine = 20.0f, tallestBlock = 232.0f;

// Where everything goes, in the design's own pixels.
struct Layout {
    std::vector<Piece> fixed, details; // Details are placed from the top of the block's contents.
    std::vector<Band> bands;
    Box block;
    float contents = 0.0f, titleBottom = 0.0f, height = 0.0f;
    std::optional<Point> cautionIcon;
    std::array<Box, 2> buttons; // Don't allow, allow. The second includes the arrow.
    std::array<TextLayout, 2> labels;

    [[nodiscard]] float scrollable() const { return std::max(0.0f, contents - block.h); }
};

// DirectWrite would start a new line at any backslash. A path in a command moves to the next line whole instead.
std::wstring wholePaths(std::wstring_view text) {
    std::wstring out;
    for (const wchar_t c : text) {
        if (c == L'\\') out += L'\x2060';
        out += c;
#ifndef _WIN32
        if (c == L'/') out += L'\x2060'; // What its paths have there.
#endif
    }
    return out;
}

Layout arrange(const Fonts& fonts, const Request& request, float blockLimit) {
    const auto title = fonts.font(Face::Medium, 20, 28), regular = fonts.font(Face::Regular, 13, detailLine),
               medium = fonts.font(Face::Medium, 13, detailLine), fine = fonts.font(Face::Regular, 12, 16),
               mono = fonts.font(Face::Mono, 12.5f, detailLine);
    Layout out;
    float y = frameWidth + 20;
    const auto put = [&](std::vector<Piece>& to, const Font& font, std::wstring_view text, float x, float top, float width, Ink ink = Ink::Text, float tracking = 0) -> Piece& {
        return to.emplace_back(Piece{fonts.layout(font, text, width, tracking), x, top, ink});
    };
    // Names on the left, as wide as the widest, and what they are on the right.
    const auto table = [&](std::vector<Piece>& to, const Request::Pairs& pairs, float x, float top, float width, float gap) {
        float names = 0.0f;
        for (const auto& [name, unused] : pairs) names = std::max(names, widthOf(fonts.layout(regular, name, width * 0.4f).Get()));
        for (const auto& [name, value] : pairs) {
            const float left = heightOf(put(to, regular, name, x, top, width * 0.4f, Ink::Dim).layout.Get());
            const float right = heightOf(put(to, regular, value, x + names + 16, top, width - names - 16).layout.Get());
            top += std::max(left, right) + gap;
        }
        return top - gap;
    };

    y += heightOf(put(out.fixed, title, request.title, textLeft, y, textWidth, Ink::Text, -0.4f).layout.Get());
    out.titleBottom = y;
    if (!request.main.empty()) {
        y += 4;
        float right = textLeft + textWidth;
        if (request.block == Request::Block::Diff) {
            int added = 0, removed = 0;
            for (std::size_t at = 0; at < request.text.size(); at = std::min(request.text.find(L'\n', at), request.text.size() - 1) + 1) {
                if (request.text[at] == L'+') ++added;
                if (request.text[at] == L'-') ++removed;
            }
            for (const auto& [count, sign, ink] : {std::tuple{removed, L'\x2212', Ink::Removed}, std::tuple{added, L'+', Ink::Good}}) {
                auto& piece = put(out.fixed, medium, sign + std::to_wstring(count), 0, y, 100, ink);
                right -= widthOf(piece.layout.Get());
                piece.x = right;
                right -= 8;
            }
            right -= 8;
        }
        // A long path breaks after a folder.
        std::wstring path;
        for (const wchar_t c : request.before) {
            if (c == L'\\') path += L'\x2060';
            path += c;
            if (c == L'\\' || c == L'/') path += L'\x200B';
        }
        auto& piece = put(out.fixed, regular, path + request.main, textLeft, y, right - textLeft);
        piece.dimUntil = static_cast<UINT32>(path.size());
        y += heightOf(piece.layout.Get());
    }
    if (!request.facts.empty()) y = table(out.fixed, request.facts, textLeft, y + 10, textWidth, 4);
    if (request.block != Request::Block::None) {
        float inside = 12.0f;
        switch (request.block) {
        case Request::Block::Diff: {
            inside = 8.0f;
            bool first = true;
            for (std::size_t at = 0; at <= request.text.size();) {
                const auto end = std::min(request.text.find(L'\n', at), request.text.size());
                const std::wstring_view line(request.text.data() + at, end - at);
                at = end + 1;
                if (line.starts_with(L"@@")) {
                    const auto plus = line.find(L'+');
                    const auto digits = plus == line.npos ? std::wstring_view() : line.substr(plus + 1);
                    if (!first) inside += 12;
                    put(out.details, fine, L"Line " + std::wstring(digits.substr(0, digits.find_first_not_of(L"0123456789"))), 12, inside, 300, Ink::Dim);
                    inside += 20;
                    first = false;
                    continue;
                }
                const wchar_t sign = line.empty() ? L' ' : line.front();
                const Ink ink = sign == L'+' ? Ink::Added : sign == L'-' ? Ink::Removed : Ink::Dim;
                auto& words = put(out.details, mono, wholePaths(line.empty() ? line : line.substr(1)), 30, inside, blockWidth - 44, ink);
                const float tall = std::max(detailLine, heightOf(words.layout.Get()));
                if (sign == L'+' || sign == L'-') {
                    out.bands.push_back({inside, tall, sign == L'+'});
                    put(out.details, mono, sign == L'+' ? L"+" : L"\x2212", 12, inside, 20, ink);
                }
                inside += tall;
            }
            inside += 8.0f;
            break;
        }
        case Request::Block::Values:
            inside = table(out.details, request.values, 14, inside, blockWidth - 28, 6) + 12;
            break;
        default:
            inside += heightOf(put(out.details, request.block == Request::Block::Code ? mono : regular, wholePaths(request.text), 14, inside, blockWidth - 28).layout.Get()) + 12;
        }
        out.contents = inside;
        out.block = {blockLeft, y + 14, blockWidth, std::min(inside, blockLimit)};
        y = out.block.y + out.block.h;
    }
    if (!request.caution.empty()) {
        y += 12;
        out.cautionIcon = Point{textLeft + 8, y + 10};
        y += heightOf(put(out.fixed, regular, request.caution, textLeft + 24, y, textWidth - 24, Ink::Caution).layout.Get());
    }
    y += 20;
    out.labels = {fonts.layout(medium, L"Don\x2019t allow", 300), fonts.layout(medium, request.allow, 300)};
    const float allow = widthOf(out.labels[1].Get()) + 32 + 36, decline = widthOf(out.labels[0].Get()) + 32;
    out.buttons[1] = {blockLeft + blockWidth - allow, y, allow, 40};
    out.buttons[0] = {out.buttons[1].x - 10 - decline, y, decline, 40};
    out.height = y + 40 + 16 + frameWidth;
    return out;
}

enum class Answer { None, Allowed, Declined, Phone, PhoneDeclined };

// Everything that moves.
struct Motion {
    float open = 1.0f;       // How far the window has opened.
    float scroll = 0.0f;
    std::array<float, 2> hover{}, press{};
    int focus = -1;          // The keyboard's place: 0 = don't allow, 1 = allow, 2 = the details.
    Answer answer = Answer::None;
    float answered = 0.0f;   // How far the answer has replaced the buttons.
    float more = 1.0f;       // The button for the lines below.
    bool overMore = false;
};

Box moreButton(const Layout& layout) { return {layout.block.x + layout.block.w * 0.5f - 60, layout.block.y + layout.block.h - 36, 120, 28}; }
int linesBelow(const Layout& layout, float scroll) { return static_cast<int>(std::lround((layout.scrollable() - scroll) / detailLine)); }

#ifdef _WIN32
class Canvas {
public:
    explicit Canvas(const std::filesystem::path& folder) : fonts(folder) {
        insist(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()), "Could not start Direct2D");
        createTarget();
        icon16_ = fonts.font(Face::Icons, 16, 16);
        icon14_ = fonts.font(Face::Icons, 14, 14);
        small_ = fonts.font(Face::Medium, 12, 16);
        medium_ = fonts.font(Face::Medium, 13, detailLine);
    }

    Fonts fonts;
    ApprovalLook look;

    void card(LayeredBitmap& bitmap, const Layout& layout, const Motion& motion, float scale) {
        bitmap.resize(std::lround(cardWidth * scale), std::lround(layout.height * scale));
        begin(bitmap, scale);
        const float w = cardWidth, h = layout.height;
        const float open = motion.open;
        ComPtr<ID2D1RoundedRectangleGeometry> shape;
        if (open < 1.0f) {
            const float dx = w * 0.5f * (1 - open), dy = h * 0.5f * (1 - open), radius = std::lerp(60.0f, cardRadius, open);
            insist(factory_->CreateRoundedRectangleGeometry(D2D1::RoundedRect({dx, dy, w - dx, h - dy}, radius, radius), &shape), "Could not draw the prompt");
            target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), shape.Get()), nullptr);
        }
        fill({0, 0, w, h}, cardRadius, look.frame);
        fill({frameWidth, frameWidth, w - 2 * frameWidth, h - 2 * frameWidth}, cardRadius - frameWidth + 1, look.surface);
        for (const auto& piece : layout.fixed) draw(piece, 0, 0);
        if (layout.cautionIcon) icon(ui::Icon::TriangleAlert, *layout.cautionIcon, icon16_, color(Ink::CautionIcon));
        if (layout.block.h > 0) details(layout, motion);
        if (motion.answered < 1.0f) buttons(layout, motion);
        if (motion.answer != Answer::None) result(layout, motion);
        if (shape) target_->PopLayer();
        end(bitmap);
    }

    // How far the shadow reaches past the prompt.
    struct Behind {
        static constexpr float side = 100, top = 60, bottom = 136;
    };
    void behind(LayeredBitmap& bitmap, float height, float shadow, float scale) {
        const float w = cardWidth + 2 * Behind::side, h = height + Behind::top + Behind::bottom;
        bitmap.resize(std::lround(w * scale), std::lround(h * scale));
        begin(bitmap, scale);
        if (!shadow_ || shadowHeight_ != height) makeShadow(height);
        target_->DrawBitmap(shadow_.Get(), D2D1::RectF(0, 0, w, h), shadow, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        const Box card{Behind::side, Behind::top, cardWidth, height};
        if (shadow > 0) fill({card.x - 1, card.y - 1, card.w + 2, card.h + 2}, cardRadius + 1, {1, 1, 1, 0.09f * shadow});
        end(bitmap);
    }

private:
    void createTarget() {
        const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        insist(factory_->CreateDCRenderTarget(&properties, target_.ReleaseAndGetAddressOf()), "Could not draw with Direct2D");
        insist(target_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), brush_.ReleaseAndGetAddressOf()), "Could not make a brush");
        insist(target_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), dimBrush_.ReleaseAndGetAddressOf()), "Could not make a brush");
        shadow_.Reset();
    }
    void begin(LayeredBitmap& bitmap, float scale) {
        const RECT all{0, 0, bitmap.size.cx, bitmap.size.cy};
        insist(target_->BindDC(bitmap.dc, &all), "Could not draw into the window");
        target_->SetDpi(96 * scale, 96 * scale);
        target_->BeginDraw();
        target_->SetTransform(D2D1::Matrix3x2F::Identity());
        target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        target_->Clear(D2D1::ColorF(0, 0, 0, 0));
        dimBrush_->SetColor(plain(look.dim));
    }
    void end(LayeredBitmap&) {
        const auto result = target_->EndDraw();
        if (result == D2DERR_RECREATE_TARGET) createTarget(); // The next frame is drawn with the new one.
        else insist(result, "Could not finish drawing");
        GdiFlush();
    }

    static D2D1_COLOR_F plain(const ApprovalColor& c, float opacity = 1.0f) { return {c[0], c[1], c[2], c[3] * opacity}; }
    ApprovalColor color(Ink ink) const {
        switch (ink) {
        case Ink::Dim: return look.dim;
        case Ink::Added: return {0.769f, 0.937f, 0.82f, 1};
        case Ink::Removed: return {1, 0.761f, 0.792f, 1};
        case Ink::Caution: return {1, 0.827f, 0.631f, 1};
        case Ink::CautionIcon: return {1, 0.722f, 0.42f, 1};
        case Ink::Good: return {0.561f, 0.839f, 0.647f, 1};
        case Ink::OnLight: return look.frame;
        case Ink::OnAccent: return look.onAccent;
        case Ink::Text: break;
        }
        return look.text;
    }
    void fill(const Box& box, float radius, const ApprovalColor& c, float opacity = 1.0f) {
        brush_->SetColor(plain(c, opacity));
        target_->FillRoundedRectangle(D2D1::RoundedRect(box.rect(), radius, radius), brush_.Get());
    }
    void words(IDWriteTextLayout* layout, float x, float y, const ApprovalColor& c, float opacity = 1.0f) {
        brush_->SetColor(plain(c, opacity));
        target_->DrawTextLayout({x, y}, layout, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    }
    void draw(const Piece& piece, float dx, float dy) {
        if (piece.dimUntil) piece.layout->SetDrawingEffect(dimBrush_.Get(), {0, piece.dimUntil});
        words(piece.layout.Get(), piece.x + dx, piece.y + dy, color(piece.ink));
    }
    void icon(ui::Icon which, D2D1_POINT_2F center, const Font& font, const ApprovalColor& c, float opacity = 1.0f) {
        const wchar_t glyph = static_cast<wchar_t>(which);
        const auto layout = fonts.layout(font, {&glyph, 1}, 100);
        words(layout.Get(), center.x - font.line * 0.5f, center.y - font.line * 0.5f, c, opacity);
    }
    void around(const Box& box, float radius) { // The keyboard's ring.
        brush_->SetColor(plain(look.accent));
        target_->DrawRoundedRectangle(D2D1::RoundedRect({box.x - 3, box.y - 3, box.x + box.w + 3, box.y + box.h + 3}, radius + 3, radius + 3), brush_.Get(), 2);
    }

    void details(const Layout& layout, const Motion& motion) {
        const auto& box = layout.block;
        ComPtr<ID2D1RoundedRectangleGeometry> shape;
        insist(factory_->CreateRoundedRectangleGeometry(D2D1::RoundedRect(box.rect(), 14, 14), &shape), "Could not draw the details");
        target_->PushLayer(D2D1::LayerParameters(box.rect(), shape.Get()), nullptr);
        fill(box, 0, look.panel);
        const float top = box.y - motion.scroll;
        for (const auto& band : layout.bands) {
            if (top + band.y > box.y + box.h || top + band.y + band.height < box.y) continue;
            fill({box.x, top + band.y, box.w, band.height}, 0, band.added ? ApprovalColor{0.561f, 0.839f, 0.647f, 0.13f} : ApprovalColor{1, 0.592f, 0.647f, 0.13f});
        }
        for (const auto& piece : layout.details)
            if (top + piece.y < box.y + box.h && top + piece.y + heightOf(piece.layout.Get()) > box.y) draw(piece, box.x, top);
        if (const float range = layout.scrollable(); range > 0) {
            const float room = box.h - 12, bar = std::max(28.0f, room * box.h / layout.contents);
            fill({box.x + box.w - 7, box.y + 6 + (room - bar) * std::clamp(motion.scroll / range, 0.0f, 1.0f), 3, bar}, 1.5f, look.text, 0.22f);
            // Nothing may hide below the edge without saying so.
            if (motion.more > 0) {
                const D2D1_GRADIENT_STOP stops[]{{0, plain(look.panel, 0)}, {0.7f, plain(look.panel, motion.more)}, {1, plain(look.panel, motion.more)}};
                ComPtr<ID2D1GradientStopCollection> list;
                ComPtr<ID2D1LinearGradientBrush> fade;
                const float start = box.y + box.h - 64;
                insist(target_->CreateGradientStopCollection(stops, 3, &list), "Could not make a fade");
                insist(target_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, start}, {0, box.y + box.h}), list.Get(), &fade), "Could not make a fade");
                target_->FillRectangle({box.x, start, box.x + box.w, box.y + box.h}, fade.Get());
                const int count = std::max(1, linesBelow(layout, motion.scroll));
                const auto label = fonts.layout(small_, std::to_wstring(count) + (count == 1 ? L" more line" : L" more lines"), 200);
                const float width = widthOf(label.Get()) + 6 + 14;
                const auto button = moreButton(layout);
                const float left = button.x + (button.w - width) * 0.5f;
                fill({left - 12, button.y, width + 24, button.h}, 14, motion.overMore ? ApprovalColor{0.275f, 0.255f, 0.275f, 1} : ApprovalColor{0.22f, 0.204f, 0.22f, 1}, motion.more);
                words(label.Get(), left, button.y + 6, look.text, motion.more);
                icon(ui::Icon::ChevronDown, {left + width - 7, button.y + 14}, icon14_, look.text, motion.more);
            }
        }
        target_->PopLayer();
        if (motion.focus == 2) around({box.x + 3, box.y + 3, box.w - 6, box.h - 6}, 11);
    }

    void buttons(const Layout& layout, const Motion& motion) {
        const float opacity = 1 - motion.answered;
        for (int i = 0; i < 2; ++i) {
            const auto& box = layout.buttons[static_cast<std::size_t>(i)];
            const float hover = motion.hover[static_cast<std::size_t>(i)], size = 1 - 0.05f * motion.press[static_cast<std::size_t>(i)];
            target_->SetTransform(D2D1::Matrix3x2F::Scale(size, size, {box.x + box.w * 0.5f, box.y + 20}));
            if (i == 0) {
                fill(box, 12, look.control, opacity * (1 - hover));
                fill(box, 12, look.controlHover, opacity * hover);
                words(layout.labels[0].Get(), box.x + 16, box.y + 10, look.text, opacity);
            } else {
                fill(box, 12, look.accent, opacity);
                fill({box.x, box.y, box.w - 36, box.h}, 12, look.text, opacity);
                words(layout.labels[1].Get(), box.x + 16, box.y + 10, look.frame, opacity);
                icon(ui::Icon::ArrowUpRight, {box.x + box.w - 18 + 2 * hover, box.y + 20 - 2 * hover}, icon16_, look.onAccent, opacity);
            }
            if (motion.focus == i && motion.answer == Answer::None) around(box, 12);
            target_->SetTransform(D2D1::Matrix3x2F::Identity());
        }
    }

    void result(const Layout& layout, const Motion& motion) {
        const bool allowed = motion.answer == Answer::Allowed || motion.answer == Answer::Phone;
        const wchar_t* text = motion.answer == Answer::Allowed ? L"Allowed" : motion.answer == Answer::Declined ? L"Not allowed" :
                              motion.answer == Answer::Phone ? L"Allowed on your phone" : L"Not allowed on your phone";
        const auto label = fonts.layout(medium_, text, 300);
        const float x = blockLeft + blockWidth - 6 - widthOf(label.Get()), y = layout.buttons[0].y + 10 + 6 * (1 - motion.answered);
        words(label.Get(), x, y, look.text, motion.answered);
        icon(allowed ? ui::Icon::Check : ui::Icon::X, {x - 16, y + 10}, icon16_, allowed ? color(Ink::Good) : look.dim, motion.answered);
    }

    // A blurred box is the product of two blurred edges, so a small picture of it is enough.
    void makeShadow(float height) {
        constexpr float step = 8, sigma = 45, drop = 40, spread = -20;
        const float w = cardWidth + 2 * Behind::side, h = height + Behind::top + Behind::bottom;
        const auto columns = static_cast<UINT32>(std::ceil(w / step)), rows = static_cast<UINT32>(std::ceil(h / step));
        const auto cover = [](float at, float from, float to) { return 0.5f * (std::erf((at - from) / (sigma * 1.41421f)) - std::erf((at - to) / (sigma * 1.41421f))); };
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(columns) * rows * 4);
        for (UINT32 row = 0; row < rows; ++row) {
            for (UINT32 column = 0; column < columns; ++column) {
                const float x = (column + 0.5f) * w / columns, y = (row + 0.5f) * h / rows;
                // Reaches zero at the window's edge.
                const float edge = std::min({1.0f, x / 30, (w - x) / 30, (h - y) / 30, y / 30});
                const float alpha = 0.75f * edge * cover(x, Behind::side - spread, w - Behind::side + spread) * cover(y, Behind::top + drop - spread, h - Behind::bottom + drop + spread);
                pixels[(static_cast<std::size_t>(row) * columns + column) * 4 + 3] = static_cast<std::uint8_t>(std::lround(std::clamp(alpha, 0.0f, 1.0f) * 255));
            }
        }
        insist(target_->CreateBitmap({columns, rows}, pixels.data(), columns * 4, D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                     shadow_.ReleaseAndGetAddressOf()), "Could not make the shadow");
        shadowHeight_ = height;
    }
    ComPtr<ID2D1Factory> factory_;
    ComPtr<ID2D1DCRenderTarget> target_;
    ComPtr<ID2D1SolidColorBrush> brush_, dimBrush_;
    ComPtr<ID2D1Bitmap> shadow_;
    float shadowHeight_ = 0;
    Font icon16_, icon14_, small_, medium_;
};
#else
// The same pictures as the one above draws.
class Canvas {
public:
    explicit Canvas(const std::filesystem::path& folder) : fonts(folder) {
        icon16_ = fonts.font(Face::Icons, 16, 16);
        icon14_ = fonts.font(Face::Icons, 14, 14);
        small_ = fonts.font(Face::Medium, 12, 16);
        medium_ = fonts.font(Face::Medium, 13, detailLine);
    }

    Fonts fonts;
    ApprovalLook look;

    void card(LayeredBitmap& bitmap, const Layout& layout, const Motion& motion, float scale) {
        bitmap.resize(std::lround(cardWidth * scale), std::lround(layout.height * scale));
        Painter painter(bitmap, scale);
        target_ = &painter;
        const float w = cardWidth, h = layout.height;
        const float open = motion.open;
        if (open < 1.0f) {
            const float dx = w * 0.5f * (1 - open), dy = h * 0.5f * (1 - open), radius = std::lerp(60.0f, cardRadius, open);
            painter.clip({dx, dy, w - 2 * dx, h - 2 * dy}, radius);
        }
        fill({0, 0, w, h}, cardRadius, look.frame);
        fill({frameWidth, frameWidth, w - 2 * frameWidth, h - 2 * frameWidth}, cardRadius - frameWidth + 1, look.surface);
        for (const auto& piece : layout.fixed) draw(piece, 0, 0);
        if (layout.cautionIcon) icon(ui::Icon::TriangleAlert, *layout.cautionIcon, icon16_, color(Ink::CautionIcon));
        if (layout.block.h > 0) details(layout, motion);
        if (motion.answered < 1.0f) buttons(layout, motion);
        if (motion.answer != Answer::None) result(layout, motion);
        target_ = nullptr;
    }

    // How far the shadow reaches past the prompt.
    struct Behind {
        static constexpr float side = 100, top = 60, bottom = 136;
    };
    void behind(LayeredBitmap& bitmap, float height, float shadow, float scale) {
        const float w = cardWidth + 2 * Behind::side, h = height + Behind::top + Behind::bottom;
        bitmap.resize(std::lround(w * scale), std::lround(h * scale));
        if (shadowHeight_ != height || shadow_.size() * 4 != bitmap.memory.size()) makeShadow(height, bitmap.size.cx, bitmap.size.cy);
        for (std::size_t i = 0; i < shadow_.size(); ++i) {
            auto* pixel = bitmap.memory.data() + i * 4;
            pixel[0] = pixel[1] = pixel[2] = 0;
            pixel[3] = static_cast<std::uint8_t>(shadow_[i] * shadow + 0.5f);
        }
        const Box card{Behind::side, Behind::top, cardWidth, height};
        if (shadow > 0) Painter(bitmap, scale, false).fill({card.x - 1, card.y - 1, card.w + 2, card.h + 2}, cardRadius + 1, {1, 1, 1, 0.09f * shadow});
    }

private:
    static ApprovalColor plain(const ApprovalColor& c, float opacity = 1.0f) { return {c[0], c[1], c[2], c[3] * opacity}; }
    ApprovalColor color(Ink ink) const {
        switch (ink) {
        case Ink::Dim: return look.dim;
        case Ink::Added: return {0.769f, 0.937f, 0.82f, 1};
        case Ink::Removed: return {1, 0.761f, 0.792f, 1};
        case Ink::Caution: return {1, 0.827f, 0.631f, 1};
        case Ink::CautionIcon: return {1, 0.722f, 0.42f, 1};
        case Ink::Good: return {0.561f, 0.839f, 0.647f, 1};
        case Ink::OnLight: return look.frame;
        case Ink::OnAccent: return look.onAccent;
        case Ink::Text: break;
        }
        return look.text;
    }
    void fill(const Box& box, float radius, const ApprovalColor& c, float opacity = 1.0f) {
        target_->fill({box.x, box.y, box.w, box.h}, radius, plain(c, opacity));
    }
    void words(const TextLayout& layout, float x, float y, const ApprovalColor& c, float opacity = 1.0f) {
        target_->words(layout.Get(), x, y, plain(c, opacity));
    }
    void draw(const Piece& piece, float dx, float dy) {
        target_->words(piece.layout.Get(), piece.x + dx, piece.y + dy, color(piece.ink), piece.dimUntil, look.dim);
    }
    void icon(ui::Icon which, Point center, const Font& font, const ApprovalColor& c, float opacity = 1.0f) {
        const wchar_t glyph = static_cast<wchar_t>(which);
        words(fonts.layout(font, {&glyph, 1}, 100), center.x - font.line * 0.5f, center.y - font.line * 0.5f, c, opacity);
    }
    void around(const Box& box, float radius) { // The keyboard's ring.
        target_->outline({box.x - 3, box.y - 3, box.w + 6, box.h + 6}, radius + 3, 2, look.accent);
    }

    void details(const Layout& layout, const Motion& motion) {
        const auto& box = layout.block;
        target_->clip({box.x, box.y, box.w, box.h}, 14);
        fill(box, 0, look.panel);
        const float top = box.y - motion.scroll;
        for (const auto& band : layout.bands) {
            if (top + band.y > box.y + box.h || top + band.y + band.height < box.y) continue;
            fill({box.x, top + band.y, box.w, band.height}, 0, band.added ? ApprovalColor{0.561f, 0.839f, 0.647f, 0.13f} : ApprovalColor{1, 0.592f, 0.647f, 0.13f});
        }
        for (const auto& piece : layout.details)
            if (top + piece.y < box.y + box.h && top + piece.y + heightOf(piece.layout.Get()) > box.y) draw(piece, box.x, top);
        if (const float range = layout.scrollable(); range > 0) {
            const float room = box.h - 12, bar = std::max(28.0f, room * box.h / layout.contents);
            fill({box.x + box.w - 7, box.y + 6 + (room - bar) * std::clamp(motion.scroll / range, 0.0f, 1.0f), 3, bar}, 1.5f, look.text, 0.22f);
            // Nothing may hide below the edge without saying so.
            if (motion.more > 0) {
                target_->fade({box.x, box.y + box.h - 64, box.w, 64}, plain(look.panel, motion.more));
                const int count = std::max(1, linesBelow(layout, motion.scroll));
                const auto label = fonts.layout(small_, std::to_wstring(count) + (count == 1 ? L" more line" : L" more lines"), 200);
                const float width = widthOf(label.Get()) + 6 + 14;
                const auto button = moreButton(layout);
                const float left = button.x + (button.w - width) * 0.5f;
                fill({left - 12, button.y, width + 24, button.h}, 14, motion.overMore ? ApprovalColor{0.275f, 0.255f, 0.275f, 1} : ApprovalColor{0.22f, 0.204f, 0.22f, 1}, motion.more);
                words(label, left, button.y + 6, look.text, motion.more);
                icon(ui::Icon::ChevronDown, {left + width - 7, button.y + 14}, icon14_, look.text, motion.more);
            }
        }
        target_->restore();
        if (motion.focus == 2) around({box.x + 3, box.y + 3, box.w - 6, box.h - 6}, 11);
    }

    void buttons(const Layout& layout, const Motion& motion) {
        const float opacity = 1 - motion.answered;
        for (int i = 0; i < 2; ++i) {
            const auto& box = layout.buttons[static_cast<std::size_t>(i)];
            const float hover = motion.hover[static_cast<std::size_t>(i)], size = 1 - 0.05f * motion.press[static_cast<std::size_t>(i)];
            target_->enlarge(size, box.x + box.w * 0.5f, box.y + 20);
            if (i == 0) {
                fill(box, 12, look.control, opacity * (1 - hover));
                fill(box, 12, look.controlHover, opacity * hover);
                words(layout.labels[0], box.x + 16, box.y + 10, look.text, opacity);
            } else {
                fill(box, 12, look.accent, opacity);
                fill({box.x, box.y, box.w - 36, box.h}, 12, look.text, opacity);
                words(layout.labels[1], box.x + 16, box.y + 10, look.frame, opacity);
                icon(ui::Icon::ArrowUpRight, {box.x + box.w - 18 + 2 * hover, box.y + 20 - 2 * hover}, icon16_, look.onAccent, opacity);
            }
            if (motion.focus == i && motion.answer == Answer::None) around(box, 12);
            target_->restore();
        }
    }

    void result(const Layout& layout, const Motion& motion) {
        const bool allowed = motion.answer == Answer::Allowed || motion.answer == Answer::Phone;
        const wchar_t* text = motion.answer == Answer::Allowed ? L"Allowed" : motion.answer == Answer::Declined ? L"Not allowed" :
                              motion.answer == Answer::Phone ? L"Allowed on your phone" : L"Not allowed on your phone";
        const auto label = fonts.layout(medium_, text, 300);
        const float x = blockLeft + blockWidth - 6 - widthOf(label.Get()), y = layout.buttons[0].y + 10 + 6 * (1 - motion.answered);
        words(label, x, y, look.text, motion.answered);
        icon(allowed ? ui::Icon::Check : ui::Icon::X, {x - 16, y + 10}, icon16_, allowed ? color(Ink::Good) : look.dim, motion.answered);
    }

    // A blurred box is the product of two blurred edges. How dark each pixel is, up to 255.
    void makeShadow(float height, long columns, long rows) {
        constexpr float sigma = 45, drop = 40, spread = -20;
        const float w = cardWidth + 2 * Behind::side, h = height + Behind::top + Behind::bottom;
        const auto cover = [](float at, float from, float to) { return 0.5f * (std::erf((at - from) / (sigma * 1.41421f)) - std::erf((at - to) / (sigma * 1.41421f))); };
        std::vector<float> across(static_cast<std::size_t>(columns));
        for (long column = 0; column < columns; ++column)
            across[static_cast<std::size_t>(column)] = cover((static_cast<float>(column) + 0.5f) * w / static_cast<float>(columns), Behind::side - spread, w - Behind::side + spread);
        shadow_.resize(static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows));
        auto* out = shadow_.data();
        for (long row = 0; row < rows; ++row) {
            const float y = (static_cast<float>(row) + 0.5f) * h / static_cast<float>(rows); // Rows from the top, as Painter has them.
            const float down = cover(y, Behind::top + drop - spread, h - Behind::bottom + drop + spread);
            for (long column = 0; column < columns; ++column) {
                const float x = (static_cast<float>(column) + 0.5f) * w / static_cast<float>(columns);
                // Reaches zero at the window's edge.
                const float edge = std::min({1.0f, x / 30, (w - x) / 30, (h - y) / 30, y / 30});
                *out++ = std::clamp(0.75f * edge * across[static_cast<std::size_t>(column)] * down, 0.0f, 1.0f) * 255;
            }
        }
        shadowHeight_ = height;
    }
    Painter* target_ = nullptr; // While drawing.
    std::vector<float> shadow_;
    float shadowHeight_ = 0;
    Font icon16_, icon14_, small_, medium_;
};
#endif

std::wstring plainText(const Request& request) {
    std::wstring out = request.title;
    if (!request.main.empty()) out += L"\r\n" + request.before + request.main;
    for (const auto& [name, value] : request.facts) out += L"\r\n" + name + L": " + value;
    if (!request.text.empty()) out += L"\r\n\r\n" + request.text;
    if (!request.values.empty()) out += L"\r\n";
    for (const auto& [name, value] : request.values) out += L"\r\n" + name + L": " + value;
    if (!request.caution.empty()) out += L"\r\n\r\n" + request.caution;
    return out;
}

#ifdef _WIN32
bool running(DWORD process) {
    const auto handle = OpenProcess(SYNCHRONIZE, FALSE, process);
    if (!handle) return false;
    const bool alive = WaitForSingleObject(handle, 0) == WAIT_TIMEOUT;
    CloseHandle(handle);
    return alive;
}
#endif

} // namespace

// ----- The window ----------------------------------------------------------------------------------

struct ApprovalPrompt::Impl {
    using Clock = std::chrono::steady_clock;
    // A click meant for whatever was there a moment ago must not answer.
    static constexpr float settleSeconds = 0.5f;
    static constexpr float openSeconds = 0.6f, answerSeconds = 0.75f, closeSeconds = 0.18f;

    std::filesystem::path folder, fontFolder;

    // Shared with the thread that calls update.
    std::mutex mutex;
    ApprovalScene scene;

    // The prompt thread's own.
    std::unique_ptr<Canvas> canvas;
#ifdef _WIN32
    HWND window{}, back{};
#else
    std::unique_ptr<Window> window;
    std::mutex eventMutex;
    std::condition_variable_any wake;
    std::vector<Event> events; // From the main thread.
    double openedAt = 0;       // On the events' clock.
#endif
    LayeredBitmap front, behind;
    Request request;
    Layout layout;
    Motion motion;
    std::string lastId;
    std::filesystem::file_time_type lastWrite{};
    Clock::time_point nextRead{}, lastFrame{};
    POINT position{};
    float scale = 1.0f, sinceOpen = 0.0f, sinceAnswer = 0.0f, closing = 0.0f, shadow = 1.0f, scrollTo = 0.0f;
    float waited = 0.0f;     // For her to appear on the desktop.
    bool pending = false, shown = false, still = false, captureHidden = false, repaint = true, repaintBack = true;
    int hovered = -1, pressed = -1; // 0 = don't allow, 1 = allow, 2 = more lines.

    std::jthread thread; // Last, so it stops before anything it uses is gone.

    Impl(std::filesystem::path place, std::filesystem::path fonts) : folder(std::move(place)), fontFolder(std::move(fonts)) {
        thread = std::jthread([this](std::stop_token stop) {
            try {
                run(stop);
            } catch (const std::exception& error) {
                // Without the window, tools/approvals.py asks with Windows' own message box.
                std::cerr << "Approval prompt: " << error.what() << '\n';
            }
#ifdef _WIN32
            if (window) DestroyWindow(window); // Only the thread that made a window can destroy it.
            if (back) DestroyWindow(back);
#else
            if (shown) hide(); // The window itself goes with this object, on the thread that ends it.
#endif
            canvas.reset();
        });
    }

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
#ifdef _WIN32
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
#else
            handleEvents();
#endif
            const auto now = Clock::now();
            const float elapsed = std::min(std::chrono::duration<float>(now - lastFrame).count(), 0.05f);
            lastFrame = now;
            if (now >= nextRead) {
                nextRead = now + std::chrono::milliseconds(100);
                read();
            }
            bool moving = false;
            if (pending) {
                waited += elapsed;
#ifdef _WIN32
                begin();
#else
                begin(stop);
#endif
                moving = true;
            } else if (shown) moving = step(elapsed);
#ifdef _WIN32
            MsgWaitForMultipleObjects(0, nullptr, FALSE, moving ? 12 : 60, QS_ALLINPUT);
#else
            std::unique_lock lock(eventMutex);
            wake.wait_for(lock, stop, std::chrono::milliseconds(moving ? 12 : 60), [this] { return !events.empty(); });
#endif
        }
    }

    void read() {
        const auto file = folder / "approval-request.json";
        std::error_code error;
        const auto written = std::filesystem::last_write_time(file, error);
        if ((shown || pending) && motion.answer == Answer::None && !running(request.process)) return hide(); // Nobody waits any more.
        if (error || written == lastWrite) return;
        const auto contents = readFile(file);
        if (contents.empty()) return;
        lastWrite = written;
        auto message = readMessage({contents.data(), contents.size()});
        if (!message) return;
        if (!message->closed.empty()) {
            if ((!shown && !pending) || message->request.id != request.id || motion.answer != Answer::None) return;
            if (message->closed == "yes") answer(Answer::Phone);
            else if (message->closed == "no") answer(Answer::PhoneDeclined);
            else hide();
            return;
        }
        if (message->request.id == lastId || !running(message->request.process)) return;
        lastId = message->request.id;
        request = std::move(message->request);
        motion.answer = Answer::None;
        pending = true;
        waited = 0.0f;
    }

#ifdef _WIN32
    void begin() {
#else
    void begin(std::stop_token stop) { // The window belongs to the main thread, so this may have to wait for it.
#endif
        ApprovalScene now;
        {
            const std::lock_guard lock(mutex);
            now = scene;
        }
        if (now.live && !now.her && waited < 0.4f) return; // She is on her way.
#ifdef _WIN32
        pending = false;
#endif
        if (!canvas) canvas = std::make_unique<Canvas>(fontFolder);
        canvas->look = now.look;
#ifdef _WIN32
        if (!window) createWindows();

        const auto studio = static_cast<HWND>(now.studio);
        const auto inFront = GetForegroundWindow();
        const bool inStudio = !now.her && studio && inFront == studio && !IsIconic(studio);
        RECT around{};
        HMONITOR monitor{};
        if (now.her) {
            around = {now.her->left, now.her->top, now.her->right, now.her->bottom};
            monitor = MonitorFromRect(&around, MONITOR_DEFAULTTONEAREST);
        } else {
            monitor = MonitorFromWindow(inFront ? inFront : studio, MONITOR_DEFAULTTOPRIMARY);
        }
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) fail("Could not read the screen's size");
        const RECT work = info.rcWork;
        // Windows give their own screen's scale, so a hidden one is moved there first.
        SetWindowPos(window, nullptr, work.left + (work.right - work.left) / 2, work.top + (work.bottom - work.top) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        scale = std::clamp(static_cast<float>(GetDpiForWindow(window)) / 96.0f, 1.0f, 4.0f);
#else
        if (!window) createWindows();
        std::optional<PixelRect> beside;
        if (now.her) beside = PixelRect{now.her->left, now.her->top, now.her->right, now.her->bottom};
        const auto place = window->look(stop, now.studio, beside);
        // The main thread may have been busy for a while. Is the question still there?
        lastWrite = {};
        lastId.clear();
        const auto asked = request.id;
        pending = false;
        if (!place || stop.stop_requested()) return;
        read();
        if (!pending || request.id != asked) return; // Closed, or another one, whose turn comes next.
        pending = false;
        const auto around = beside.value_or(PixelRect{});
        const bool inStudio = !now.her && place->studio;
        const RECT work = place->work;
        scale = std::clamp(place->scale, 1.0f, 4.0f);
#endif
        const float room = static_cast<float>(work.bottom - work.top) / scale;
        layout = arrange(canvas->fonts, request, tallestBlock);
        constexpr float extra = 40.0f; // Kept free above and below it.
        if (layout.height + extra > room) layout = arrange(canvas->fonts, request, std::clamp(tallestBlock - (layout.height + extra - room), 100.0f, tallestBlock));
        scale = std::min({scale, scale * room / (layout.height + extra), static_cast<float>(work.right - work.left) / (cardWidth + 24)});

        const LONG w = std::lround(cardWidth * scale), h = std::lround(layout.height * scale), gap = std::lround(16 * scale);
        if (now.her) {
            // Beside her, on the side with more room, level with her feet.
            const bool left = around.left - work.left >= work.right - around.right;
            position = {left ? around.left - gap - w : around.right + gap, std::min(around.bottom, work.bottom) - 2 * gap - h};
        } else if (inStudio) {
#ifdef _WIN32
            RECT frame{};
            GetWindowRect(studio, &frame);
#else
            const RECT frame = *place->studio;
#endif
            position = {(frame.left + frame.right - w) / 2, frame.bottom - 2 * gap - h}; // Low, so her face stays clear.
        } else {
            position = {(work.left + work.right - w) / 2, (work.top + work.bottom - h) / 2};
        }
        position.x = std::clamp(position.x, work.left + gap / 2, std::max(work.left + gap / 2, work.right - w - gap / 2));
        position.y = std::clamp(position.y, work.top + gap, std::max(work.top + gap, work.bottom - h - gap));

#ifdef _WIN32
        BOOL animated = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animated, 0);
        still = !animated;
#else
        still = place->still;
#endif
        motion = {};
        motion.open = still ? 1.0f : 0.0f;
        shadow = still ? 1.0f : 0.0f;
        sinceOpen = sinceAnswer = closing = scrollTo = 0.0f;
        hovered = pressed = -1;
        shown = repaint = repaintBack = true;
#ifdef _WIN32
        SetWindowTextW(window, plainText(request).substr(0, 1000).c_str()); // What a screen reader says.
        paint();
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        FLASHWINFO flash{sizeof(flash), window, FLASHW_TRAY, 3, 0};
        FlashWindowEx(&flash);
#else
        paint();
        const auto shade = backPosition();
        const auto opened = window->show(stop, {{position.x, position.y, position.x + w, position.y + h},
                                                {shade.x, shade.y, shade.x + behind.size.cx, shade.y + behind.size.cy},
                                                layout.titleBottom * scale, narrow(plainText(request).substr(0, 1000)), static_cast<long>(request.process)});
        if (!opened) return hide();
        openedAt = *opened;
        // For tools/approvals.py, which can't look for the window by its name without another permission.
        replaceFile(folder / "approval-visible.txt", "Could not say that the prompt is open", [](auto& out) { out << getpid() << '\n'; });
#endif
        write("shown");
    }

    // Returns whether something still moves.
    bool step(float elapsed) {
        {
            const std::lock_guard lock(mutex);
            if (std::exchange(captureHidden, scene.captureHidden) != scene.captureHidden) applyCapture();
        }
        bool moving = false;
        const auto toward = [&](float& value, float target, float seconds) {
            if (value == target) return;
            const float step = still ? 1.0f : elapsed / seconds;
            value = value < target ? std::min(target, value + step) : std::max(target, value - step);
            moving = repaint = true;
        };
        sinceOpen += elapsed;
        if (motion.open < 1.0f) {
            motion.open = sinceOpen >= openSeconds ? 1.0f : bezier(sinceOpen / openSeconds, 0.76f, 0, 0.24f, 1);
            moving = repaint = true;
        }
        if (const float reached = still ? 1.0f : std::clamp((sinceOpen - 0.45f) / 0.3f, 0.0f, 1.0f); reached != shadow) {
            shadow = reached;
            moving = repaintBack = true;
        }
        const bool open = motion.answer == Answer::None;
        for (int i = 0; i < 2; ++i) {
            toward(motion.hover[static_cast<std::size_t>(i)], open && hovered == i ? 1.0f : 0.0f, 0.15f);
            toward(motion.press[static_cast<std::size_t>(i)], open && pressed == i && hovered == i ? 1.0f : 0.0f, 0.08f);
        }
        if (motion.scroll != scrollTo) {
            motion.scroll = still || std::abs(scrollTo - motion.scroll) < 0.3f ? scrollTo : std::lerp(motion.scroll, scrollTo, 1 - std::exp(-18 * elapsed));
            moving = repaint = true;
        }
        toward(motion.more, linesBelow(layout, scrollTo) > 0 ? 1.0f : 0.0f, 0.15f);
        if (!open) {
            sinceAnswer += elapsed;
            toward(motion.answered, 1.0f, 0.2f);
            moving = true;
            if (sinceAnswer > answerSeconds && closing == 0) closing = 0.001f;
        }
        if (closing > 0) {
            closing += elapsed / closeSeconds;
            if (closing >= 1 || still) {
                hide();
                return false;
            }
            moving = repaint = repaintBack = true;
        }
        paint();
        return moving;
    }

    void paint() {
        const auto opacity = static_cast<std::uint8_t>(std::lround(255 * (1 - std::clamp(closing, 0.0f, 1.0f))));
        if (std::exchange(repaintBack, false)) {
            canvas->behind(behind, layout.height, shadow, scale);
#ifdef _WIN32
            behind.present(back, backPosition(), opacity);
#else
            window->drawShadow(behind, opacity / 255.0f);
#endif
        }
        if (std::exchange(repaint, false)) {
            canvas->card(front, layout, motion, scale);
#ifdef _WIN32
            front.present(window, position, opacity);
#else
            window->drawPrompt(front, opacity / 255.0f);
#endif
        }
    }

    POINT backPosition() const { return {position.x - std::lround(Canvas::Behind::side * scale), position.y - std::lround(Canvas::Behind::top * scale)}; }

    void hide() {
        shown = pending = false;
#ifdef _WIN32
        if (window) ShowWindow(window, SW_HIDE);
        if (back) ShowWindow(back, SW_HIDE);
#else
        if (!window) return;
        window->hide();
        std::error_code ignored;
        std::filesystem::remove(folder / "approval-visible.txt", ignored);
#endif
    }

    void write(const char* word) {
        for (int attempt = 0;; ++attempt) { // The other side may be reading the last answer.
            try {
                replaceFile(folder / "approval-answer.txt", "Could not save the answer", [&](auto& out) { out << request.id << ' ' << word << '\n'; });
                return;
            } catch (const std::exception&) {
                if (attempt == 40) throw;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    }

    void answer(Answer value) {
        if (motion.answer != Answer::None) return;
        if (value == Answer::Allowed || value == Answer::Declined) {
            if (sinceOpen < settleSeconds) return;
            write(value == Answer::Allowed ? "yes" : "no");
        }
        if (pending) return hide();
        motion.answer = value;
        motion.focus = -1;
        repaint = true;
    }

    void scrollBy(float amount) { scrollTo = std::clamp(scrollTo + amount, 0.0f, layout.scrollable()); }

#ifdef _WIN32
    int at(LPARAM where) const { return at(GET_X_LPARAM(where) / scale, GET_Y_LPARAM(where) / scale); }
#endif
    int at(float x, float y) const { // In the design's pixels.
        if (motion.answer != Answer::None) return -1;
        for (int i = 0; i < 2; ++i) if (layout.buttons[static_cast<std::size_t>(i)].contains(x, y)) return i;
        if (linesBelow(layout, scrollTo) > 0 && moreButton(layout).contains(x, y)) return 2;
        return -1;
    }
    void hover(int index) {
        if (std::exchange(hovered, index) == index) return;
        motion.overMore = index == 2;
        repaint = true;
    }
    void choose(int index) {
        if (index == 2) scrollBy(190);
        else if (index >= 0) answer(index == 1 ? Answer::Allowed : Answer::Declined);
    }

#ifdef _WIN32
    void key(WPARAM code) {
        const bool control = GetKeyState(VK_CONTROL) < 0;
        switch (code) {
        case VK_ESCAPE: answer(Answer::Declined); break;
        case VK_TAB: {
            // The details, don't allow, allow. Nothing is chosen until Tab was pressed.
            std::vector<int> stops{0, 1};
            if (layout.scrollable() > 0) stops.insert(stops.begin(), 2);
            const auto found = std::ranges::find(stops, motion.focus);
            const auto count = static_cast<int>(stops.size());
            const bool backward = GetKeyState(VK_SHIFT) < 0;
            const int index = found == stops.end() ? (backward ? count - 1 : 0) : (static_cast<int>(found - stops.begin()) + (backward ? count - 1 : 1)) % count;
            motion.focus = stops[static_cast<std::size_t>(index)];
            break;
        }
        case VK_RETURN: case VK_SPACE: if (motion.focus == 0 || motion.focus == 1) choose(motion.focus); break;
        case VK_DOWN: scrollBy(detailLine * 2); break;
        case VK_UP: scrollBy(-detailLine * 2); break;
        case VK_NEXT: scrollBy(layout.block.h - detailLine); break;
        case VK_PRIOR: scrollBy(-(layout.block.h - detailLine)); break;
        case VK_HOME: scrollBy(-layout.contents); break;
        case VK_END: scrollBy(layout.contents); break;
        case 'C': if (control) copy(); break;
        default: return;
        }
        repaint = true;
    }
    void copy() const {
        const auto text = plainText(request);
        if (!OpenClipboard(window)) return;
        EmptyClipboard();
        if (const auto memory = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
            if (auto* to = static_cast<wchar_t*>(GlobalLock(memory))) {
                std::copy_n(text.c_str(), text.size() + 1, to);
                GlobalUnlock(memory);
            }
            if (!SetClipboardData(CF_UNICODETEXT, memory)) GlobalFree(memory);
        }
        CloseClipboard();
    }

    static LRESULT CALLBACK message(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW*>(lparam)->lpCreateParams));
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!self) return DefWindowProcW(window, message, wparam, lparam);
        try {
            return self->handle(window, message, wparam, lparam);
        } catch (const std::exception& error) { // An answer that couldn't be saved. Windows' message box asks instead.
            std::cerr << "Approval prompt: " << error.what() << '\n';
            self->hide();
            return 0;
        }
    }
    LRESULT handle(HWND handle, UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_NCHITTEST: { // The title is the handle to move it by.
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(handle, &point);
            return point.y < layout.titleBottom * scale ? HTCAPTION : HTCLIENT;
        }
        case WM_MOVE:
            if (shown && IsWindowVisible(handle)) {
                RECT area{};
                GetWindowRect(handle, &area);
                position = {area.left, area.top};
                const auto to = backPosition();
                SetWindowPos(back, nullptr, to.x, to.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, handle, 0};
            TrackMouseEvent(&track);
            hover(at(lparam));
            SetCursor(LoadCursorW(nullptr, hovered >= 0 ? IDC_HAND : IDC_ARROW));
            return 0;
        }
        case WM_MOUSELEAVE: hover(-1); return 0;
        case WM_LBUTTONDOWN:
            pressed = sinceOpen >= settleSeconds ? at(lparam) : -1;
            motion.focus = -1;
            repaint = true;
            SetCapture(handle);
            return 0;
        case WM_LBUTTONUP: {
            const int index = std::exchange(pressed, -1); // Before the capture ends, which forgets it.
            ReleaseCapture();
            if (index >= 0 && index == at(lparam)) choose(index);
            return 0;
        }
        case WM_CAPTURECHANGED: pressed = -1; return 0;
        case WM_MOUSEWHEEL: scrollBy(-static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / WHEEL_DELTA * detailLine * 3); return 0;
        case WM_KEYDOWN: key(wparam); return 0;
        case WM_CLOSE: // From the taskbar or Alt+F4.
            sinceOpen = std::max(sinceOpen, settleSeconds);
            answer(Answer::Declined);
            return 0;
        default: return DefWindowProcW(handle, message, wparam, lparam);
        }
    }

    void createWindows() {
        const auto module = GetModuleHandleW(nullptr);
        WNDCLASSW description{};
        description.lpfnWndProc = message;
        description.hInstance = module;
        description.lpszClassName = windowClass;
        description.hIcon = LoadIconW(module, L"GLFW_ICON");
        if (!RegisterClassW(&description) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) fail("Could not register the approval window");
        back = CreateWindowExW(overlayStyles, L"STATIC", L"compAInion Approval Shadow", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, module, nullptr);
        if (!back) fail("Could not create the approval window's shadow");
        // Owned by its shadow, so it always lies over it. It has a taskbar button, so Alt+Tab finds it too.
        window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_APPWINDOW, windowClass, L"compAInion", WS_POPUP, 0, 0, 0, 0, back, nullptr, module, this);
        if (!window) fail("Could not create the approval window");
        applyCapture();
    }
    void applyCapture() const {
        for (const auto handle : {window, back}) if (handle) SetWindowDisplayAffinity(handle, captureHidden ? excludeFromCapture : WDA_NONE);
    }
#else
    void key(const Event& event) {
        switch (event.key) {
        case Key::Escape: answer(Answer::Declined); break;
        case Key::Tab: {
            // The details, don't allow, allow. Nothing is chosen until Tab was pressed.
            std::vector<int> stops{0, 1};
            if (layout.scrollable() > 0) stops.insert(stops.begin(), 2);
            const auto found = std::ranges::find(stops, motion.focus);
            const auto count = static_cast<int>(stops.size());
            const int index = found == stops.end() ? (event.shift ? count - 1 : 0) : (static_cast<int>(found - stops.begin()) + (event.shift ? count - 1 : 1)) % count;
            motion.focus = stops[static_cast<std::size_t>(index)];
            break;
        }
        case Key::Enter: case Key::Space: if (motion.focus == 0 || motion.focus == 1) choose(motion.focus); break;
        case Key::Down: scrollBy(detailLine * 2); break;
        case Key::Up: scrollBy(-detailLine * 2); break;
        case Key::PageDown: scrollBy(layout.block.h - detailLine); break;
        case Key::PageUp: scrollBy(-(layout.block.h - detailLine)); break;
        case Key::Home: scrollBy(-layout.contents); break;
        case Key::End: scrollBy(layout.contents); break;
        case Key::Copy: window->copy(narrow(plainText(request))); break;
        case Key::None: return;
        }
        repaint = true;
    }

    void handleEvents() {
        std::vector<Event> now;
        {
            const std::lock_guard lock(eventMutex);
            now.swap(events);
        }
        for (const auto& event : now) {
            if (!shown) return;
            try {
                handle(event);
            } catch (const std::exception& error) { // An answer that couldn't be saved. The message box asks instead.
                std::cerr << "Approval prompt: " << error.what() << '\n';
                hide();
            }
        }
    }
    void handle(const Event& event) {
        // An event may have waited for a busy main thread, so it counts by when it was made, not by when it arrives.
        const bool settled = sinceOpen >= settleSeconds && event.time - openedAt >= settleSeconds;
        const auto over = [&] { return at(event.x / scale, event.y / scale); };
        switch (event.kind) {
        case Event::Kind::Move: {
            const int before = hovered;
            hover(over());
            if ((before >= 0) != (hovered >= 0)) window->pointer(hovered >= 0);
            break;
        }
        case Event::Kind::Leave: hover(-1); break;
        case Event::Kind::Down:
            pressed = settled ? over() : -1;
            motion.focus = -1;
            repaint = true;
            break;
        case Event::Kind::Up:
            if (const int index = std::exchange(pressed, -1); index >= 0 && index == over()) choose(index);
            break;
        case Event::Kind::Wheel: scrollBy(-event.notches * detailLine * 3 - event.pixels / scale); break;
        case Event::Kind::Key:
            if (settled || (event.key != Key::Enter && event.key != Key::Space && event.key != Key::Escape)) key(event);
            break;
        case Event::Kind::Close:
            if (event.time < openedAt) break; // Meant for the one before.
            sinceOpen = std::max(sinceOpen, settleSeconds);
            answer(Answer::Declined);
            break;
        }
    }

    void createWindows() {
        window = std::make_unique<Window>([this](const Event& event) {
            {
                const std::lock_guard lock(eventMutex);
                events.push_back(event);
            }
            wake.notify_all();
        });
    }
    // Nothing to do: macOS only hides a window from screenshots reliably the first time. The side that takes her
    // pictures leaves the app's windows out itself (tools/mac_screen.py).
    void applyCapture() const {}
#endif
};

ApprovalPrompt::ApprovalPrompt(std::filesystem::path folder, std::filesystem::path fonts) : impl_(std::make_unique<Impl>(std::move(folder), std::move(fonts))) {}
ApprovalPrompt::~ApprovalPrompt() = default;
void ApprovalPrompt::update(ApprovalScene scene) {
    const std::lock_guard lock(impl_->mutex);
    impl_->scene = std::move(scene);
}
std::optional<ApprovalPrompt::Picture> ApprovalPrompt::draw(std::string_view text, const std::filesystem::path& fonts, float scale, const Pose& pose) {
    const auto message = readMessage(text);
    if (!message || !message->closed.empty()) return std::nullopt;
    Canvas canvas(fonts);
    const auto layout = arrange(canvas.fonts, message->request, tallestBlock);
    Motion motion;
    motion.scroll = std::clamp(pose.scroll, 0.0f, layout.scrollable());
    motion.more = linesBelow(layout, motion.scroll) > 0 ? 1.0f : 0.0f;
    if (pose.hovered == 0 || pose.hovered == 1) motion.hover[static_cast<std::size_t>(pose.hovered)] = 1.0f;
    LayeredBitmap bitmap;
    canvas.card(bitmap, layout, motion, scale);
    Picture out{static_cast<int>(bitmap.size.cx), static_cast<int>(bitmap.size.cy), {}, {}, layout.scrollable()};
    const auto* bytes = static_cast<const std::uint8_t*>(bitmap.pixels);
    out.pixels.assign(bytes, bytes + static_cast<std::size_t>(out.width) * out.height * 4);
    for (std::size_t i = 0; i < 2; ++i) {
        const auto& b = layout.buttons[i];
        out.buttons[i] = {std::lround(b.x * scale), std::lround(b.y * scale), std::lround((b.x + b.w) * scale), std::lround((b.y + b.h) * scale)};
    }
    return out;
}

} // namespace waifu
