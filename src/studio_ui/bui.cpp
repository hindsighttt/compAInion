#define IMGUI_DEFINE_MATH_OPERATORS
#include "bui.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>

#include "fonts.hpp"

namespace bui {
namespace {

using namespace ImGui;

ImFont* monoFont = nullptr;
ImGuiStyle baseStyle;
char search[128]{};
bool hadHeader = false;
ImGuiID openMenu = 0;

// Panels draw their background after their contents, on a channel underneath.
struct PanelFrame {
    ImDrawListSplitter splitter;
    ImDrawList* list = nullptr;
    ImGuiID id = 0;
    ImVec2 min;
    float width = 0.0f;
    bool open = false;
    bool measure = false;      // Contents run only to look for search matches.
    bool parentMeasure = false;
    bool disabled = false;
    bool matched = false;
    int depth = 0;
};
PanelFrame panels[8];
int panelDepth = 0;
bool measureOnly = false;

constexpr float rowHeight = 22.0f;
constexpr float rounding = 4.0f;

ImVec4 vec(std::uint32_t c) {
    return {((c >> 24) & 0xff) / 255.0f, ((c >> 16) & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f,
            (c & 0xff) / 255.0f};
}

bool containsNoCase(const char* haystack, const char* needle) {
    if (!needle[0]) return true;
    const std::size_t n = std::strlen(needle);
    for (const char* h = haystack; *h; ++h) {
        std::size_t i = 0;
        while (i < n && h[i] &&
               std::tolower(static_cast<unsigned char>(h[i])) == std::tolower(static_cast<unsigned char>(needle[i])))
            ++i;
        if (i == n) return true;
    }
    return false;
}

const char* labelEnd(const char* label) { return FindRenderedTextEnd(label); }

// Records a search hit for the open panels. Returns whether this label matches.
bool noteMatch(const char* label) {
    if (!searching()) return false;
    std::string visible(label, labelEnd(label));
    if (!containsNoCase(visible.c_str(), search)) return false;
    for (int i = 0; i < panelDepth; ++i) panels[i].matched = true;
    return true;
}

void textIn(ImDrawList* list, const ImRect& rect, const char* text, ImU32 tint, ImVec2 align = {0, 0.5f},
            ImFont* font = nullptr) {
    const char* end = labelEnd(text);
    if (end == text) return;
    if (!font) font = GetFont();
    const float size = GetFontSize();
    const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text, end);
    ImVec2 pos = rect.Min + ImMax(ImVec2(0, 0), (rect.GetSize() - extent) * align);
    if (extent.x > rect.GetWidth()) pos.x = rect.Min.x;
    pos = ImFloor(pos);
    const ImVec4 clip(rect.Min.x, rect.Min.y, rect.Max.x, rect.Max.y);
    list->AddText(font, size, pos, tint, text, end, 0.0f, &clip);
}

float textWidth(const char* text) { return CalcTextSize(text, nullptr, true).x; }

// Every property row: a label column (40%) and a control column.
struct Row {
    ImRect bounds, label, field;
    bool highlight = false;
};

float rowWidth() { return ImMax(1.0f, GetContentRegionAvail().x); }

bool beginRow(const char* label, float height, Row& row, bool labelColumn = true) {
    row.highlight = noteMatch(label);
    if (measureOnly) return false;
    auto* window = GetCurrentWindow();
    if (window->SkipItems) return false;
    const ImVec2 pos = GetCursorScreenPos();
    // Inside a panel the rows keep a margin on the right to mirror the indent on the left.
    const float width = ImMax(1.0f, rowWidth() - (panelDepth > 0 ? px(10) : 0.0f));
    row.bounds = ImRect(pos, pos + ImVec2(width, height));
    if (labelColumn) {
        const float split = ImFloor(width * 0.4f);
        row.label = ImRect(pos, pos + ImVec2(split - px(8), height));
        row.field = ImRect(pos + ImVec2(split, 0), row.bounds.Max);
    } else {
        row.label = ImRect(pos, pos);
        row.field = row.bounds;
    }
    return true;
}

void drawLabel(const Row& row, const char* label) {
    if (row.label.GetWidth() <= 0.0f) return;
    const ImU32 tint = row.highlight ? lighten(theme::selection, 55) : color(theme::text, 0.86f);
    textIn(GetWindowDrawList(), row.label, label, tint, {1.0f, 0.5f});
}

void finishRow(const Row& row) {
    ItemSize(row.bounds.GetSize());
    Dummy({0, px(1)});
}

void fieldShape(ImDrawList* list, const ImRect& rect, ImU32 fill, ImDrawFlags corners = ImDrawFlags_RoundCornersAll) {
    list->AddRectFilled(rect.Min + ImVec2(0, px(1)), rect.Max + ImVec2(0, px(1)), color(theme::emboss), px(rounding),
                        corners);
    list->AddRectFilled(rect.Min, rect.Max, fill, px(rounding), corners);
}

template<class T>
bool numberBox(const char* idLabel, const ImRect& bb, T* value, T min, T max, const char* format, bool slider,
               float speed, ImDrawFlags corners) {
    ImGuiContext& g = *GImGui;
    auto* window = g.CurrentWindow;
    const ImGuiID id = window->GetID(idLabel);
    if (!ItemAdd(bb, id, &bb, ImGuiItemFlags_Inputable)) return false;
    constexpr ImGuiDataType type = std::is_same_v<T, int> ? ImGuiDataType_S32 : ImGuiDataType_Float;
    const bool hovered = ItemHoverable(bb, id, g.LastItemData.ItemFlags);
    auto* storage = GetStateStorage();
    const ImGuiID startKey = id + 1, valueKey = id + 2, dragKey = id + 3;
    bool editing = TempInputIsActive(id);
    bool startEdit = false;
    bool changed = false;
    const float arrowZone = px(16);

    if (!editing) {
        if (hovered && IsMouseClicked(ImGuiMouseButton_Left)) {
            SetActiveID(id, window);
            SetFocusID(id, window);
            FocusWindow(window);
            storage->SetFloat(startKey, g.IO.MousePos.x);
            storage->SetFloat(valueKey, static_cast<float>(*value));
            storage->SetBool(dragKey, false);
            if (g.IO.KeyCtrl) startEdit = true;
        }
        if (g.ActiveId == id && !startEdit) {
            if (IsMouseDown(ImGuiMouseButton_Left)) {
                float dx = g.IO.MousePos.x - storage->GetFloat(startKey);
                if (!storage->GetBool(dragKey) && std::fabs(dx) > px(3)) {
                    storage->SetBool(dragKey, true);
                    storage->SetFloat(startKey, g.IO.MousePos.x);
                    dx = 0.0f;
                }
                if (storage->GetBool(dragKey)) {
                    const float precision = g.IO.KeyShift ? 0.1f : 1.0f;
                    const float range = static_cast<float>(max - min);
                    double next = storage->GetFloat(valueKey) +
                        (slider ? dx / ImMax(1.0f, bb.GetWidth()) * range : dx * speed) * precision;
                    if (g.IO.KeyCtrl && slider) {
                        const double step = range / 20.0;
                        next = std::round(next / step) * step;
                    }
                    if (min < max) next = ImClamp(next, static_cast<double>(min), static_cast<double>(max));
                    const T result = std::is_same_v<T, int> ? static_cast<T>(std::lround(next)) : static_cast<T>(next);
                    if (result != *value) {
                        *value = result;
                        changed = true;
                        MarkItemEdited(id);
                    }
                    SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                }
            } else {
                const bool dragged = storage->GetBool(dragKey);
                ClearActiveID();
                if (!dragged && hovered) {
                    const float x = g.IO.MousePos.x;
                    const T step = std::is_same_v<T, int> ? T(1) : static_cast<T>(speed * 10.0f);
                    if (!slider && x < bb.Min.x + arrowZone) {
                        *value = min < max ? ImClamp(static_cast<T>(*value - step), min, max) : static_cast<T>(*value - step);
                        changed = true;
                    } else if (!slider && x > bb.Max.x - arrowZone) {
                        *value = min < max ? ImClamp(static_cast<T>(*value + step), min, max) : static_cast<T>(*value + step);
                        changed = true;
                    } else {
                        startEdit = true;
                    }
                }
            }
        }
        if (g.NavActivateId == id) startEdit = true;
    }
    if (startEdit && !editing) {
        g.NavActivateId = id;
        g.NavActivateFlags = ImGuiActivateFlags_PreferInput;
        editing = true;
    }

    auto* list = GetWindowDrawList();
    if (editing) {
        fieldShape(list, bb, color(theme::fieldActive), corners);
        PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        PushStyleVar(ImGuiStyleVar_FramePadding, {px(6), (bb.GetHeight() - GetFontSize()) * 0.5f});
        changed |= TempInputScalar(bb, id, idLabel, type, value, format, min < max ? &min : nullptr,
                                   min < max ? &max : nullptr);
        PopStyleVar();
        PopStyleColor();
        return changed;
    }

    const bool active = g.ActiveId == id;
    fieldShape(list, bb, color(hovered || active ? theme::fieldHover : theme::field), corners);
    if (slider && max > min) {
        const float t = ImSaturate(static_cast<float>(*value - min) / static_cast<float>(max - min));
        if (t > 0.0f) {
            list->PushClipRect(bb.Min, {bb.Min.x + bb.GetWidth() * t, bb.Max.y}, true);
            list->AddRectFilled(bb.Min, bb.Max, color(theme::selection), px(rounding), corners);
            list->PopClipRect();
        }
    }
    char display[64];
    DataTypeFormatString(display, IM_ARRAYSIZE(display), type, value, format);
    textIn(list, bb, display, color(theme::text), {0.5f, 0.5f});
    if (!slider && hovered && !active) {
        const float cy = bb.GetCenter().y;
        const ImU32 arrow = color(theme::text, 0.75f);
        const float a = px(3.5f);
        list->AddTriangleFilled({bb.Min.x + px(6), cy}, {bb.Min.x + px(6) + a, cy - a}, {bb.Min.x + px(6) + a, cy + a}, arrow);
        list->AddTriangleFilled({bb.Max.x - px(6), cy}, {bb.Max.x - px(6) - a, cy - a}, {bb.Max.x - px(6) - a, cy + a}, arrow);
    }
    return changed;
}

void pushPopupStyle() {
    PushStyleVar(ImGuiStyleVar_WindowPadding, {px(4), px(4)});
    PushStyleVar(ImGuiStyleVar_PopupRounding, px(5));
    PushStyleVar(ImGuiStyleVar_ItemSpacing, {px(4), px(1)});
}
void popPopupStyle() { PopStyleVar(3); }

std::uint32_t packRgb(const std::array<float, 3>& rgb, std::uint8_t alpha = 0xff) {
    const auto ch = [](float v) { return static_cast<std::uint32_t>(std::lround(ImClamp(v, 0.0f, 1.0f) * 255.0f)); };
    return (ch(rgb[0]) << 24) | (ch(rgb[1]) << 16) | (ch(rgb[2]) << 8) | alpha;
}

std::uint32_t withAlpha(std::uint32_t rgba, std::uint8_t alpha) {
    return (rgba & 0xffffff00u) | alpha;
}

std::uint32_t shiftRgb(std::uint32_t rgba, int delta) {
    const auto ch = [&](int shift) {
        const int v = static_cast<int>((rgba >> shift) & 0xff) + delta;
        return static_cast<std::uint32_t>(ImClamp(v, 0, 255)) << shift;
    };
    return ch(24) | ch(16) | ch(8) | (rgba & 0xff);
}

std::uint32_t blendRgb(std::uint32_t a, std::uint32_t b, float t) {
    const auto ch = [&](int shift) {
        const float ca = static_cast<float>((a >> shift) & 0xff);
        const float cb = static_cast<float>((b >> shift) & 0xff);
        return static_cast<std::uint32_t>(std::lround(ImClamp(ca + (cb - ca) * t, 0.0f, 255.0f))) << shift;
    };
    return ch(24) | ch(16) | ch(8) | (a & 0xff);
}

void syncImGuiColors(ImGuiStyle& style) {
    auto* c = style.Colors;
    c[ImGuiCol_Text] = vec(theme::text);
    c[ImGuiCol_TextDisabled] = vec(theme::textDim);
    c[ImGuiCol_WindowBg] = vec(theme::editorBorder);
    c[ImGuiCol_ChildBg] = {0, 0, 0, 0};
    c[ImGuiCol_PopupBg] = vec(theme::menuBack);
    c[ImGuiCol_Border] = vec(theme::menuOutline);
    c[ImGuiCol_BorderShadow] = {0, 0, 0, 0};
    c[ImGuiCol_FrameBg] = vec(theme::textField);
    c[ImGuiCol_FrameBgHovered] = vec(theme::fieldHover);
    c[ImGuiCol_FrameBgActive] = vec(theme::fieldActive);
    c[ImGuiCol_TitleBg] = vec(theme::editorBorder);
    c[ImGuiCol_TitleBgActive] = vec(theme::editorBorder);
    c[ImGuiCol_MenuBarBg] = vec(theme::topBar);
    c[ImGuiCol_ScrollbarBg] = {0, 0, 0, 0};
    c[ImGuiCol_ScrollbarGrab] = vec(withAlpha(blendRgb(theme::panel, theme::textDim, 0.42f), 0x99));
    c[ImGuiCol_ScrollbarGrabHovered] = vec(withAlpha(blendRgb(theme::panel, theme::textDim, 0.56f), 0xcc));
    c[ImGuiCol_ScrollbarGrabActive] = vec(withAlpha(blendRgb(theme::panel, theme::textDim, 0.70f), 0xff));
    c[ImGuiCol_CheckMark] = vec(0xffffffff);
    c[ImGuiCol_SliderGrab] = vec(theme::selection);
    c[ImGuiCol_SliderGrabActive] = vec(shiftRgb(theme::selection, 20));
    c[ImGuiCol_Button] = vec(theme::field);
    c[ImGuiCol_ButtonHovered] = vec(theme::fieldHover);
    c[ImGuiCol_ButtonActive] = vec(theme::selection);
    c[ImGuiCol_Header] = vec(withAlpha(theme::selection, 0x99));
    c[ImGuiCol_HeaderHovered] = vec(theme::selection);
    c[ImGuiCol_HeaderActive] = vec(theme::selection);
    c[ImGuiCol_Separator] = vec(theme::editorBorder);
    c[ImGuiCol_SeparatorHovered] = vec(theme::outline);
    c[ImGuiCol_SeparatorActive] = vec(theme::selection);
    c[ImGuiCol_ResizeGrip] = {0, 0, 0, 0};
    c[ImGuiCol_ResizeGripHovered] = {0, 0, 0, 0};
    c[ImGuiCol_ResizeGripActive] = {0, 0, 0, 0};
    c[ImGuiCol_DockingEmptyBg] = vec(theme::editorBorder);
    c[ImGuiCol_DockingPreview] = vec(withAlpha(theme::selection, 0x66));
    c[ImGuiCol_TextSelectedBg] = vec(withAlpha(theme::selection, 0x99));
    c[ImGuiCol_NavCursor] = vec(theme::selection);
    c[ImGuiCol_ModalWindowDimBg] = vec(0x00000066);
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Setup & Theme

ThemeSettings themePreset(int index) {
    ThemeSettings s;
    if (index == 1) {
        // Obsidian: ultra-dark OLED canvas (#070708), cool obsidian surfaces (#111114 / #15151a), crisp teal accent.
        s.preset = 1;
        s.background = {0x07 / 255.0f, 0x07 / 255.0f, 0x08 / 255.0f};
        s.surface = {0x11 / 255.0f, 0x11 / 255.0f, 0x14 / 255.0f};
        s.panel = {0x15 / 255.0f, 0x15 / 255.0f, 0x1a / 255.0f};
        s.control = {0x1f / 255.0f, 0x1f / 255.0f, 0x24 / 255.0f};
        s.border = {0x25 / 255.0f, 0x25 / 255.0f, 0x2c / 255.0f};
        s.accent = {0x3b / 255.0f, 0xa8 / 255.0f, 0x9c / 255.0f};
        s.text = {0xe8 / 255.0f, 0xe8 / 255.0f, 0xed / 255.0f};
        s.textDim = {0x8e / 255.0f, 0x8e / 255.0f, 0x98 / 255.0f};
    }
    return s;
}

void applyTheme(const ThemeSettings& s) {
    const std::uint32_t bg = packRgb(s.background);
    const std::uint32_t surf = packRgb(s.surface);
    const std::uint32_t pnl = packRgb(s.panel);
    const std::uint32_t ctrl = packRgb(s.control);
    const std::uint32_t brd = packRgb(s.border);
    const std::uint32_t acc = packRgb(s.accent);
    const std::uint32_t txt = packRgb(s.text);
    const std::uint32_t dim = packRgb(s.textDim);

    theme::editorBorder = bg;
    theme::topBar = blendRgb(bg, surf, 0.85f);
    theme::header = blendRgb(surf, pnl, 0.5f);
    theme::region = surf;
    theme::viewport = surf;
    theme::outliner = surf;
    theme::panel = pnl;
    theme::navBar = blendRgb(bg, surf, 0.45f);
    theme::field = ctrl;
    theme::fieldHover = shiftRgb(ctrl, 10);
    theme::fieldActive = blendRgb(bg, surf, 0.25f);
    theme::textField = blendRgb(bg, surf, 0.25f);
    theme::menuField = blendRgb(surf, pnl, 0.5f);
    theme::menuBack = surf;
    theme::menuOutline = brd;
    theme::outline = brd;
    theme::selection = acc;
    theme::text = txt;
    theme::textDim = dim;
    theme::textMuted = blendRgb(dim, surf, 0.3f);
    theme::tooltip = blendRgb(bg, surf, 0.2f);
    theme::scrubbing = blendRgb(bg, surf, 0.2f);
    theme::outlinerActive = blendRgb(surf, acc, 0.45f);
    theme::outlinerSelected = blendRgb(surf, acc, 0.22f);

    syncImGuiColors(baseStyle);
    if (ImGui::GetCurrentContext()) syncImGuiColors(GetStyle());
}

void setup(float scale) {
    auto& io = GetIO();
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    io.FontDefault = io.Fonts->AddFontFromMemoryTTF(instrument_sans_data.data(),
        static_cast<int>(instrument_sans_data.size()), 14.0f, &config);
    monoFont = io.Fonts->AddFontFromMemoryTTF(jetbrains_data.data(), static_cast<int>(jetbrains_data.size()), 14.0f,
                                              &config);

    auto& style = GetStyle();
    StyleColorsDark(&style);
    style.WindowPadding = {8, 8};
    style.FramePadding = {6, 3};
    style.ItemSpacing = {4, 2};
    style.ItemInnerSpacing = {4, 4};
    style.IndentSpacing = 14;
    style.WindowRounding = 0;
    style.ChildRounding = 0;
    style.FrameRounding = rounding;
    style.PopupRounding = 5;
    style.GrabRounding = rounding;
    style.ScrollbarRounding = 4;
    style.ScrollbarSize = 8;
    style.TabRounding = 4;
    style.WindowBorderSize = 0;
    style.ChildBorderSize = 0;
    style.PopupBorderSize = 1;
    style.FrameBorderSize = 0;
    style.DockingSeparatorSize = 3;
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.DisabledAlpha = 0.45f;

    baseStyle = style;
    applyTheme(themePreset(0));
    setScale(scale);
}

void setScale(float scale) {
    auto& style = GetStyle();
    style = baseStyle;
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
}

float px(float units) { return std::round(units * GetStyle().FontScaleDpi); }
ImFont* mono() { return monoFont; }

ImU32 color(std::uint32_t rgba, float alpha) {
    ImVec4 v = vec(rgba);
    v.w *= alpha * GetStyle().Alpha;
    return ColorConvertFloat4ToU32(v);
}

ImU32 lighten(std::uint32_t rgba, int amount) {
    const auto channel = [&](int shift) {
        const int value = static_cast<int>((rgba >> shift) & 0xff) + amount;
        return static_cast<std::uint32_t>(ImClamp(value, 0, 255)) << shift;
    };
    return color(channel(24) | channel(16) | channel(8) | (rgba & 0xff));
}

void setSearch(const char* text) {
    std::snprintf(search, sizeof(search), "%s", text ? text : "");
}
bool searching() { return search[0] != '\0'; }
bool measuring() { return measureOnly; }

// ---------------------------------------------------------------------------------------------
// Icons, drawn as vector shapes so they stay sharp at any scale.

void drawIcon(ImDrawList* d, Icon icon, ImVec2 c, float s, ImU32 t) {
    const float h = s * 0.5f;
    const float th = ImMax(1.0f, s / 11.0f);
    const auto p = [&](float x, float y) { return ImVec2(c.x + x * h, c.y + y * h); };
    const auto line = [&](float x0, float y0, float x1, float y1, float w = 0.0f) {
        d->AddLine(p(x0, y0), p(x1, y1), t, w > 0 ? w : th);
    };
    const auto chevron = [&](float rot) {
        const ImVec2 a = ImRotate({-0.35f, -0.18f}, std::cos(rot), std::sin(rot));
        const ImVec2 b = ImRotate({0.0f, 0.18f}, std::cos(rot), std::sin(rot));
        const ImVec2 e = ImRotate({0.35f, -0.18f}, std::cos(rot), std::sin(rot));
        const ImVec2 pts[]{p(a.x, a.y), p(b.x, b.y), p(e.x, e.y)};
        d->AddPolyline(pts, 3, t, 0, th * 1.2f);
    };
    const auto camera = [&]() {
        d->AddRect(p(-0.8f, -0.45f), p(0.3f, 0.45f), t, h * 0.12f, 0, th);
        const ImVec2 lens[]{p(0.3f, -0.1f), p(0.85f, -0.45f), p(0.85f, 0.45f), p(0.3f, 0.1f)};
        d->AddConvexPolyFilled(lens, 4, t);
    };
    const auto cube = [&]() {
        const ImVec2 hex[]{p(0, -0.85f), p(0.75f, -0.42f), p(0.75f, 0.42f), p(0, 0.85f), p(-0.75f, 0.42f), p(-0.75f, -0.42f)};
        d->AddPolyline(hex, 6, t, ImDrawFlags_Closed, th);
        line(0, 0, 0, 0.85f);
        line(0, 0, 0.75f, -0.42f);
        line(0, 0, -0.75f, -0.42f);
    };
    const auto sphere = [&](ImU32 fill) {
        d->AddCircleFilled(c, h * 0.78f, fill, 24);
        d->AddCircleFilled(p(-0.25f, -0.28f), h * 0.2f, IM_COL32(255, 255, 255, 110), 12);
    };
    const auto magnifier = [&]() {
        d->AddCircle(p(-0.15f, -0.15f), h * 0.5f, t, 20, th * 1.2f);
        line(0.22f, 0.22f, 0.75f, 0.75f, th * 1.6f);
    };
    switch (icon) {
    case Icon::None: break;
    case Icon::Chat:
        d->AddRect(p(-0.82f, -0.68f), p(0.82f, 0.42f), t, h * 0.35f, 0, th);
        d->AddTriangleFilled(p(-0.42f, 0.38f), p(-0.08f, 0.38f), p(-0.55f, 0.82f), t);
        break;
    case Icon::Logo: {
        // The website's mark: a speech bubble with two eyes, from its 24-unit SVG.
        const auto mark = [&](float x, float y) { return p(x / 12.0f - 1.0f, y / 12.0f - 1.0f); };
        d->AddCircleFilled(c, h * 0.875f, t, 32);
        d->AddTriangleFilled(mark(7.3f, 21.4f), mark(2.0f, 22.5f), mark(3.2f, 17.5f), t);
        const ImU32 eyes = color(0x1c0a12ff);
        d->AddRectFilled(mark(7.6f, 8.6f), mark(10.1f, 14.6f), eyes, h * 0.104f);
        d->AddRectFilled(mark(13.9f, 8.6f), mark(16.4f, 14.6f), eyes, h * 0.104f);
        break;
    }
    case Icon::Scene:
        d->AddCircle(p(-0.25f, 0.2f), h * 0.5f, t, 20, th);
        { const ImVec2 tri[]{p(0.35f, -0.8f), p(0.85f, 0.15f), p(-0.15f, 0.15f)}; d->AddTriangleFilled(tri[0], tri[1], tri[2], t); }
        break;
    case Icon::Collection:
        d->AddRect(p(-0.8f, -0.6f), p(0.8f, 0.7f), t, h * 0.15f, 0, th);
        d->AddRectFilled(p(-0.8f, -0.6f), p(0.8f, -0.25f), t, h * 0.15f, ImDrawFlags_RoundCornersTop);
        break;
    case Icon::Object:
    case Icon::Viewport3D: cube(); break;
    case Icon::Mesh: {
        const ImVec2 tri[]{p(0, -0.75f), p(0.8f, 0.65f), p(-0.8f, 0.65f)};
        d->AddPolyline(tri, 3, t, ImDrawFlags_Closed, th);
        for (const auto& v : tri) d->AddCircleFilled(v, th * 1.6f, t);
        break;
    }
    case Icon::Armature:
        line(-0.5f, 0.5f, 0.5f, -0.5f, th * 1.6f);
        d->AddCircleFilled(p(-0.55f, 0.55f), h * 0.25f, t);
        d->AddCircleFilled(p(0.55f, -0.55f), h * 0.25f, t);
        break;
    case Icon::Material:
    case Icon::Look: sphere(t); break;
    case Icon::Camera:
    case Icon::CameraRestrict: camera(); break;
    case Icon::Light:
        d->AddCircle(p(0, -0.2f), h * 0.5f, t, 20, th);
        line(-0.25f, 0.55f, 0.25f, 0.55f);
        line(-0.18f, 0.78f, 0.18f, 0.78f);
        break;
    case Icon::Sun:
    case Icon::LightTool:
        d->AddCircleFilled(c, h * 0.32f, t, 16);
        for (int i = 0; i < 8; ++i) {
            const float a = i * IM_PI / 4.0f;
            line(std::cos(a) * 0.55f, std::sin(a) * 0.55f, std::cos(a) * 0.85f, std::sin(a) * 0.85f);
        }
        break;
    case Icon::Eye:
        d->AddBezierQuadratic(p(-0.9f, 0), p(0, -0.85f), p(0.9f, 0), t, th);
        d->AddBezierQuadratic(p(-0.9f, 0), p(0, 0.85f), p(0.9f, 0), t, th);
        d->AddCircleFilled(c, h * 0.27f, t, 12);
        break;
    case Icon::EyeOff:
        d->AddBezierQuadratic(p(-0.9f, -0.1f), p(0, 0.7f), p(0.9f, -0.1f), t, th);
        line(-0.45f, 0.25f, -0.6f, 0.55f);
        line(0, 0.33f, 0, 0.65f);
        line(0.45f, 0.25f, 0.6f, 0.55f);
        break;
    case Icon::Render:
        d->AddRect(p(-0.85f, -0.55f), p(0.85f, 0.65f), t, h * 0.15f, 0, th);
        d->AddRectFilled(p(-0.45f, -0.8f), p(0.1f, -0.55f), t);
        d->AddCircle(p(0, 0.05f), h * 0.33f, t, 16, th);
        break;
    case Icon::Animation:
        d->AddRect(p(-0.85f, -0.6f), p(0.85f, 0.6f), t, 0, 0, th);
        for (int i = 0; i < 4; ++i) {
            const float x = -0.6f + i * 0.4f;
            d->AddRectFilled(p(x - 0.08f, -0.48f), p(x + 0.08f, -0.3f), t);
            d->AddRectFilled(p(x - 0.08f, 0.3f), p(x + 0.08f, 0.48f), t);
        }
        break;
    case Icon::Action:
    case Icon::ClipLibrary: {
        const ImVec2 dia[]{p(0, -0.7f), p(0.7f, 0), p(0, 0.7f), p(-0.7f, 0)};
        d->AddConvexPolyFilled(dia, 4, t);
        break;
    }
    case Icon::Personality:
        d->AddRectFilled(p(-0.85f, -0.7f), p(0.85f, 0.45f), t, h * 0.35f);
        { const ImVec2 tail[]{p(-0.5f, 0.3f), p(-0.05f, 0.4f), p(-0.6f, 0.85f)}; d->AddTriangleFilled(tail[0], tail[1], tail[2], t); }
        for (int i = -1; i <= 1; ++i) d->AddCircleFilled(p(i * 0.42f, -0.12f), h * 0.11f, IM_COL32(30, 30, 30, 255));
        break;
    case Icon::Voice: {
        const ImVec2 body[]{p(-0.85f, -0.3f), p(-0.45f, -0.3f), p(0, -0.7f), p(0, 0.7f), p(-0.45f, 0.3f), p(-0.85f, 0.3f)};
        d->AddConvexPolyFilled(body, 6, t);
        d->PathArcTo(p(0.05f, 0), h * 0.4f, -0.9f, 0.9f, 10);
        d->PathStroke(t, 0, th);
        d->PathArcTo(p(0.05f, 0), h * 0.75f, -0.9f, 0.9f, 12);
        d->PathStroke(t, 0, th);
        break;
    }
    case Icon::Microphone:
        d->AddRectFilled(p(-0.28f, -0.85f), p(0.28f, 0.2f), t, h * 0.28f);
        d->PathArcTo(p(0, -0.05f), h * 0.55f, 0.0f, IM_PI, 14);
        d->PathStroke(t, 0, th);
        line(0, 0.5f, 0, 0.85f);
        line(-0.35f, 0.85f, 0.35f, 0.85f);
        break;
    case Icon::Desktop:
    case Icon::Live:
        d->AddRect(p(-0.85f, -0.7f), p(0.85f, 0.4f), t, h * 0.1f, 0, th);
        line(0, 0.4f, 0, 0.75f);
        line(-0.4f, 0.78f, 0.4f, 0.78f);
        if (icon == Icon::Live) d->AddCircleFilled(p(0, -0.15f), h * 0.22f, t);
        break;
    case Icon::Keyboard:
        d->AddRect(p(-0.9f, -0.5f), p(0.9f, 0.5f), t, h * 0.12f, 0, th);
        for (int row = 0; row < 2; ++row)
            for (int col = 0; col < 4; ++col)
                d->AddRectFilled(p(-0.62f + col * 0.4f - 0.08f, -0.25f + row * 0.3f - 0.07f),
                                 p(-0.62f + col * 0.4f + 0.08f, -0.25f + row * 0.3f + 0.07f), t);
        break;
    case Icon::Diagnostics: {
        const ImVec2 pts[]{p(-0.9f, 0.1f), p(-0.45f, 0.1f), p(-0.25f, -0.6f), p(0.1f, 0.65f), p(0.35f, -0.1f), p(0.9f, -0.1f)};
        d->AddPolyline(pts, 6, t, 0, th * 1.2f);
        break;
    }
    case Icon::Select: {
        const ImVec2 arrow[]{p(-0.55f, -0.85f), p(0.55f, 0.15f), p(0.05f, 0.18f), p(0.3f, 0.75f), p(0.1f, 0.85f),
                             p(-0.15f, 0.3f), p(-0.55f, 0.6f)};
        d->AddConcavePolyFilled(arrow, 7, t);
        break;
    }
    case Icon::Cursor:
        d->AddCircle(c, h * 0.5f, t, 20, th);
        line(0, -0.9f, 0, -0.6f); line(0, 0.6f, 0, 0.9f); line(-0.9f, 0, -0.6f, 0); line(0.6f, 0, 0.9f, 0);
        break;
    case Icon::Move:
        line(-0.8f, 0, 0.8f, 0); line(0, -0.8f, 0, 0.8f);
        for (int i = 0; i < 4; ++i) {
            const float a = i * IM_PI / 2.0f, ca = std::cos(a), sa = std::sin(a);
            const ImVec2 tip = p(ca * 0.9f, sa * 0.9f);
            const ImVec2 l = p(ca * 0.6f - sa * 0.22f, sa * 0.6f + ca * 0.22f);
            const ImVec2 r = p(ca * 0.6f + sa * 0.22f, sa * 0.6f - ca * 0.22f);
            d->AddTriangleFilled(tip, l, r, t);
        }
        break;
    case Icon::Orbit:
        d->PathArcTo(c, h * 0.62f, 0.4f, IM_PI * 1.75f, 20);
        d->PathStroke(t, 0, th * 1.2f);
        d->AddTriangleFilled(p(0.62f + 0.3f, 0.2f), p(0.62f - 0.3f, 0.2f), p(0.62f, 0.62f), t);
        break;
    case Icon::Pan:
        d->AddRectFilled(p(-0.45f, -0.1f), p(0.5f, 0.8f), t, h * 0.3f);
        for (int i = 0; i < 4; ++i) {
            const float x = -0.38f + i * 0.27f;
            d->AddRectFilled(p(x - 0.09f, -0.75f + (i == 0 || i == 3 ? 0.2f : 0.0f)), p(x + 0.09f, 0.1f), t, h * 0.09f);
        }
        break;
    case Icon::Zoom:
        magnifier();
        line(-0.35f, -0.15f, 0.05f, -0.15f); line(-0.15f, -0.35f, -0.15f, 0.05f);
        break;
    case Icon::Search: magnifier(); break;
    case Icon::Frame:
        line(-0.85f, -0.85f, -0.4f, -0.85f); line(-0.85f, -0.85f, -0.85f, -0.4f);
        line(0.85f, -0.85f, 0.4f, -0.85f); line(0.85f, -0.85f, 0.85f, -0.4f);
        line(-0.85f, 0.85f, -0.4f, 0.85f); line(-0.85f, 0.85f, -0.85f, 0.4f);
        line(0.85f, 0.85f, 0.4f, 0.85f); line(0.85f, 0.85f, 0.85f, 0.4f);
        d->AddCircleFilled(c, h * 0.2f, t);
        break;
    case Icon::Pin:
        d->AddCircleFilled(p(0.2f, -0.35f), h * 0.35f, t);
        line(0.0f, -0.1f, -0.7f, 0.7f, th * 1.3f);
        break;
    case Icon::ChevronDown: chevron(0.0f); break;
    case Icon::ChevronRight: chevron(-IM_PI * 0.5f); break;
    case Icon::Grip:
        for (int row = 0; row < 2; ++row)
            for (int col = 0; col < 4; ++col) d->AddCircleFilled(p(-0.6f + col * 0.4f, -0.2f + row * 0.4f), th * 0.8f, t);
        break;
    case Icon::Play: d->AddTriangleFilled(p(-0.5f, -0.7f), p(0.7f, 0), p(-0.5f, 0.7f), t); break;
    case Icon::PlayReverse: d->AddTriangleFilled(p(0.5f, -0.7f), p(-0.7f, 0), p(0.5f, 0.7f), t); break;
    case Icon::Pause:
        d->AddRectFilled(p(-0.55f, -0.7f), p(-0.15f, 0.7f), t);
        d->AddRectFilled(p(0.15f, -0.7f), p(0.55f, 0.7f), t);
        break;
    case Icon::JumpStart:
        d->AddRectFilled(p(-0.75f, -0.65f), p(-0.5f, 0.65f), t);
        d->AddTriangleFilled(p(0.65f, -0.65f), p(-0.4f, 0), p(0.65f, 0.65f), t);
        break;
    case Icon::JumpEnd:
        d->AddRectFilled(p(0.5f, -0.65f), p(0.75f, 0.65f), t);
        d->AddTriangleFilled(p(-0.65f, -0.65f), p(0.4f, 0), p(-0.65f, 0.65f), t);
        break;
    case Icon::PrevKey: {
        d->AddTriangleFilled(p(0.0f, -0.55f), p(-0.8f, 0), p(0.0f, 0.55f), t);
        const ImVec2 dia[]{p(0.45f, -0.45f), p(0.85f, 0), p(0.45f, 0.45f), p(0.05f, 0)};
        d->AddConvexPolyFilled(dia, 4, t);
        break;
    }
    case Icon::NextKey: {
        d->AddTriangleFilled(p(0.0f, -0.55f), p(0.8f, 0), p(0.0f, 0.55f), t);
        const ImVec2 dia[]{p(-0.45f, -0.45f), p(-0.05f, 0), p(-0.45f, 0.45f), p(-0.85f, 0)};
        d->AddConvexPolyFilled(dia, 4, t);
        break;
    }
    case Icon::Loop:
        d->PathArcTo(c, h * 0.6f, IM_PI * 0.15f, IM_PI * 0.95f, 12); d->PathStroke(t, 0, th * 1.2f);
        d->PathArcTo(c, h * 0.6f, IM_PI * 1.15f, IM_PI * 1.95f, 12); d->PathStroke(t, 0, th * 1.2f);
        d->AddTriangleFilled(p(-0.85f, -0.05f), p(-0.35f, -0.05f), p(-0.6f, -0.45f), t);
        d->AddTriangleFilled(p(0.85f, 0.05f), p(0.35f, 0.05f), p(0.6f, 0.45f), t);
        break;
    case Icon::ViewFinal: sphere(t); break;
    case Icon::ViewAO:
        d->AddCircleFilled(c, h * 0.78f, IM_COL32(70, 70, 70, 255), 24);
        d->AddCircleFilled(p(-0.12f, -0.12f), h * 0.55f, IM_COL32(150, 150, 150, 255), 24);
        d->AddCircleFilled(p(-0.22f, -0.22f), h * 0.3f, IM_COL32(220, 220, 220, 255), 24);
        break;
    case Icon::ViewNormals:
        d->PathLineTo(c); d->PathArcTo(c, h * 0.78f, -IM_PI * 0.5f, IM_PI * 0.17f, 10); d->PathFillConvex(IM_COL32(120, 140, 255, 255));
        d->PathLineTo(c); d->PathArcTo(c, h * 0.78f, IM_PI * 0.17f, IM_PI * 0.83f, 10); d->PathFillConvex(IM_COL32(130, 230, 140, 255));
        d->PathLineTo(c); d->PathArcTo(c, h * 0.78f, IM_PI * 0.83f, IM_PI * 1.5f, 10); d->PathFillConvex(IM_COL32(240, 120, 140, 255));
        break;
    case Icon::ViewDepth:
        for (int i = 0; i < 4; ++i) {
            const int shade = 230 - i * 50;
            d->PushClipRect(p(-1, -0.78f + i * 0.39f), p(1, -0.78f + (i + 1) * 0.39f), true);
            d->AddCircleFilled(c, h * 0.78f, IM_COL32(shade, shade, shade, 255), 24);
            d->PopClipRect();
        }
        break;
    case Icon::ViewShadow:
        d->AddCircleFilled(c, h * 0.78f, IM_COL32(200, 200, 200, 255), 24);
        d->PathArcTo(c, h * 0.78f, -IM_PI * 0.25f, IM_PI * 0.75f, 14); d->PathFillConvex(IM_COL32(60, 60, 60, 255));
        break;
    case Icon::Outliner:
        for (int i = 0; i < 3; ++i) {
            const float y = -0.6f + i * 0.6f, x = i == 0 ? -0.85f : -0.45f;
            d->AddRectFilled(p(x, y - 0.12f), p(x + 0.25f, y + 0.12f), t);
            line(x + 0.4f, y, 0.85f, y, th * 1.2f);
        }
        break;
    case Icon::Properties:
        d->AddRect(p(-0.8f, -0.8f), p(0.8f, 0.8f), t, h * 0.12f, 0, th);
        for (int i = 0; i < 3; ++i) line(-0.45f, -0.4f + i * 0.4f, 0.45f, -0.4f + i * 0.4f);
        break;
    case Icon::Timeline:
        d->AddCircle(c, h * 0.78f, t, 20, th);
        line(0, 0, 0, -0.5f); line(0, 0, 0.35f, 0.2f);
        break;
    case Icon::TextEditor:
        d->AddRect(p(-0.65f, -0.85f), p(0.65f, 0.85f), t, h * 0.1f, 0, th);
        for (int i = 0; i < 4; ++i) line(-0.38f, -0.48f + i * 0.32f, i == 3 ? 0.1f : 0.38f, -0.48f + i * 0.32f);
        break;
    case Icon::Filter: {
        const ImVec2 funnel[]{p(-0.85f, -0.7f), p(0.85f, -0.7f), p(0.15f, 0.1f), p(0.15f, 0.75f), p(-0.15f, 0.6f), p(-0.15f, 0.1f)};
        d->AddConcavePolyFilled(funnel, 6, t);
        break;
    }
    case Icon::Check: {
        const ImVec2 pts[]{p(-0.6f, 0.0f), p(-0.15f, 0.45f), p(0.65f, -0.45f)};
        d->AddPolyline(pts, 3, t, 0, th * 1.6f);
        break;
    }
    case Icon::Close: line(-0.55f, -0.55f, 0.55f, 0.55f, th * 1.3f); line(0.55f, -0.55f, -0.55f, 0.55f, th * 1.3f); break;
    case Icon::Plus: line(-0.65f, 0, 0.65f, 0, th * 1.3f); line(0, -0.65f, 0, 0.65f, th * 1.3f); break;
    case Icon::Character:
        d->AddCircleFilled(p(0, -0.45f), h * 0.33f, t, 16);
        d->PathArcTo(p(0, 0.85f), h * 0.75f, IM_PI, IM_PI * 2.0f, 16);
        d->PathFillConvex(t);
        break;
    case Icon::Gear:
        for (int i = 0; i < 8; ++i) {
            const float a = i * IM_PI / 4.0f;
            d->AddLine(p(std::cos(a) * 0.45f, std::sin(a) * 0.45f), p(std::cos(a) * 0.85f, std::sin(a) * 0.85f), t, th * 2.2f);
        }
        d->AddCircleFilled(c, h * 0.55f, t, 16);
        d->AddCircleFilled(c, h * 0.22f, IM_COL32(40, 40, 40, 255), 12);
        break;
    case Icon::Warning:
        d->AddTriangleFilled(p(0, -0.85f), p(0.9f, 0.75f), p(-0.9f, 0.75f), t);
        d->AddLine(p(0, -0.3f), p(0, 0.25f), IM_COL32(30, 30, 30, 255), th * 1.5f);
        d->AddCircleFilled(p(0, 0.48f), th, IM_COL32(30, 30, 30, 255));
        break;
    case Icon::Key:
        d->AddCircle(p(-0.42f, 0), h * 0.38f, t, 18, th * 1.3f);
        line(-0.04f, 0, 0.88f, 0, th * 1.3f);
        line(0.8f, 0, 0.8f, 0.38f, th * 1.3f);
        line(0.45f, 0, 0.45f, 0.3f, th * 1.3f);
        break;
    case Icon::Shield: {
        const ImVec2 pts[]{p(0, -0.88f), p(0.7f, -0.6f), p(0.7f, 0.05f), p(0.45f, 0.52f), p(0, 0.88f), p(-0.45f, 0.52f),
                           p(-0.7f, 0.05f), p(-0.7f, -0.6f)};
        d->AddPolyline(pts, 8, t, ImDrawFlags_Closed, th * 1.2f);
        const ImVec2 tick[]{p(-0.3f, 0.0f), p(-0.06f, 0.24f), p(0.32f, -0.22f)};
        d->AddPolyline(tick, 3, t, 0, th * 1.2f);
        break;
    }
    case Icon::Plug:
        line(-0.3f, -0.85f, -0.3f, -0.35f, th * 1.3f);
        line(0.3f, -0.85f, 0.3f, -0.35f, th * 1.3f);
        d->AddRectFilled(p(-0.62f, -0.38f), p(0.62f, 0.2f), t, h * 0.3f, ImDrawFlags_RoundCornersBottom);
        line(0, 0.2f, 0, 0.88f, th * 1.3f);
        break;
    case Icon::Info:
        d->AddCircle(c, h * 0.8f, t, 22, th * 1.1f);
        d->AddCircleFilled(p(0, -0.36f), th * 0.95f, t);
        line(0, -0.06f, 0, 0.42f, th * 1.3f);
        break;
    case Icon::Ortho:
        d->AddRect(p(-0.8f, -0.8f), p(0.8f, 0.8f), t, 0, 0, th);
        line(-0.27f, -0.8f, -0.27f, 0.8f); line(0.27f, -0.8f, 0.27f, 0.8f);
        line(-0.8f, -0.27f, 0.8f, -0.27f); line(-0.8f, 0.27f, 0.8f, 0.27f);
        break;
    case Icon::Overlay:
        d->AddCircle(p(-0.28f, 0), h * 0.55f, t, 20, th);
        d->AddCircle(p(0.28f, 0), h * 0.55f, t, 20, th);
        break;
    }
}

// ---------------------------------------------------------------------------------------------
// Areas

bool beginArea(const char* name) {
    ImGuiWindowClass windowClass;
    windowClass.DockNodeFlagsOverrideSet = ImGuiDockNodeFlags_NoTabBar | ImGuiDockNodeFlags_NoWindowMenuButton |
                                           ImGuiDockNodeFlags_NoCloseButton;
    SetNextWindowClass(&windowClass);
    PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    const bool open = Begin(name, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoBackground);
    PopStyleVar();
    hadHeader = false;
    return open;
}

void endArea() { End(); }

void beginHeader(bool translucent) {
    auto* window = GetCurrentWindow();
    const float height = px(28);
    const ImVec2 min = window->Pos;
    const ImVec2 max = min + ImVec2(window->Size.x, height);
    window->DrawList->AddRectFilled(min, max, color(translucent ? 0x303030c8 : theme::header), px(6),
                                    ImDrawFlags_RoundCornersTop);
    hadHeader = true;
    PushClipRect(min, max, true);
    PushStyleVar(ImGuiStyleVar_ItemSpacing, {px(4), 0});
    SetCursorScreenPos(min + ImVec2(px(5), (height - px(rowHeight)) * 0.5f));
}

void endHeader() {
    PopStyleVar();
    PopClipRect();
    auto* window = GetCurrentWindow();
    SetCursorScreenPos(window->Pos + ImVec2(0, px(28)));
}

void beginBody(const char* id, std::uint32_t background, ImVec2 padding, bool scroll) {
    auto* window = GetCurrentWindow();
    const ImVec2 min = GetCursorScreenPos();
    const ImVec2 max = window->Pos + window->Size;
    if (background & 0xff)
        window->DrawList->AddRectFilled(min, max, color(background), px(6),
                                        hadHeader ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersAll);
    if (padding.x < 0) padding = {px(6), px(6)};
    PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
    PushStyleVar(ImGuiStyleVar_ScrollbarSize, px(7));
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoBackground;
    if (!scroll) flags |= ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    BeginChild(id, max - min, ImGuiChildFlags_AlwaysUseWindowPadding, flags);
    PopStyleVar(2);
}

void endBody() { EndChild(); }

// ---------------------------------------------------------------------------------------------
// Header widgets

bool toolButton(const char* id, Icon icon, bool active, const char* tip, float size) {
    if (size <= 0.0f) size = px(rowHeight);
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(size, size));
    const ImGuiID gid = GetID(id);
    ItemSize(bb);
    if (!ItemAdd(bb, gid)) return false;
    bool hovered, held;
    const bool pressed = ButtonBehavior(bb, gid, &hovered, &held);
    auto* list = GetWindowDrawList();
    if (active) list->AddRectFilled(bb.Min, bb.Max, color(theme::selection), px(rounding));
    else if (hovered) list->AddRectFilled(bb.Min, bb.Max, color(0xffffff1f), px(rounding));
    drawIcon(list, icon, bb.GetCenter(), size * 0.62f, color(active ? 0xffffffff : theme::text, active || hovered ? 1.0f : 0.85f));
    if (tip) hint(tip);
    return pressed;
}

bool iconSegments(const char* id, int* value, const Icon* icons, const char* const* tips, int count) {
    PushID(id);
    const float size = px(rowHeight);
    const ImVec2 pos = GetCursorScreenPos();
    bool changed = false;
    auto* list = GetWindowDrawList();
    for (int i = 0; i < count; ++i) {
        const ImRect bb(pos + ImVec2(i * (size + px(1)), 0), pos + ImVec2(i * (size + px(1)) + size, size));
        const ImGuiID gid = GetID(i);
        ItemSize(bb);
        if (i + 1 < count) SameLine(0, px(1));
        if (!ItemAdd(bb, gid)) continue;
        bool hovered, held;
        if (ButtonBehavior(bb, gid, &hovered, &held) && *value != i) {
            *value = i;
            changed = true;
        }
        const ImDrawFlags corners = count == 1 ? ImDrawFlags_RoundCornersAll : i == 0 ? ImDrawFlags_RoundCornersLeft
            : i == count - 1 ? ImDrawFlags_RoundCornersRight : ImDrawFlags_RoundCornersNone;
        const bool on = *value == i;
        list->AddRectFilled(bb.Min, bb.Max, on ? color(theme::selection) : hovered ? color(theme::fieldHover) : color(theme::field),
                            px(rounding), corners);
        drawIcon(list, icons[i], bb.GetCenter(), size * 0.62f, color(0xffffffff, on || hovered ? 1.0f : 0.85f));
        if (tips) hint(tips[i]);
    }
    PopID();
    return changed;
}

bool textSegments(const char* id, int* value, const char* const* labels, int count, float width, float height) {
    PushID(id);
    if (height <= 0.0f) height = px(rowHeight);
    if (width <= 0.0f) {
        for (int i = 0; i < count; ++i) width += textWidth(labels[i]) + px(20);
    }
    const ImVec2 pos = GetCursorScreenPos();
    const float each = (width - (count - 1) * px(1)) / count;
    bool changed = false;
    auto* list = GetWindowDrawList();
    for (int i = 0; i < count; ++i) {
        const ImRect bb(pos + ImVec2(i * (each + px(1)), 0), pos + ImVec2(i * (each + px(1)) + each, height));
        const ImGuiID gid = GetID(i);
        ItemSize(bb);
        if (i + 1 < count) SameLine(0, px(1));
        if (!ItemAdd(bb, gid)) continue;
        bool hovered, held;
        if (ButtonBehavior(bb, gid, &hovered, &held) && *value != i) {
            *value = i;
            changed = true;
        }
        const ImDrawFlags corners = i == 0 ? ImDrawFlags_RoundCornersLeft
            : i == count - 1 ? ImDrawFlags_RoundCornersRight : ImDrawFlags_RoundCornersNone;
        const bool on = *value == i;
        fieldShape(list, bb, on ? color(theme::selection) : hovered ? color(theme::fieldHover) : color(theme::field), corners);
        textIn(list, bb, labels[i], color(on ? 0xffffffff : theme::text), {0.5f, 0.5f});
        RenderNavCursor(bb, gid);
    }
    PopID();
    return changed;
}

static bool filledButton(const char* label, ImVec2 size, std::uint32_t base, Icon icon) {
    const bool primary = base != theme::field;
    const float iconSpace = icon != Icon::None ? px(18) : 0.0f;
    if (size.x <= 0.0f) size.x = textWidth(label) + px(20) + iconSpace;
    if (size.y <= 0.0f) size.y = px(rowHeight);
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + size);
    const ImGuiID id = GetID(label);
    ItemSize(bb);
    if (!ItemAdd(bb, id)) return false;
    bool hovered, held;
    const bool pressed = ButtonBehavior(bb, id, &hovered, &held);
    ImU32 fill = held ? (primary ? lighten(base, -18) : color(theme::selection)) : hovered ? lighten(base, 18) : color(base);
    auto* list = GetWindowDrawList();
    fieldShape(list, bb, fill);
    if (icon != Icon::None) {
        const float total = textWidth(label) + iconSpace;
        const float x = bb.GetCenter().x - total * 0.5f;
        drawIcon(list, icon, {x + px(7), bb.GetCenter().y}, px(13), color(0xffffffff));
        textIn(list, ImRect({x + iconSpace, bb.Min.y}, bb.Max), label, color(0xffffffff), {0, 0.5f});
    } else {
        textIn(list, bb, label, color(primary ? 0xffffffff : theme::text), {0.5f, 0.5f});
    }
    RenderNavCursor(bb, id);
    return pressed;
}

bool button(const char* label, ImVec2 size, bool primary, Icon icon) {
    return filledButton(label, size, primary ? theme::selection : theme::field, icon);
}

bool searchField(const char* id, char* buffer, std::size_t capacity, const char* placeholder, float width) {
    const ImVec2 pos = GetCursorScreenPos();
    const float height = px(rowHeight);
    auto* list = GetWindowDrawList();
    list->AddRectFilled(pos, pos + ImVec2(width, height), color(theme::textField), height * 0.5f);
    drawIcon(list, Icon::Search, pos + ImVec2(px(12), height * 0.5f), px(12), color(theme::textDim));
    SetCursorScreenPos(pos + ImVec2(px(22), 0));
    PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    PushStyleVar(ImGuiStyleVar_FramePadding, {px(2), (height - GetFontSize()) * 0.5f});
    SetNextItemWidth(width - px(28));
    const bool changed = InputTextWithHint(id, placeholder, buffer, capacity);
    PopStyleVar();
    PopStyleColor(3);
    return changed;
}

bool intField(const char* id, int* value, int min, int max, float width, const char* format) {
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(width, px(rowHeight)));
    ItemSize(bb);
    return numberBox(id, bb, value, min, max, format, false, 0.2f, ImDrawFlags_RoundCornersAll);
}

bool dropdown(const char* id, const char* preview, float width, Icon icon, float height) {
    const bool settingsStyle = height > 0.0f;
    if (!settingsStyle) height = px(rowHeight);
    const float iconSpace = icon != Icon::None ? px(20) : 0.0f;
    if (width <= 0.0f) width = textWidth(preview) + px(30) + iconSpace;
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(width, height));
    const ImGuiID gid = GetID(id);
    ItemSize(bb);
    if (!ItemAdd(bb, gid)) return false;
    bool hovered, held;
    const bool pressed = ButtonBehavior(bb, gid, &hovered, &held);
    const ImGuiID popup = GetID("##popup");
    if (pressed) OpenPopupEx(popup);
    const bool open = IsPopupOpen(popup, ImGuiPopupFlags_None);
    auto* list = GetWindowDrawList();
    // Panels sit on a lighter background than the settings pages, where a menu needs the brighter field color.
    const std::uint32_t rest = settingsStyle ? theme::field : theme::menuField;
    fieldShape(list, bb, open ? color(theme::fieldHover) : hovered ? lighten(rest, settingsStyle ? 10 : 14) : color(rest));
    if (icon != Icon::None) drawIcon(list, icon, bb.Min + ImVec2(px(12), height * 0.5f), px(13), color(theme::text));
    textIn(list, ImRect(bb.Min + ImVec2(px(7) + iconSpace, 0), bb.Max - ImVec2(px(20), 0)), preview, color(theme::text));
    drawIcon(list, Icon::ChevronDown, {bb.Max.x - px(10), bb.GetCenter().y}, px(10), color(theme::text, 0.8f));
    RenderNavCursor(bb, gid);
    if (!open) return false;
    const ImRect extent = GetPopupAllowedExtentRect(GetCurrentWindow());
    const float gap = px(2);
    const float above = ImClamp(bb.Min.y - gap, extent.Min.y, extent.Max.y);
    const float below = ImClamp(bb.Max.y + gap, extent.Min.y, extent.Max.y);
    const bool opensUp = above - extent.Min.y > extent.Max.y - below;
    const float availableHeight = opensUp ? above - extent.Min.y : extent.Max.y - below;

    // Keep Settings menus right-aligned with their controls while leaving room for long labels.
    const float minWidth = ImMin(width, extent.GetWidth());
    const float x = settingsStyle ? ImClamp(bb.Max.x, extent.Min.x + minWidth, extent.Max.x)
                                  : ImClamp(bb.Min.x, extent.Min.x, extent.Max.x - minWidth);
    const float availableWidth = settingsStyle ? x - extent.Min.x : extent.Max.x - x;
    SetNextWindowPos({x, opensUp ? above : below}, ImGuiCond_Always,
                     {settingsStyle ? 1.0f : 0.0f, opensUp ? 1.0f : 0.0f});
    SetNextWindowSizeConstraints({minWidth, 0}, {availableWidth, ImMin(px(420), availableHeight)});
    pushPopupStyle();
    const bool shown = BeginPopupEx(popup, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
    popPopupStyle();
    return shown;
}

void endDropdown() { EndPopup(); }

bool option(const char* label, bool selected, Icon icon) {
    const float height = px(rowHeight);
    const float iconSpace = px(20);
    const float width = ImMax(GetContentRegionAvail().x, textWidth(label) + iconSpace + px(16));
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(width, height));
    const ImGuiID id = GetID(label);
    ItemSize(bb);
    if (!ItemAdd(bb, id)) return false;
    bool hovered, held;
    const bool pressed = ButtonBehavior(bb, id, &hovered, &held, ImGuiButtonFlags_PressedOnRelease);
    auto* list = GetWindowDrawList();
    if (hovered) list->AddRectFilled(bb.Min, bb.Max, color(theme::selection), px(3));
    if (icon != Icon::None) drawIcon(list, icon, bb.Min + ImVec2(px(11), height * 0.5f), px(13), color(theme::text));
    else if (selected) drawIcon(list, Icon::Check, bb.Min + ImVec2(px(11), height * 0.5f), px(12), color(theme::text));
    textIn(list, ImRect(bb.Min + ImVec2(iconSpace, 0), bb.Max), label,
           color(hovered ? 0xffffffff : selected ? theme::text : 0xddddddff));
    if (pressed) CloseCurrentPopup();
    return pressed;
}

int editorTypeMenu(Icon current, const char* const* names, const Icon* icons, int count) {
    const float height = px(rowHeight);
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(px(38), height));
    const ImGuiID id = GetID("##editor_type");
    ItemSize(bb);
    if (!ItemAdd(bb, id)) return -1;
    bool hovered, held;
    const bool pressed = ButtonBehavior(bb, id, &hovered, &held);
    const ImGuiID popup = GetID("##editor_popup");
    if (pressed) OpenPopupEx(popup);
    const bool open = IsPopupOpen(popup, ImGuiPopupFlags_None);
    auto* list = GetWindowDrawList();
    if (hovered || open) list->AddRectFilled(bb.Min, bb.Max, color(0xffffff1f), px(rounding));
    drawIcon(list, current, bb.Min + ImVec2(px(12), height * 0.5f), px(14), color(theme::text));
    drawIcon(list, Icon::ChevronDown, bb.Min + ImVec2(px(29), height * 0.5f), px(9), color(theme::text, 0.75f));
    hint("Editor type");
    int chosen = -1;
    if (!open) return -1;
    SetNextWindowPos(bb.GetBL() + ImVec2(0, px(2)));
    pushPopupStyle();
    const bool shown = BeginPopupEx(popup, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
    popPopupStyle();
    if (shown) {
        TextColored(vec(theme::textDim), "  Editor Type");
        Dummy({px(170), px(2)});
        for (int i = 0; i < count; ++i)
            if (option(names[i], false, icons[i])) chosen = i;
        EndPopup();
    }
    return chosen;
}

bool pulldown(const char* label) {
    const float height = px(rowHeight);
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(textWidth(label) + px(14), height));
    const ImGuiID id = GetID(label);
    ItemSize(bb);
    if (!ItemAdd(bb, id)) return false;
    bool hovered, held;
    const bool pressed = ButtonBehavior(bb, id, &hovered, &held, ImGuiButtonFlags_PressedOnClick);
    const ImGuiID popup = ImHashStr("##menu", 0, id);
    const bool wasOpen = IsPopupOpen(popup, ImGuiPopupFlags_None);
    if (pressed && !wasOpen) OpenPopupEx(popup);
    else if (hovered && !wasOpen && openMenu && openMenu != popup && IsPopupOpen(openMenu, ImGuiPopupFlags_None))
        OpenPopupEx(popup);
    const bool open = IsPopupOpen(popup, ImGuiPopupFlags_None);
    auto* list = GetWindowDrawList();
    if (open) list->AddRectFilled(bb.Min, bb.Max, color(0xffffff2a), px(rounding));
    else if (hovered) list->AddRectFilled(bb.Min, bb.Max, color(0xffffff1a), px(rounding));
    textIn(list, bb, label, color(open || hovered ? 0xffffffff : 0xd9d9d9ff), {0.5f, 0.5f});
    if (!open) return false;
    SetNextWindowPos(bb.GetBL() + ImVec2(0, px(3)));
    pushPopupStyle();
    const bool shown = BeginPopupEx(popup, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
    popPopupStyle();
    if (shown) openMenu = popup;
    return shown;
}

bool menuItem(const char* label, const char* shortcut, bool checked, bool enabled, Icon icon) {
    const float height = px(rowHeight);
    const float shortcutWidth = shortcut ? textWidth(shortcut) + px(24) : 0.0f;
    const float width = ImMax(GetContentRegionAvail().x, px(190));
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(width, height));
    const ImGuiID id = GetID(label);
    ItemSize(bb);
    if (!ItemAdd(bb, id)) return false;
    BeginDisabled(!enabled);
    bool hovered, held;
    const bool pressed = ButtonBehavior(bb, id, &hovered, &held, ImGuiButtonFlags_PressedOnRelease);
    auto* list = GetWindowDrawList();
    if (hovered && enabled) list->AddRectFilled(bb.Min, bb.Max, color(theme::selection), px(3));
    if (checked) drawIcon(list, Icon::Check, bb.Min + ImVec2(px(11), height * 0.5f), px(12), color(theme::text));
    else if (icon != Icon::None) drawIcon(list, icon, bb.Min + ImVec2(px(11), height * 0.5f), px(13), color(theme::text, 0.9f));
    textIn(list, ImRect(bb.Min + ImVec2(px(24), 0), bb.Max - ImVec2(shortcutWidth, 0)), label,
           color(hovered ? 0xffffffff : 0xddddddff));
    if (shortcut) textIn(list, ImRect(bb.Min, bb.Max - ImVec2(px(8), 0)), shortcut, color(theme::textDim), {1.0f, 0.5f});
    EndDisabled();
    // Room for the shortcut column when the popup sizes itself.
    if (shortcut) {
        SameLine(0, 0);
        Dummy({0, 0});
        GetCurrentWindow()->DC.CursorMaxPos.x = ImMax(GetCurrentWindow()->DC.CursorMaxPos.x,
            pos.x + px(24) + textWidth(label) + shortcutWidth + px(8));
    }
    if (pressed && enabled) CloseCurrentPopup();
    return pressed && enabled;
}

// ---------------------------------------------------------------------------------------------
// Panels

bool beginPanel(const char* title, bool defaultOpen, bool* enabled, Icon icon) {
    IM_ASSERT(panelDepth < IM_ARRAYSIZE(panels));
    PanelFrame& f = panels[panelDepth];
    f.depth = panelDepth;
    ++panelDepth;
    auto* window = GetCurrentWindow();
    f.list = window->DrawList;
    f.id = window->GetID(title);
    f.matched = false;
    f.parentMeasure = measureOnly;
    f.disabled = false;
    PushID(title);
    auto* storage = GetStateStorage();
    const bool userOpen = storage->GetBool(f.id, defaultOpen);
    const bool titleMatch = noteMatch(title);
    bool shown = userOpen;
    if (searching()) shown = storage->GetBool(f.id + 1, true) || titleMatch;
    f.open = shown;
    f.measure = measureOnly || !shown;

    if (f.parentMeasure) return true;  // Parent is collapsed: only look for matches.

    const bool sub = f.depth > 0;
    f.min = GetCursorScreenPos();
    f.width = rowWidth();
    f.splitter.Split(f.list, 2);
    f.splitter.SetCurrentChannel(f.list, 1);

    const float height = px(sub ? 24.0f : 26.0f);
    const ImRect header(f.min, f.min + ImVec2(f.width, height));
    const float indent = sub ? px(8) : px(4);
    ImRect checkbox;
    if (enabled) {
        const ImVec2 at(header.Min.x + indent + px(20), header.GetCenter().y - px(7));
        checkbox = ImRect(at, at + ImVec2(px(14), px(14)));
    }
    ItemSize(header);
    const ImGuiID headerId = GetID("##header");
    bool hovered = false, held = false;
    if (ItemAdd(header, headerId)) {
        const bool overCheckbox = enabled && checkbox.Contains(GetIO().MousePos);
        if (ButtonBehavior(header, headerId, &hovered, &held) ) {
            if (overCheckbox) *enabled = !*enabled;
            else if (!searching()) storage->SetBool(f.id, !userOpen);
        }
    }
    auto* list = f.list;
    const bool dim = searching() && !shown;
    const float alpha = dim ? 0.45f : 1.0f;
    if (sub) list->AddLine(header.Min + ImVec2(px(4), 0), {header.Max.x - px(4), header.Min.y}, color(0x1c1c1cff));
    if (hovered && !(enabled && checkbox.Contains(GetIO().MousePos)))
        list->AddRectFilled(header.Min, header.Max, color(0xffffff0d), sub ? 0.0f : px(rounding),
                            sub ? 0 : (shown ? ImDrawFlags_RoundCornersTop : ImDrawFlags_RoundCornersAll));
    drawIcon(list, shown ? Icon::ChevronDown : Icon::ChevronRight, {header.Min.x + indent + px(8), header.GetCenter().y},
             px(10), color(theme::text, 0.8f * alpha));
    float x = header.Min.x + indent + px(20);
    if (enabled) {
        const bool overBox = checkbox.Contains(GetIO().MousePos);
        list->AddRectFilled(checkbox.Min, checkbox.Max, *enabled ? color(theme::selection) :
                            overBox ? color(theme::fieldHover) : color(theme::field), px(3));
        if (*enabled) drawIcon(list, Icon::Check, checkbox.GetCenter(), px(12), color(0xffffffff));
        x = checkbox.Max.x + px(6);
    }
    if (icon != Icon::None) {
        drawIcon(list, icon, {x + px(7), header.GetCenter().y}, px(13), color(theme::text, alpha));
        x += px(20);
    }
    textIn(list, ImRect({x, header.Min.y}, header.Max - ImVec2(px(28), 0)), title,
           titleMatch ? color(0x8ab4f8ff) : color(theme::text, alpha));
    if (!sub) drawIcon(list, Icon::Grip, {header.Max.x - px(14), header.GetCenter().y}, px(12), color(theme::text, 0.25f));

    if (f.measure) {
        // Collapsed: contents run only while searching, to find matches without drawing.
        measureOnly = true;
        return searching();
    }
    Indent(px(sub ? 8.0f : 10.0f));
    Dummy({0, px(2)});
    if (enabled && !*enabled) {
        BeginDisabled(true);
        f.disabled = true;
    }
    return true;
}

void endPanel() {
    PanelFrame& f = panels[--panelDepth];
    if (searching()) GetStateStorage()->SetBool(f.id + 1, f.matched);
    if (f.parentMeasure) {
        PopID();
        return;
    }
    measureOnly = f.parentMeasure;
    const bool sub = f.depth > 0;
    if (!f.measure) {
        if (f.disabled) EndDisabled();
        Dummy({0, px(4)});
        Unindent(px(sub ? 8.0f : 10.0f));
    }
    const float bottom = GetCursorScreenPos().y - GetStyle().ItemSpacing.y;
    f.splitter.SetCurrentChannel(f.list, 0);
    if (!sub) f.list->AddRectFilled(f.min, {f.min.x + f.width, bottom}, color(theme::panel), px(rounding));
    f.splitter.Merge(f.list);
    if (!sub) Dummy({0, px(3)});
    PopID();
}

// ---------------------------------------------------------------------------------------------
// Property rows

bool propFloat(const char* label, float* value, float min, float max, const char* format, bool slider) {
    Row row;
    if (!beginRow(label, px(rowHeight), row)) return false;
    drawLabel(row, label);
    finishRow(row);
    return numberBox(label, row.field, value, min, max, format, slider, (max - min) / 300.0f, ImDrawFlags_RoundCornersAll);
}

bool propInt(const char* label, int* value, int min, int max, const char* format, bool slider) {
    Row row;
    if (!beginRow(label, px(rowHeight), row)) return false;
    drawLabel(row, label);
    finishRow(row);
    return numberBox(label, row.field, value, min, max, format, slider, ImMax(0.05f, (max - min) / 300.0f),
                     ImDrawFlags_RoundCornersAll);
}

bool propCheck(const char* label, bool* value) {
    Row row;
    if (!beginRow(label, px(rowHeight), row)) return false;
    finishRow(row);
    const ImVec2 boxMin(row.field.Min.x, row.field.GetCenter().y - px(7));
    const ImRect box(boxMin, boxMin + ImVec2(px(14), px(14)));
    const ImRect hit(row.field.Min, {ImMin(row.field.Max.x, box.Max.x + px(8) + textWidth(label)), row.field.Max.y});
    const ImGuiID id = GetID(label);
    if (!ItemAdd(hit, id)) return false;
    bool hovered, held;
    const bool pressed = ButtonBehavior(hit, id, &hovered, &held);
    if (pressed) {
        *value = !*value;
        MarkItemEdited(id);
    }
    auto* list = GetWindowDrawList();
    list->AddRectFilled(box.Min + ImVec2(0, px(1)), box.Max + ImVec2(0, px(1)), color(theme::emboss), px(3));
    list->AddRectFilled(box.Min, box.Max, *value ? (hovered ? lighten(theme::selection, 16) : color(theme::selection))
                        : hovered ? color(theme::fieldHover) : color(theme::field), px(3));
    if (*value) drawIcon(list, Icon::Check, box.GetCenter(), px(12), color(0xffffffff));
    const ImVec2 textMin(box.Max.x + px(7), row.field.Min.y);
    const char* end = labelEnd(label);
    if (textWidth(label) <= row.field.Max.x - textMin.x) {
        textIn(list, ImRect(textMin, row.field.Max), label, row.highlight ? color(0x8ab4f8ff) : color(theme::text));
    } else {
        // Too long for the column: ellipsize and show the whole label on hover.
        PushStyleColor(ImGuiCol_Text, vec(row.highlight ? 0x8ab4f8ff : theme::text));
        const float y = row.field.GetCenter().y - GetFontSize() * 0.5f;
        RenderTextEllipsis(list, {textMin.x, y}, {row.field.Max.x, y + GetFontSize()}, row.field.Max.x, label, end, nullptr);
        PopStyleColor();
        hint(std::string(label, end).c_str());
    }
    return pressed;
}

bool propEnum(const char* label, int* value, const char* const* names, int count) {
    Row row;
    if (!beginRow(label, px(rowHeight), row)) return false;
    drawLabel(row, label);
    SetCursorScreenPos(row.field.Min);
    bool changed = false;
    PushID(label);
    if (dropdown("##enum", names[ImClamp(*value, 0, count - 1)], row.field.GetWidth())) {
        for (int i = 0; i < count; ++i) {
            if (option(names[i], *value == i)) {
                *value = i;
                changed = true;
            }
        }
        endDropdown();
    }
    PopID();
    SetCursorScreenPos(row.bounds.Min);
    finishRow(row);
    return changed;
}

bool propExpand(const char* label, int* value, const char* const* names, int count) {
    Row row;
    if (!beginRow(label, px(rowHeight), row)) return false;
    drawLabel(row, label);
    SetCursorScreenPos(row.field.Min);
    PushID(label);
    const bool changed = textSegments("##expand", value, names, count, row.field.GetWidth());
    PopID();
    SetCursorScreenPos(row.bounds.Min);
    finishRow(row);
    return changed;
}

bool propColor(const char* label, float* rgb) {
    Row row;
    if (!beginRow(label, px(rowHeight), row)) return false;
    drawLabel(row, label);
    finishRow(row);
    const ImGuiID id = GetID(label);
    if (!ItemAdd(row.field, id)) return false;
    bool hovered, held;
    const ImGuiID popup = GetID("##color_popup");
    if (ButtonBehavior(row.field, id, &hovered, &held)) OpenPopupEx(popup);
    auto* list = GetWindowDrawList();
    const auto display = [](float v) { return std::pow(ImSaturate(v), 1.0f / 2.2f); };
    const ImU32 swatch = ColorConvertFloat4ToU32({display(rgb[0]), display(rgb[1]), display(rgb[2]), GetStyle().Alpha});
    fieldShape(list, row.field, swatch);
    if (hovered) list->AddRect(row.field.Min, row.field.Max, color(0xffffff40), px(rounding));
    bool changed = false;
    SetNextWindowPos(row.field.GetBL() + ImVec2(0, px(2)));
    PushStyleVar(ImGuiStyleVar_WindowPadding, {px(8), px(8)});
    if (BeginPopupEx(popup, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
                                ImGuiWindowFlags_NoSavedSettings)) {
        SetNextItemWidth(px(200));
        PushID(label);
        changed = ColorPicker3("##picker", rgb, ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_Float |
                               ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_DisplayRGB);
        PopID();
        EndPopup();
    }
    PopStyleVar();
    return changed;
}

bool propVector(const char* label, float* xyz, float speed, const char* format) {
    static constexpr const char* axes[]{"X", "Y", "Z"};
    const float h = px(rowHeight), gap = px(1);
    Row row;
    if (!beginRow(label, h * 3 + gap * 2, row)) return false;
    finishRow(row);
    bool changed = false;
    PushID(label);
    for (int i = 0; i < 3; ++i) {
        const float y = row.bounds.Min.y + i * (h + gap);
        Row line = row;
        line.label = ImRect({row.label.Min.x, y}, {row.label.Max.x, y + h});
        line.highlight = row.highlight && i == 0;
        const std::string text = i == 0 ? std::string(label, labelEnd(label)) + "  X" : std::string(axes[i]);
        drawLabel(line, text.c_str());
        const ImRect field({row.field.Min.x, y}, {row.field.Max.x, y + h});
        const ImDrawFlags corners = i == 0 ? ImDrawFlags_RoundCornersTop : i == 2 ? ImDrawFlags_RoundCornersBottom
                                                                         : ImDrawFlags_RoundCornersNone;
        changed |= numberBox(axes[i], field, &xyz[i], 0.0f, 0.0f, format, false, speed, corners);
    }
    PopID();
    return changed;
}

bool propText(const char* label, char* buffer, std::size_t capacity, const char* placeholder) {
    Row row;
    if (!beginRow(label, px(rowHeight), row)) return false;
    drawLabel(row, label);
    SetCursorScreenPos(row.field.Min);
    PushStyleVar(ImGuiStyleVar_FramePadding, {px(6), (row.field.GetHeight() - GetFontSize()) * 0.5f});
    PushStyleVar(ImGuiStyleVar_FrameRounding, px(rounding));
    SetNextItemWidth(row.field.GetWidth());
    PushID(label);
    const bool changed = InputTextWithHint("##text", placeholder, buffer, capacity);
    PopID();
    PopStyleVar(2);
    Dummy({0, px(1)});
    return changed;
}

bool propShortcut(const char* label, const char* binding, bool recording) {
    Row row;
    if (!beginRow(label, px(rowHeight), row)) return false;
    drawLabel(row, label);
    finishRow(row);
    const ImGuiID id = GetID(label);
    if (!ItemAdd(row.field, id)) return false;
    bool hovered, held;
    const bool pressed = ButtonBehavior(row.field, id, &hovered, &held);
    auto* list = GetWindowDrawList();
    fieldShape(list, row.field, recording ? color(theme::selection) : hovered ? lighten(theme::menuField, 14)
                                                                           : color(theme::menuField));
    drawIcon(list, Icon::Keyboard, row.field.Min + ImVec2(px(12), row.field.GetHeight() * 0.5f), px(13),
             color(theme::text, 0.7f));
    textIn(list, ImRect(row.field.Min + ImVec2(px(24), 0), row.field.Max), recording ? "Press a key..." : binding,
           color(theme::text));
    return pressed;
}

void propInfo(const char* label, const char* value) {
    Row row;
    if (!beginRow(label, px(20), row)) return;
    drawLabel(row, label);
    finishRow(row);
    textIn(GetWindowDrawList(), row.field, value, color(theme::text));
}

void propNote(const char* text, std::uint32_t tint) {
    if (measureOnly) return;
    PushStyleColor(ImGuiCol_Text, vec(tint ? tint : theme::textDim));
    PushTextWrapPos(GetCursorPosX() + rowWidth());
    TextUnformatted(text);
    PopTextWrapPos();
    PopStyleColor();
    Dummy({0, px(2)});
}

bool propButtons(const char* first, const char* second, const char* third, int* pressed) {
    if (measureOnly) return false;
    const char* labels[]{first, second, third};
    const int count = third ? 3 : second ? 2 : 1;
    const float gap = px(4);
    const float width = (rowWidth() - gap * (count - 1)) / count;
    bool any = false;
    for (int i = 0; i < count; ++i) {
        if (i) SameLine(0, gap);
        if (button(labels[i], {width, 0}, i == 0 && count > 1 ? false : false)) {
            any = true;
            if (pressed) *pressed = i;
        }
    }
    Dummy({0, px(1)});
    return any;
}

void hint(const char* text) {
    if (!IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    PushStyleVar(ImGuiStyleVar_WindowPadding, {px(8), px(6)});
    PushStyleVar(ImGuiStyleVar_PopupRounding, px(5));
    PushStyleColor(ImGuiCol_PopupBg, vec(theme::tooltip));
    if (BeginTooltip()) {
        PushTextWrapPos(px(320));
        PushStyleColor(ImGuiCol_Text, vec(0xd9d9d9ff));
        TextUnformatted(text);
        PopStyleColor();
        PopTextWrapPos();
        EndTooltip();
    }
    PopStyleColor();
    PopStyleVar(2);
}

void propGraph(const char* label, const float* values, int count, float max, const char* overlay) {
    Row row;
    if (!beginRow(label, px(44), row)) return;
    drawLabel(row, label);
    finishRow(row);
    auto* list = GetWindowDrawList();
    const ImRect bb = row.field;
    list->AddRectFilled(bb.Min, bb.Max, color(theme::textField), px(rounding));
    if (count > 1 && max > 0.0f) {
        ImVector<ImVec2> points;
        for (int i = 0; i < count; ++i) {
            const float x = bb.Min.x + px(4) + (bb.GetWidth() - px(8)) * i / (count - 1);
            const float y = bb.Max.y - px(4) - (bb.GetHeight() - px(8)) * ImSaturate(values[i] / max);
            points.push_back({x, y});
        }
        for (int i = 0; i + 1 < count; ++i) {
            const ImVec2 quad[]{points[i], points[i + 1], {points[i + 1].x, bb.Max.y - px(3)}, {points[i].x, bb.Max.y - px(3)}};
            list->AddConvexPolyFilled(quad, 4, color(0x4772b340));
        }
        list->AddPolyline(points.Data, points.Size, color(0x6f9be6ff), 0, px(1.5f));
    }
    if (overlay) textIn(list, ImRect(bb.Min + ImVec2(px(8), px(4)), bb.Max), overlay, color(theme::text), {0, 0});
}

// ---------------------------------------------------------------------------------------------
// Settings window

namespace {

constexpr float settingHeight = 26.0f; // Controls are a little taller than in the dense property panels.
constexpr float settingWidth = 210.0f; // Dropdowns and sliders share one width so their edges line up.

struct SettingsState {
    char filter[64]{};
    int shown = 0;
    const char* page = nullptr;
    const char* section = nullptr;
    const char* sectionText = nullptr;
    bool pagePending = false;
    bool sectionPending = false;
    bool firstRow = true;
    ImVec2 rowMin;
    float rowBottom = 0.0f;
} settings;

// Instrument Sans ships as one weight, so headings are drawn twice with a sub-pixel offset.
void strongText(ImDrawList* list, ImVec2 pos, float size, ImU32 tint, const char* text) {
    pos = ImFloor(pos);
    list->AddText(GetFont(), size, pos, tint, text);
    list->AddText(GetFont(), size, pos + ImVec2(size * 0.028f, 0), tint, text);
}

bool settingMatches(const SettingText& text) {
    if (!settings.filter[0]) return true;
    for (const char* part : {text.title, text.description, settings.section, settings.sectionText, settings.page})
        if (part && containsNoCase(part, settings.filter)) return true;
    return false;
}

// Rows keep one width whether or not the page scrolls, so controls don't shift between pages.
float settingsWidth() {
    const auto* window = GetCurrentWindow();
    return ImMax(1.0f, GetContentRegionAvail().x - (window->ScrollbarY ? 0.0f : px(9)));
}

void settingsHeadings() {
    auto* list = GetWindowDrawList();
    const float width = settingsWidth();
    if (settings.pagePending) {
        const float size = GetFontSize() * 1.36f;
        if (settings.shown) Dummy({0, px(26)});
        const ImVec2 at = GetCursorScreenPos();
        strongText(list, at, size, color(theme::text), settings.page);
        Dummy({width, size + px(6)});
        settings.pagePending = false;
    }
    if (settings.sectionPending) {
        const float size = GetFontSize() * 1.07f;
        Dummy({0, px(14)});
        const ImVec2 at = GetCursorScreenPos();
        strongText(list, at, size, color(theme::text), settings.section);
        Dummy({width, size + px(2)});
        if (settings.sectionText) {
            PushStyleColor(ImGuiCol_Text, vec(theme::textDim));
            PushTextWrapPos(GetCursorPosX() + ImMin(width, px(560)));
            TextUnformatted(settings.sectionText);
            PopTextWrapPos();
            PopStyleColor();
        }
        Dummy({0, px(2)});
        settings.sectionPending = false;
    }
}

} // namespace

void openSettingsWindow(const char* id) { OpenPopup(id); }

bool beginSettingsWindow(const char* id, bool* close) {
    const ImVec2 screen = GetMainViewport()->Size;
    const ImVec2 size(ImFloor(ImMin(px(880), screen.x - px(32))), ImFloor(ImMin(px(640), screen.y - px(72)))); // Clear of the title bar.
    SetNextWindowPos(ImFloor(GetMainViewport()->Pos + (screen - size) * 0.5f));
    SetNextWindowSize(size);
    // The dimming has to go over the panels but keep the character recognizable behind the window.
    PushStyleColor(ImGuiCol_ModalWindowDimBg, vec(0x0000008c));
    PushStyleColor(ImGuiCol_PopupBg, vec(theme::region));
    PushStyleColor(ImGuiCol_Border, vec(blendRgb(theme::outline, theme::textDim, 0.18f)));
    PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    PushStyleVar(ImGuiStyleVar_WindowRounding, px(8));
    PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    const bool open = BeginPopupModal(id, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse);
    PopStyleVar(3);
    PopStyleColor(3);
    if (!open) return false;

    auto* window = GetCurrentWindow();
    auto* list = window->DrawList;
    const float height = px(40);
    const ImVec2 min = window->Pos, max = min + ImVec2(window->Size.x, height);
    list->AddRectFilled(min + ImVec2(1, 1), max - ImVec2(1, 0), color(theme::header), px(7), ImDrawFlags_RoundCornersTop);
    list->AddLine({min.x, max.y}, {max.x, max.y}, color(theme::outline));
    drawIcon(list, Icon::Gear, min + ImVec2(px(20), height * 0.5f), px(14), color(theme::text, 0.9f));
    strongText(list, min + ImVec2(px(35), (height - GetFontSize()) * 0.5f), GetFontSize(), color(theme::text), "Settings");
    SetCursorScreenPos({max.x - px(33), min.y + px(7)});
    if (toolButton("##close", Icon::Close, false, "Close  (Esc)", px(26))) *close = true;
    // Clicking the dimmed Studio closes the window too, unless a menu is open over it.
    if (IsMouseClicked(ImGuiMouseButton_Left) && !IsWindowAppearing() &&
        GImGui->OpenPopupStack.Size == GImGui->BeginPopupStack.Size &&
        !ImRect(min, min + window->Size).Contains(GetIO().MousePos))
        *close = true;
    SetCursorScreenPos({min.x, max.y + 1.0f});
    return true;
}

void endSettingsWindow() {
    Dummy({0, 0}); // ImGui wants an item after the cursor was moved, even when no page is drawn.
    EndPopup();
}

bool beginSettingsNav(bool* compact) {
    auto* window = GetCurrentWindow();
    *compact = window->Size.x < px(640);
    const ImVec2 min = GetCursorScreenPos();
    const ImVec2 size(px(*compact ? 48.0f : 196.0f), window->Pos.y + window->Size.y - min.y - 1.0f);
    window->DrawList->AddRectFilled({min.x + 1.0f, min.y}, min + size, color(theme::navBar), px(7),
                                    ImDrawFlags_RoundCornersBottomLeft);
    window->DrawList->AddLine({min.x + size.x, min.y}, min + size, color(theme::outline));
    PushStyleVar(ImGuiStyleVar_WindowPadding, {px(*compact ? 8.0f : 10.0f), px(12)});
    PushStyleVar(ImGuiStyleVar_ScrollbarSize, px(7));
    const bool open = BeginChild("##nav", size, ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoBackground);
    PopStyleVar(2);
    return open;
}

void endSettingsNav() {
    EndChild();
    SameLine(0, 1.0f);
}

bool navSearch(char* buffer, std::size_t capacity, bool focus) {
    const ImVec2 pos = GetCursorScreenPos();
    const float width = GetContentRegionAvail().x, height = px(30);
    const ImRect bb(pos, pos + ImVec2(width, height));
    const bool clearable = buffer[0] != '\0';
    auto* list = GetWindowDrawList();
    list->AddRectFilled(bb.Min, bb.Max, color(theme::field, 0.75f), px(6));
    SetCursorScreenPos(pos + ImVec2(px(30), 0));
    PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0)); // The outline below shows the focus instead.
    PushStyleVar(ImGuiStyleVar_FramePadding, {px(5), (height - GetFontSize()) * 0.5f});
    SetNextItemWidth(width - px(30) - (clearable ? height : px(4)));
    if (focus) SetKeyboardFocusHere();
    InputTextWithHint("##search", "Search", buffer, capacity);
    const bool active = IsItemActive();
    PopStyleVar();
    PopStyleColor(2);
    drawIcon(list, Icon::Search, pos + ImVec2(px(18), height * 0.5f), px(13), color(active ? theme::text : theme::textDim));
    if (active) list->AddRect(bb.Min, bb.Max, color(theme::selection), px(6));
    if (clearable) {
        SetCursorScreenPos({bb.Max.x - px(26), pos.y + px(4)});
        if (toolButton("##clear", Icon::Close, false, "Clear", px(22))) buffer[0] = '\0';
    }
    SetCursorScreenPos({pos.x, bb.Max.y});
    Dummy({width, 0});
    return active;
}

bool navItem(const char* label, Icon icon, bool selected, bool compact) {
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(GetContentRegionAvail().x, px(30)));
    const ImGuiID id = GetID(label);
    ItemSize(bb);
    if (!ItemAdd(bb, id)) return false;
    bool hovered, held;
    const bool pressed = ButtonBehavior(bb, id, &hovered, &held);
    auto* list = GetWindowDrawList();
    if (selected) list->AddRectFilled(bb.Min, bb.Max, color(theme::fieldHover), px(6));
    else if (hovered) list->AddRectFilled(bb.Min, bb.Max, color(theme::field, 0.65f), px(6));
    const ImU32 tint = color(selected || hovered ? theme::text : theme::textDim);
    drawIcon(list, icon, {compact ? bb.GetCenter().x : bb.Min.x + px(18), bb.GetCenter().y}, px(15), tint);
    if (compact) hint(label);
    else textIn(list, ImRect(bb.Min + ImVec2(px(35), 0), bb.Max - ImVec2(px(6), 0)), label, tint);
    RenderNavCursor(bb, id);
    return pressed;
}

void navGap() {
    const float width = GetContentRegionAvail().x;
    const ImVec2 pos = GetCursorScreenPos();
    GetWindowDrawList()->AddLine(pos + ImVec2(px(6), px(8)), pos + ImVec2(width - px(6), px(8)), color(theme::outline));
    Dummy({width, px(15)});
}

bool beginSettingsBody(const char* id) {
    auto* window = GetCurrentWindow();
    const ImVec2 min = GetCursorScreenPos();
    PushStyleVar(ImGuiStyleVar_WindowPadding, {px(24), px(20)});
    PushStyleVar(ImGuiStyleVar_ScrollbarSize, px(9));
    const bool open = BeginChild(id, window->Pos + window->Size - min - ImVec2(2, 2),
                                 ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoBackground);
    PopStyleVar(2);
    PushStyleVar(ImGuiStyleVar_ItemSpacing, {px(6), 0});
    return open;
}

void endSettingsBody() {
    PopStyleVar();
    EndChild();
}

void setSettingsFilter(const char* text) {
    settings = {};
    while (*text == ' ') ++text;
    std::snprintf(settings.filter, sizeof(settings.filter), "%s", text);
}

int settingsShown() { return settings.shown; }

void settingsPage(const char* title) {
    settings.page = title;
    settings.pagePending = true;
    settings.section = settings.sectionText = nullptr;
    settings.sectionPending = false;
    settings.firstRow = true;
}

void settingsSection(const char* title, const char* description) {
    settings.section = title;
    settings.sectionText = description;
    settings.sectionPending = true;
    settings.firstRow = true;
}

bool beginSetting(const SettingText& text, float controlWidth, bool* linkPressed) {
    if (!settingMatches(text)) return false;
    settingsHeadings();
    auto* list = GetWindowDrawList();
    const float width = settingsWidth();
    const ImVec2 pos = GetCursorScreenPos();
    if (!settings.firstRow) list->AddLine(pos, pos + ImVec2(width, 0), color(theme::outline));
    settings.firstRow = false;
    ++settings.shown;
    PushID(settings.page);
    PushID(settings.section ? settings.section : "");
    PushID(text.title);

    // Controls that would leave too little room for the text go below it.
    const bool stacked = controlWidth > 0.0f && width - controlWidth < px(170);
    const float textWidthMax = stacked ? width : width - controlWidth - (controlWidth > 0.0f ? px(24) : 0.0f);
    const float pad = px(11), line = GetFontSize(), small = ImFloor(line * 0.93f);
    float textHeight = line;
    const float dotSpace = text.dot ? px(13) : 0.0f;
    ImVec2 described{};
    if (text.description && *text.description) {
        described = GetFont()->CalcTextSizeA(small, FLT_MAX, textWidthMax - dotSpace, text.description);
        textHeight += px(4) + described.y;
    }
    if (text.link) textHeight += px(5) + small;
    const float content = stacked ? textHeight + (controlWidth > 0.0f ? px(8) + px(settingHeight) : 0.0f)
                                  : ImMax(textHeight, controlWidth > 0.0f ? px(settingHeight) : 0.0f);
    const float height = content + pad * 2;
    settings.rowMin = pos;
    settings.rowBottom = pos.y + height;

    ImVec2 at(pos.x, ImFloor(pos.y + pad + (stacked ? 0.0f : (content - textHeight) * 0.5f)));
    const char* titleEnd = labelEnd(text.title);
    const ImVec4 clip(pos.x, pos.y, pos.x + textWidthMax, pos.y + height);
    list->AddText(GetFont(), line, at, color(theme::text), text.title, titleEnd, 0.0f, &clip);
    if (text.badge) {
        const float x = at.x + CalcTextSize(text.title, titleEnd).x + px(8);
        const float bw = GetFont()->CalcTextSizeA(small, FLT_MAX, 0.0f, text.badge).x + px(12);
        const float cy = at.y + line * 0.5f;
        list->AddRectFilled({x, cy - px(8)}, {x + bw, cy + px(8)}, color(theme::field), px(5));
        list->AddText(GetFont(), small, {x + px(6), ImFloor(cy - small * 0.5f)}, color(theme::textDim), text.badge);
    }
    at.y += line;
    if (described.y > 0.0f) {
        at.y += px(4);
        if (text.dot) list->AddCircleFilled({at.x + px(4), at.y + small * 0.5f}, px(3.5f), color(text.dot), 16);
        list->AddText(GetFont(), small, {at.x + dotSpace, at.y}, color(theme::textDim), text.description, nullptr,
                      textWidthMax - dotSpace);
        at.y += described.y;
    }
    if (text.link) {
        at.y += px(5);
        const ImVec2 size = GetFont()->CalcTextSizeA(small, FLT_MAX, 0.0f, text.link);
        const ImRect bb(at - ImVec2(0, px(2)), at + size + ImVec2(0, px(2)));
        const ImGuiID id = GetID("##link");
        if (ItemAdd(bb, id)) {
            bool hovered, held;
            if (ButtonBehavior(bb, id, &hovered, &held) && linkPressed) *linkPressed = true;
            const ImU32 tint = lighten(theme::selection, hovered ? 85 : 55);
            list->AddText(GetFont(), small, at, tint, text.link);
            if (hovered) {
                list->AddLine({at.x, at.y + size.y}, at + size, tint);
                SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            RenderNavCursor(bb, id);
        }
    }
    const float controlY = stacked ? pos.y + pad + textHeight + px(8)
                                   : ImFloor(pos.y + (height - px(settingHeight)) * 0.5f);
    SetCursorScreenPos({stacked ? pos.x : pos.x + width - controlWidth, controlY});
    return true;
}

void endSetting() {
    PopID();
    PopID();
    PopID();
    SetCursorScreenPos({settings.rowMin.x, settings.rowBottom});
    Dummy({0, 0});
}

bool toggle(const char* id, bool* value) {
    const ImVec2 pos = GetCursorScreenPos();
    const ImVec2 size(px(34), px(20));
    const ImVec2 min(pos.x, pos.y + ImFloor((px(settingHeight) - size.y) * 0.5f));
    const ImRect bb(min, min + size);
    const ImGuiID gid = GetID(id);
    ItemSize(ImVec2(size.x, px(settingHeight)));
    if (!ItemAdd(bb, gid)) return false;
    bool hovered, held;
    const bool pressed = ButtonBehavior(bb, gid, &hovered, &held);
    if (pressed) {
        *value = !*value;
        MarkItemEdited(gid);
    }
    float* slide = GetStateStorage()->GetFloatRef(gid, *value ? 1.0f : 0.0f);
    *slide = ImClamp(*slide + (*value ? 1.0f : -1.0f) * GetIO().DeltaTime * 9.0f, 0.0f, 1.0f);
    const float t = *slide * *slide * (3.0f - 2.0f * *slide);
    auto* list = GetWindowDrawList();
    const std::uint32_t off = blendRgb(theme::field, theme::textDim, hovered ? 0.30f : 0.20f);
    const std::uint32_t on = hovered ? shiftRgb(theme::selection, 14) : theme::selection;
    list->AddRectFilled(bb.Min, bb.Max, color(blendRgb(off, on, t)), size.y * 0.5f);
    const float r = size.y * 0.5f - px(3);
    const ImVec2 knob(ImLerp(bb.Min.x + size.y * 0.5f, bb.Max.x - size.y * 0.5f, t), bb.GetCenter().y);
    list->AddCircleFilled(knob, r, color(blendRgb(0xd8d8d8ff, 0xffffffff, t)), 24);
    RenderNavCursor(bb, gid, ImGuiNavRenderCursorFlags_None);
    return pressed;
}

bool settingToggle(const SettingText& text, bool* value) {
    if (!beginSetting(text, px(34))) return false;
    const bool changed = toggle("##toggle", value);
    endSetting();
    return changed;
}

bool settingEnum(const SettingText& text, int* value, const char* const* names, int count) {
    if (!beginSetting(text, px(settingWidth))) return false;
    bool changed = false;
    const char* preview = count > 0 ? names[ImClamp(*value, 0, count - 1)] : "";
    if (dropdown("##enum", preview, px(settingWidth), Icon::None, px(settingHeight))) {
        for (int i = 0; i < count; ++i) {
            PushID(i);
            if (option(names[i], *value == i)) {
                *value = i;
                changed = true;
            }
            PopID();
        }
        endDropdown();
    }
    endSetting();
    return changed;
}

bool settingSegments(const SettingText& text, int* value, const char* const* names, int count) {
    float widest = 0.0f;
    for (int i = 0; i < count; ++i) widest = ImMax(widest, textWidth(names[i]));
    const float width = ImMax(px(settingWidth), (widest + px(20)) * count);
    if (!beginSetting(text, width)) return false;
    const bool changed = textSegments("##segments", value, names, count, width, px(settingHeight));
    endSetting();
    return changed;
}

namespace {
template<class T>
bool settingNumber(const SettingText& text, T* value, T min, T max, const char* format) {
    if (!beginSetting(text, px(settingWidth))) return false;
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(px(settingWidth), px(settingHeight)));
    ItemSize(bb);
    const bool changed = numberBox("##number", bb, value, min, max, format, true, static_cast<float>(max - min) / 300.0f,
                                   ImDrawFlags_RoundCornersAll);
    RenderNavCursor(bb, GetID("##number"));
    endSetting();
    return changed;
}
} // namespace

bool settingInt(const SettingText& text, int* value, int min, int max, const char* format) {
    return settingNumber(text, value, min, max, format);
}

bool settingFloat(const SettingText& text, float* value, float min, float max, const char* format) {
    return settingNumber(text, value, min, max, format);
}

float settingsButtonWidth(const char* label, Icon icon) {
    return textWidth(label) + px(24) + (icon != Icon::None ? px(18) : 0.0f);
}

bool settingsButton(const char* label, float width, bool primary, Icon icon) {
    return button(label, {width > 0.0f ? width : settingsButtonWidth(label, icon), px(settingHeight)}, primary, icon);
}

bool dangerButton(const char* label, float width) {
    return filledButton(label, {width, px(settingHeight)}, theme::danger, Icon::None);
}

bool settingButton(const SettingText& text, const char* label, Icon icon) {
    const float width = settingsButtonWidth(label, icon);
    if (!beginSetting(text, width)) return false;
    const bool pressed = settingsButton(label, width, false, icon);
    endSetting();
    return pressed;
}

bool settingShortcut(const SettingText& text, const char* binding, bool recording, bool* cleared) {
    if (!beginSetting(text, px(settingWidth))) return false;
    const float height = px(settingHeight);
    if (cleared && !recording) {
        const ImVec2 at = GetCursorScreenPos();
        // The clear button sits inside the field, so the binding keeps the same width with and without it.
        SetCursorScreenPos(at + ImVec2(px(settingWidth) - height, 0));
        if (toolButton("##clear", Icon::Close, false, "Clear shortcut", height)) *cleared = true;
        SetCursorScreenPos(at);
    }
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(px(settingWidth) - (cleared && !recording ? height + px(2) : 0.0f), height));
    const ImGuiID id = GetID("##binding");
    ItemSize(bb);
    bool pressed = false;
    if (ItemAdd(bb, id)) {
        bool hovered, held;
        pressed = ButtonBehavior(bb, id, &hovered, &held);
        auto* list = GetWindowDrawList();
        fieldShape(list, bb, recording ? color(theme::selection) : color(hovered ? theme::fieldHover : theme::field));
        textIn(list, ImRect(bb.Min + ImVec2(px(8), 0), bb.Max - ImVec2(px(8), 0)), recording ? "Press a key..." : binding,
               color(recording ? 0xffffffff : theme::text), {0.5f, 0.5f});
        if (!recording && textWidth(binding) > bb.GetWidth() - px(16)) hint(binding);
        RenderNavCursor(bb, id);
    }
    endSetting();
    return pressed;
}

bool settingColor(const SettingText& text, float* rgb) {
    const float width = px(112), height = px(settingHeight);
    if (!beginSetting(text, width)) return false;
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(width, height));
    const ImGuiID id = GetID("##color"), popup = GetID("##color_popup");
    ItemSize(bb);
    bool changed = false;
    if (ItemAdd(bb, id)) {
        bool hovered, held;
        if (ButtonBehavior(bb, id, &hovered, &held)) OpenPopupEx(popup);
        auto* list = GetWindowDrawList();
        fieldShape(list, bb, color(hovered ? theme::fieldHover : theme::field));
        const std::uint32_t packed = packRgb({rgb[0], rgb[1], rgb[2]});
        const ImRect swatch(bb.Min + ImVec2(px(5), px(5)), {bb.Min.x + height - px(5) + px(8), bb.Max.y - px(5)});
        list->AddRectFilled(swatch.Min, swatch.Max, color(packed), px(3));
        list->AddRect(swatch.Min, swatch.Max, color(0xffffff30), px(3));
        char hex[8];
        std::snprintf(hex, sizeof(hex), "#%06X", packed >> 8);
        textIn(list, ImRect({swatch.Max.x + px(8), bb.Min.y}, bb.Max), hex, color(theme::text), {0, 0.5f}, monoFont);
        RenderNavCursor(bb, id);
    }
    if (IsPopupOpen(popup, ImGuiPopupFlags_None)) {
        SetNextWindowPos({bb.Max.x, bb.Max.y + px(2)}, ImGuiCond_Appearing, {1, 0});
        PushStyleVar(ImGuiStyleVar_WindowPadding, {px(8), px(8)});
        const bool open = BeginPopupEx(popup, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize |
                                                  ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        PopStyleVar();
        if (open) {
            SetNextItemWidth(px(200));
            changed = ColorPicker3("##picker", rgb, ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_NoSidePreview |
                                   ImGuiColorEditFlags_DisplayHex);
            EndPopup();
        }
    }
    endSetting();
    return changed;
}

void settingInfo(const char* title, const char* value) {
    const float width = ImMin(textWidth(value) + 1.0f, settingsWidth() * 0.62f);
    if (!beginSetting({title}, width)) return;
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(width, px(settingHeight)));
    ItemSize(bb);
    ItemAdd(bb, 0);
    PushStyleColor(ImGuiCol_Text, vec(theme::textDim));
    const float y = ImFloor(bb.GetCenter().y - GetFontSize() * 0.5f);
    RenderTextEllipsis(GetWindowDrawList(), {bb.Min.x, y}, {bb.Max.x, y + GetFontSize()}, bb.Max.x, value, nullptr, nullptr);
    PopStyleColor();
    if (textWidth(value) > width) hint(value);
    endSetting();
}

void settingNote(const char* text, std::uint32_t tint, Icon icon) {
    // Notes explain the rows around them, so a search only shows them with their whole page.
    if (settings.filter[0] && !(settings.page && containsNoCase(settings.page, settings.filter))) return;
    settingsHeadings();
    ++settings.shown;
    const float width = settingsWidth();
    const float inset = px(12), iconSpace = icon != Icon::None ? px(24) : 0.0f;
    const ImVec2 extent = CalcTextSize(text, nullptr, false, width - inset * 2 - iconSpace);
    Dummy({0, px(6)});
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(width, extent.y + px(20)));
    auto* list = GetWindowDrawList();
    list->AddRectFilled(bb.Min, bb.Max, color(tint ? tint : theme::text, tint ? 0.10f : 0.045f), px(6));
    if (icon != Icon::None)
        drawIcon(list, icon, bb.Min + ImVec2(inset + px(7), px(10) + GetFontSize() * 0.5f), px(14), color(tint ? tint : theme::textDim));
    list->AddText(GetFont(), GetFontSize(), bb.Min + ImVec2(inset + iconSpace, px(10)), color(theme::text, 0.88f), text, nullptr,
                  width - inset * 2 - iconSpace);
    Dummy(bb.GetSize());
    Dummy({0, px(6)});
    settings.firstRow = true;
}

bool settingsField(const char* id, char* buffer, std::size_t capacity, const char* placeholder, float width, bool* reveal) {
    const ImVec2 pos = GetCursorScreenPos();
    const float height = px(settingHeight), eye = reveal ? height : 0.0f;
    const ImRect bb(pos, pos + ImVec2(width, height));
    auto* list = GetWindowDrawList();
    list->AddRectFilled(bb.Min, bb.Max, color(theme::textField), px(rounding));
    PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0)); // The outline below shows the focus instead.
    PushStyleVar(ImGuiStyleVar_FramePadding, {px(8), (height - GetFontSize()) * 0.5f});
    SetNextItemWidth(width - eye);
    PushFont(monoFont, 0.0f);
    const bool entered = InputTextWithHint(id, placeholder, buffer, capacity, ImGuiInputTextFlags_EnterReturnsTrue |
        ImGuiInputTextFlags_AutoSelectAll | (reveal && !*reveal ? ImGuiInputTextFlags_Password : ImGuiInputTextFlags_None));
    PopFont();
    const bool active = IsItemActive();
    PopStyleVar();
    PopStyleColor(2);
    list->AddRect(bb.Min, bb.Max, color(active ? theme::selection : blendRgb(theme::outline, theme::textDim, 0.12f)), px(rounding));
    if (reveal) {
        PushID(id);
        SameLine(0, 0);
        if (toolButton("##reveal", *reveal ? Icon::EyeOff : Icon::Eye, false, *reveal ? "Hide" : "Show", height)) *reveal = !*reveal;
        PopID();
    }
    return entered;
}

void levelMeter(float level, bool live, float width) {
    const ImVec2 pos = GetCursorScreenPos();
    const float height = px(settingHeight);
    ItemSize(ImVec2(width, height));
    constexpr int bars = 26;
    const float step = width / bars, bar = ImMax(1.0f, ImFloor(step * 0.55f));
    auto* list = GetWindowDrawList();
    const float smooth = ImSaturate(level) * bars;
    for (int i = 0; i < bars; ++i) {
        const float x = ImFloor(pos.x + width - bar - (bars - 1 - i) * step);
        const bool lit = live && static_cast<float>(i) + 0.5f < smooth;
        const std::uint32_t tint = i >= bars - 4 ? theme::warning : theme::selection;
        list->AddRectFilled({x, pos.y + px(6)}, {x + bar, pos.y + height - px(6)},
                            lit ? color(tint) : color(theme::field, live ? 1.0f : 0.7f), bar * 0.5f);
    }
}

static bool themeCard(const char* label, const ThemeSettings& t, bool selected, float width) {
    const float preview = ImFloor(width * 0.56f);
    const ImVec2 pos = GetCursorScreenPos();
    const ImRect bb(pos, pos + ImVec2(width, preview + px(30)));
    const ImGuiID id = GetID(label);
    ItemSize(bb);
    if (!ItemAdd(bb, id)) return false;
    bool hovered, held;
    const bool pressed = ButtonBehavior(bb, id, &hovered, &held);
    auto* list = GetWindowDrawList();
    const ImRect art(bb.Min, {bb.Max.x, bb.Min.y + preview});
    const auto fill = [&](float x0, float y0, float x1, float y1, const std::array<float, 3>& rgb, float r) {
        const ImVec2 size = art.GetSize();
        list->AddRectFilled(art.Min + size * ImVec2(x0, y0), art.Min + size * ImVec2(x1, y1), color(packRgb(rgb)), px(r));
    };
    list->AddRectFilled(art.Min, art.Max, color(packRgb(t.background)), px(6));
    fill(0.04f, 0.17f, 0.62f, 0.94f, t.surface, 3);
    fill(0.65f, 0.17f, 0.96f, 0.94f, t.surface, 3);
    fill(0.67f, 0.22f, 0.94f, 0.54f, t.panel, 2);
    fill(0.70f, 0.28f, 0.91f, 0.34f, t.control, 1.5f);
    fill(0.70f, 0.28f, 0.83f, 0.34f, t.accent, 1.5f);
    fill(0.70f, 0.41f, 0.91f, 0.47f, t.control, 1.5f);
    fill(0.67f, 0.59f, 0.94f, 0.89f, t.panel, 2);
    fill(0.70f, 0.66f, 0.86f, 0.69f, t.text, 1);
    fill(0.70f, 0.76f, 0.80f, 0.79f, t.textDim, 1);
    fill(0.04f, 0.06f, 0.13f, 0.10f, t.text, 1);
    fill(0.16f, 0.06f, 0.24f, 0.10f, t.textDim, 1);
    fill(0.84f, 0.05f, 0.96f, 0.11f, t.accent, 2);
    fill(0.27f, 0.42f, 0.39f, 0.62f, t.control, 8);
    list->AddRect(art.Min, art.Max, selected ? color(theme::selection) : color(hovered ? 0xffffff40 : 0xffffff1c), px(6), 0,
                  px(selected ? 2.0f : 1.0f));
    const float cy = art.Max.y + px(17);
    textIn(list, ImRect({bb.Min.x + px(1), cy - px(10)}, {bb.Max.x - px(20), cy + px(10)}), label,
           color(selected || hovered ? theme::text : theme::textDim));
    if (selected) drawIcon(list, Icon::Check, {bb.Max.x - px(9), cy}, px(12), lighten(theme::selection, 40));
    RenderNavCursor(art, id);
    return pressed;
}

int themeCards(const char* const* names, const ThemeSettings* themes, int count, int selected) {
    if (!std::any_of(names, names + count, [](const char* name) { return settingMatches({name}); })) return -1;
    settingsHeadings();
    ++settings.shown;
    const float gap = px(12);
    const float width = ImFloor((settingsWidth() - gap * (count - 1)) / count);
    int chosen = -1;
    Dummy({0, px(12)});
    for (int i = 0; i < count; ++i) {
        if (i) SameLine(0, gap);
        if (themeCard(names[i], themes[i], selected == i, width)) chosen = i;
    }
    Dummy({0, px(4)});
    return chosen;
}

void settingsToast(const char* text, float alpha) {
    auto* window = GetCurrentWindow();
    auto* list = GetForegroundDrawList();
    const float wrap = window->Size.x * 0.6f;
    const ImVec2 size = CalcTextSize(text, nullptr, false, wrap);
    const ImVec2 half(size.x * 0.5f + px(14), size.y * 0.5f + px(8));
    const ImVec2 center(window->Pos.x + window->Size.x * 0.5f, window->Pos.y + window->Size.y - px(18) - half.y);
    const ImRect bb(ImFloor(center - half), ImFloor(center + half));
    list->AddRectFilled(bb.Min + ImVec2(0, px(2)), bb.Max + ImVec2(0, px(2)), color(0x00000070, alpha), px(8));
    list->AddRectFilled(bb.Min, bb.Max, color(theme::fieldHover, alpha), px(8));
    list->AddRect(bb.Min, bb.Max, color(blendRgb(theme::outline, theme::textDim, 0.35f), alpha), px(8));
    list->AddText(GetFont(), GetFontSize(), bb.Min + ImVec2(px(14), px(8)), color(theme::text, alpha), text, nullptr, wrap);
}

} // namespace bui
