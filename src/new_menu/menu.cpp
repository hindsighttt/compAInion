#define IMGUI_DEFINE_MATH_OPERATORS
#include "menu.hpp"

#include <imgui_internal.h>

#include <cmath>
#include <vector>

#include "fonts.hpp"

namespace waifu::menu {
namespace {

using namespace ImGui;

// Palette and control dimensions from NewMenu's colors.h and elements.h.
constexpr ImVec4 gray(int value) {
    return {value / 255.0f, value / 255.0f, value / 255.0f, 1.0f};
}

constexpr ImVec4 accent{230 / 255.0f, 55 / 255.0f, 55 / 255.0f, 1.0f};
constexpr auto surface = gray(15);
constexpr auto bar = gray(18);
constexpr auto selectedSurface = gray(21);
constexpr auto field = gray(23);
constexpr auto line = gray(24);
constexpr auto optionSurface = gray(26);
constexpr auto muted = gray(92);
constexpr auto hoverText = gray(123);
constexpr auto white = gray(255);
constexpr float padding = 12.0f;
constexpr float rounding = 3.0f;
constexpr float fieldHeight = 32.0f;
ImGuiStyle baseStyle;

ImFont* icons;
ImFont* monospace;

ImU32 color(ImVec4 value, float alpha = 1.0f) {
    value.w *= alpha;
    return GetColorU32(value);
}

float approach(float current, float target, float speed) {
    return ImLerp(current, target, 1.0f - std::exp(-speed * GetIO().DeltaTime));
}

float animated(ImGuiID id, float target, float speed, bool linear = false, float initial = 0.0f) {
    auto* storage = GetStateStorage();
    const float previous = storage->GetFloat(id, initial);
    const float value = linear ? fade(previous, target, speed) : approach(previous, target, speed);
    storage->SetFloat(id, value);
    return value;
}

void fill(const ImRect& rect, ImVec4 value, float alpha = 1.0f, float radius = rounding) {
    GetWindowDrawList()->AddRectFilled(rect.Min, rect.Max, color(value, alpha), px(radius));
}

void text(const ImRect& rect, const char* label, ImVec4 value, ImVec2 align = {0, 0.5f},
          ImFont* font = nullptr, float size = 0.0f) {
    const char* end = FindRenderedTextEnd(label);
    if (end == label || rect.GetWidth() <= 0.0f) return;
    if (!font) font = GetFont();
    size = size > 0.0f ? px(size) : GetFontSize();
    const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label, end);
    const ImVec2 pos = ImFloor(rect.Min + ImMax(ImVec2(0, 0), (rect.GetSize() - extent) * align));
    const ImVec4 clip{rect.Min.x, rect.Min.y, rect.Max.x, rect.Max.y};
    GetWindowDrawList()->AddText(font, size, pos, color(value), label, end, 0.0f, &clip);
}

void divider(const ImRect& rect) {
    GetWindowDrawList()->AddLine(rect.GetBL(), rect.Max, color(line));
}

void arrow(ImVec2 center, float rotation, ImVec4 value, float radius = 4.0f) {
    const float angle = rotation * IM_PI;
    const auto point = [=](float x, float y) {
        return center + ImRotate(ImVec2(px(x), px(y)), std::cos(angle), std::sin(angle));
    };
    GetWindowDrawList()->AddTriangleFilled(point(-radius, -2.0f), point(radius, -2.0f),
                                          point(0, 2.0f), color(value));
}

struct Row {
    ImGuiID id;
    ImRect bounds;
    bool hovered = false;
    bool held = false;
    bool pressed = false;
    bool visible = false;

    Row(const char* label, ImVec2 size, ImGuiButtonFlags flags = 0)
        : id(GetCurrentWindow()->GetID(label)), bounds(GetCursorScreenPos(), GetCursorScreenPos() + size) {
        if (GetCurrentWindow()->SkipItems) return;
        ItemSize(bounds);
        visible = ItemAdd(bounds, id);
        if (!visible) return;
        pressed = ButtonBehavior(bounds, id, &hovered, &held, flags);
        RenderNavCursor(bounds, id);
    }
};

float availableWidth() {
    return ImMax(1.0f, GetContentRegionAvail().x);
}

void labelText(const char* label, ImVec4 tint = muted) {
    const char* end = FindRenderedTextEnd(label);
    if (end == label) return;
    PushStyleColor(ImGuiCol_Text, tint);
    TextUnformatted(label, end);
    PopStyleColor();
}

bool numeric(const char* label, ImGuiDataType type, void* value, const void* min, const void* max,
             const char* format, ImGuiSliderFlags flags, float dragSpeed = 0.0f) {
    auto* window = GetCurrentWindow();
    if (window->SkipItems) return false;

    ImGuiContext& g = *GImGui;
    const auto id = window->GetID(label);
    const auto pos = GetCursorScreenPos();
    const bool drag = dragSpeed > 0.0f;
    const ImRect bounds(pos, pos + ImVec2(availableWidth(), px(drag ? 38.0f : 48.0f)));
    const ImRect track(bounds.Min + ImVec2(0, px(23)), bounds.Max - ImVec2(0, px(5)));
    ItemSize(bounds);
    if (!ItemAdd(bounds, id, &bounds, ImGuiItemFlags_Inputable)) return false;

    const bool hovered = ItemHoverable(bounds, id, g.LastItemData.ItemFlags);
    bool entering = TempInputIsActive(id);
    if (!entering) {
        const bool clicked = hovered && IsMouseClicked(ImGuiMouseButton_Left, ImGuiInputFlags_None, id);
        if (clicked || g.NavActivateId == id) {
            if (clicked) SetKeyOwner(ImGuiKey_MouseLeft, id);
            entering = (clicked && (g.IO.KeyCtrl || (drag && g.IO.MouseClickedCount[0] == 2))) ||
                       (g.NavActivateId == id && (g.NavActivateFlags & ImGuiActivateFlags_PreferInput));
            if (!entering) {
                SetActiveID(id, window);
                SetFocusID(id, window);
                FocusWindow(window);
                g.ActiveIdUsingNavDirMask = (1 << ImGuiDir_Left) | (1 << ImGuiDir_Right);
            }
        }
    }

    const float activity = animated(ImHashStr("activity", 0, id), g.ActiveId == id || hovered ? 1.0f : 0.0f, 12.0f);
    const auto tint = ImLerp(muted, white, activity);
    if (entering) {
        fill(bounds, field);
        PushStyleColor(ImGuiCol_FrameBg, field);
        const bool changed = TempInputScalar(bounds, id, label, type, value, format, min, max);
        PopStyleColor();
        SetCursorScreenPos(pos);
        ItemSize(bounds);
        return changed;
    }

    ImRect grab;
    bool changed = drag ? DragBehavior(id, type, value, dragSpeed, min, max, format, flags)
                        : SliderBehavior(track, id, type, value, min, max, format, flags, &grab);
    if (changed) MarkItemEdited(id);

    char display[64];
    DataTypeFormatString(display, IM_ARRAYSIZE(display), type, value, format);
    const float displayWidth = CalcTextSize(display).x;
    const ImRect upper(bounds.Min, ImVec2(bounds.Max.x, drag ? bounds.Max.y : bounds.Min.y + px(24)));
    const float displayPadding = drag ? px(padding) : 0.0f;
    if (drag) fill(bounds, ImLerp(field, optionSurface, activity));
    text({upper.Min + ImVec2(displayPadding, 0), upper.Max - ImVec2(displayWidth + px(padding * 2), 0)}, label, tint);
    text({upper.Min, upper.Max - ImVec2(displayPadding, 0)}, display, white, {1, 0.5f});

    if (!drag) {
        const ImVec2 center = track.GetCenter();
        const float target = grab.GetWidth() > 0.0f ? grab.GetCenter().x - track.Min.x : 0.0f;
        const float offset = animated(ImHashStr("thumb", 0, id), target, 20.0f, false, target);
        const float x = ImClamp(track.Min.x + offset, track.Min.x, track.Max.x);
        fill({{track.Min.x, center.y - px(4)}, {track.Max.x, center.y + px(4)}}, field, 1.0f, 4.0f);
        fill({{track.Min.x, center.y - px(4)}, {x, center.y + px(4)}}, accent, 1.0f, 4.0f);
        GetWindowDrawList()->AddCircleFilled({x, center.y}, px(6), color(white));
    }
    RenderNavCursor(bounds, id);
    divider(bounds);
    return changed;
}

void focusLine(ImGuiID id, ImRect rect) {
    const float focus = animated(ImHashStr("focus", 0, id), IsItemActive() ? 1.0f : 0.0f, 8.0f, true);
    const auto start = rect.GetBL() + ImVec2(px(8), -px(4));
    const auto end = rect.Max - ImVec2(px(8), px(4));
    GetWindowDrawList()->AddLine(start, end, color(gray(35)));
    GetWindowDrawList()->AddLine(start, ImLerp(start, end, focus), color(accent, focus));
}

} // namespace

float fade(float current, float target, float speed) {
    const float step = speed * GetIO().DeltaTime;
    return current < target ? ImMin(current + step, target) : ImMax(current - step, target);
}

void initialize() {
    auto& style = GetStyle();
    StyleColorsDark(&style);
    for (auto& tint : style.Colors) {
        const float luma = tint.x * 0.2126f + tint.y * 0.7152f + tint.z * 0.0722f;
        tint.x = tint.y = tint.z = luma;
    }
    style.WindowPadding = {padding, padding};
    style.FramePadding = {padding, 8.0f};
    style.ItemSpacing = {6.0f, 4.0f};
    style.WindowRounding = 5.0f;
    style.ChildRounding = rounding;
    style.FrameRounding = rounding;
    style.PopupRounding = rounding;
    style.ScrollbarRounding = rounding;
    style.ScrollbarSize = 6.0f;
    style.DockingSeparatorSize = 3.0f;
    style.WindowBorderSize = 0.0f;
    style.PopupBorderSize = 1.0f;
    style.Colors[ImGuiCol_WindowBg] = surface;
    style.Colors[ImGuiCol_ChildBg] = bar;
    style.Colors[ImGuiCol_PopupBg] = selectedSurface;
    style.Colors[ImGuiCol_Border] = line;
    style.Colors[ImGuiCol_FrameBg] = field;
    style.Colors[ImGuiCol_FrameBgHovered] = optionSurface;
    style.Colors[ImGuiCol_FrameBgActive] = optionSurface;
    style.Colors[ImGuiCol_ScrollbarBg] = {0, 0, 0, 0};
    style.Colors[ImGuiCol_ScrollbarGrab] = gray(35);
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = gray(56);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = muted;
    style.Colors[ImGuiCol_TextDisabled] = hoverText;
    style.Colors[ImGuiCol_TextSelectedBg] = {accent.x, accent.y, accent.z, 0.35f};
    style.Colors[ImGuiCol_NavCursor] = accent;

    style.Colors[ImGuiCol_TitleBg] = bar;
    style.Colors[ImGuiCol_TitleBgActive] = selectedSurface;
    style.Colors[ImGuiCol_Tab] = field;
    style.Colors[ImGuiCol_TabHovered] = optionSurface;
    style.Colors[ImGuiCol_TabSelected] = selectedSurface;
    style.Colors[ImGuiCol_TabSelectedOverline] = accent;
    style.Colors[ImGuiCol_TabDimmed] = bar;
    style.Colors[ImGuiCol_TabDimmedSelected] = selectedSurface;
    style.Colors[ImGuiCol_DockingPreview] = {accent.x, accent.y, accent.z, 0.45f};
    style.Colors[ImGuiCol_SeparatorHovered] = hoverText;
    style.Colors[ImGuiCol_SeparatorActive] = accent;
    baseStyle = style;

    auto& io = GetIO();
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    io.FontDefault = io.Fonts->AddFontFromMemoryTTF(instrument_sans_data.data(),
        static_cast<int>(instrument_sans_data.size()), 14.0f, &config);
    icons = io.Fonts->AddFontFromMemoryTTF(icons_data.data(), static_cast<int>(icons_data.size()), 9.0f, &config);
    monospace = io.Fonts->AddFontFromMemoryTTF(jetbrains_data.data(), static_cast<int>(jetbrains_data.size()), 14.0f, &config);
}

void setScale(float scale) {
    auto& style = GetStyle();
    style = baseStyle;
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
}

float px(float units) { return units * GetStyle().FontScaleDpi; }

float buttonWidth(const char* label) {
    return CalcTextSize(label, nullptr, true).x + px(padding * 2);
}

void titleBar(const char* title, bool* open) {
    const ImVec2 pos = GetWindowPos();
    const float width = GetWindowWidth();
    const float height = px(open ? 50.0f : 38.0f);
    const ImRect bounds(pos, pos + ImVec2(width, height));
    GetWindowDrawList()->AddRectFilled(bounds.Min, bounds.Max, color(bar),
                                      GetStyle().WindowRounding, ImDrawFlags_RoundCornersTop);
    divider(bounds);
    text({bounds.Min + ImVec2(px(open ? 25.0f : padding), 0), bounds.Max - ImVec2(px(40), 0)}, title, white,
         {0, 0.5f}, GetFont(), 16.0f);
    if (open) {
        SetCursorScreenPos(pos + ImVec2(width - px(43), px(9)));
        const Row close("##CloseMenu", {px(32), px(32)});
        const float hover = animated(close.id, close.hovered ? 1.0f : 0.0f, 12.0f);
        fill(close.bounds, field, hover);
        const auto center = close.bounds.GetCenter();
        const auto tint = color(ImLerp(muted, white, hover));
        GetWindowDrawList()->AddLine(center - ImVec2(px(4), px(4)), center + ImVec2(px(4), px(4)), tint, px(1.5f));
        GetWindowDrawList()->AddLine(center + ImVec2(-px(4), px(4)), center + ImVec2(px(4), -px(4)), tint, px(1.5f));
        if (close.pressed) *open = false;
    }
    SetCursorScreenPos(pos + ImVec2(px(padding), height + px(padding)));
}

bool section(const char* label, bool selected, float width) {
    const auto id = GetID(label);
    const auto selectionId = ImHashStr("section height", 0, id);
    const float added = animated(selectionId, selected ? 11.0f : 0.0f, 12.0f, false, selected ? 11.0f : 0.0f);
    const Row row(label, {ImMax(1.0f, width), std::round(px(27.0f + added))});
    if (!row.visible) return false;
    const float opacity = animated(id, selected ? 1.0f : 0.0f, 6.0f, true, selected ? 1.0f : 0.0f);
    const float shift = animated(ImHashStr("section offset", 0, id), selected ? 23.0f : 0.0f, 12.0f);
    const float textAmount = animated(ImHashStr("section text", 0, id), selected ? 1.0f : row.hovered ? 0.45f : 0.0f, 12.0f);
    const float halfHeight = px(7.0f * added / 11.0f);
    fill(row.bounds, selectedSurface, opacity);
    const auto at = ImVec2(row.bounds.Min.x + px(padding), row.bounds.GetCenter().y);
    fill({at - ImVec2(0, halfHeight), at + ImVec2(px(3), halfHeight)}, accent, opacity, 1.0f);
    text({row.bounds.Min + ImVec2(px(padding + shift), 0), row.bounds.Max}, label, ImLerp(muted, white, textAmount));
    return row.pressed;
}

bool button(const char* label, ImVec2 size) {
    if (size.x <= 0) size.x = buttonWidth(label);
    if (size.y <= 0) size.y = px(fieldHeight);
    const Row row(label, size);
    if (!row.visible) return false;
    auto* storage = GetStateStorage();
    const auto pulseId = ImHashStr("pulse", 0, row.id);
    bool pulse = storage->GetBool(pulseId) || row.pressed || row.held;
    const float opacity = animated(row.id, pulse ? 1.0f : 0.0f, 8.0f, true);
    if (opacity >= 0.99f) pulse = false;
    storage->SetBool(pulseId, pulse);
    const float hover = animated(ImHashStr("hover", 0, row.id), row.hovered ? 1.0f : 0.0f, 12.0f);
    fill(row.bounds, ImLerp(field, gray(35), hover));
    fill(row.bounds, accent, opacity);
    text(row.bounds, label, white, {0.5f, 0.5f});
    RenderNavCursor(row.bounds, row.id);
    return row.pressed;
}

bool checkbox(const char* label, bool* value, bool compact) {
    const float width = compact ? CalcTextSize(label, nullptr, true).x + px(25) : availableWidth();
    const Row row(label, {width, px(compact ? fieldHeight : 38.0f)});
    if (row.pressed) {
        *value = !*value;
        MarkItemEdited(row.id);
    }
    if (!row.visible) return false;
    const float opacity = animated(row.id, *value ? 1.0f : 0.0f, 6.0f, true);
    const float offset = animated(ImHashStr("checkbox offset", 0, row.id), *value || opacity > 0 ? 7.0f : 0.0f, 16.0f);
    const float tint = animated(ImHashStr("checkbox text", 0, row.id), *value ? 1.0f : row.hovered ? 0.5f : 0.0f, 16.0f);
    const ImVec2 center{row.bounds.Max.x - px(7), row.bounds.GetCenter().y};
    const ImRect box(center - ImVec2(px(7), px(7)), center + ImVec2(px(7), px(7)));
    fill(box, field);
    fill({center - ImVec2(px(offset), px(offset)), center + ImVec2(px(offset), px(offset))}, accent, opacity);
    text({row.bounds.Min, row.bounds.Max - ImVec2(px(20), 0)}, label, ImLerp(muted, white, tint));
    text(box, "D", {field.x, field.y, field.z, opacity}, {0.5f, 0.5f}, icons, 8.0f);
    if (!compact) divider(row.bounds);
    return row.pressed;
}

void heading(const char* label) {
    const ImRect bounds(GetCursorScreenPos(), GetCursorScreenPos() + ImVec2(availableWidth(), px(38)));
    Dummy(bounds.GetSize());
    fill(bounds, selectedSurface);
    text({bounds.Min + ImVec2(px(padding), 0), bounds.Max}, label, white);
}

bool header(const char* label, bool defaultOpen) {
    const Row row(label, {availableWidth(), px(38)});
    auto* storage = GetStateStorage();
    const auto openId = ImHashStr("open", 0, row.id);
    bool open = storage->GetBool(openId, defaultOpen);
    if (row.pressed) {
        open = !open;
        storage->SetBool(openId, open);
    }
    if (row.visible) {
        const float amount = animated(row.id, open ? 1.0f : 0.0f, 12.0f, false, defaultOpen ? 1.0f : 0.0f);
        fill(row.bounds, selectedSurface);
        text({row.bounds.Min + ImVec2(px(padding), 0), row.bounds.Max - ImVec2(px(25), 0)}, label,
             ImLerp(hoverText, white, amount));
        arrow({row.bounds.Max.x - px(padding + 3), row.bounds.GetCenter().y}, amount, ImLerp(muted, white, amount));
        RenderNavCursor(row.bounds, row.id);
    }
    return open;
}

bool beginCombo(const char* label, const char* preview, float width) {
    const bool caption = FindRenderedTextEnd(label) != label;
    const Row row(label, {width > 0.0f ? ImMin(width, availableWidth()) : availableWidth(),
                          px(caption ? 62.0f : fieldHeight)});
    if (!row.visible) return false;
    const auto popupId = ImHashStr("NewMenu dropdown", 0, row.id);
    bool open = IsPopupOpen(popupId, ImGuiPopupFlags_None);
    if (row.pressed && !open) {
        OpenPopupEx(popupId, ImGuiPopupFlags_None);
        open = true;
    }
    const float opacity = animated(row.id, open ? 1.0f : 0.0f, 8.0f, true);
    const float rotation = animated(ImHashStr("dropdown arrow", 0, row.id), open ? 1.0f : 0.0f, 12.0f);
    const ImRect box({row.bounds.Min.x, row.bounds.Min.y + px(caption ? 25.0f : 0.0f)},
                     row.bounds.Max - ImVec2(0, px(caption ? 5.0f : 0.0f)));
    if (caption) {
        text({row.bounds.Min, ImVec2(row.bounds.Max.x, box.Min.y)}, label, ImLerp(muted, white, opacity));
        divider(row.bounds);
    }
    fill(box, row.hovered ? optionSurface : field);
    text({box.Min + ImVec2(px(padding), 0), box.Max - ImVec2(px(24), 0)}, preview, white);
    arrow({box.Max.x - px(padding + 3), box.GetCenter().y}, rotation, white);
    RenderNavCursor(row.bounds, row.id);
    if (!open) return false;

    SetNextWindowSizeConstraints({box.GetWidth(), 0}, {box.GetWidth(), px(fieldHeight * 7.0f + 12.0f)});
    PushStyleVar(ImGuiStyleVar_Alpha, GetStyle().Alpha * ImMax(0.06f, opacity));
    PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
    if (BeginComboPopup(popupId, box, ImGuiComboFlags_None)) return true;
    PopStyleVar(2);
    return false;
}

void endCombo() {
    // BeginComboPopup uses the combo depth to reuse the same window on each frame.
    ImGui::EndCombo();
    PopStyleVar(2);
}

bool selectable(const char* label, bool selected) {
    const Row row(label, {availableWidth(), px(fieldHeight)});
    if (!row.visible) return false;
    const float opacity = animated(row.id, selected ? 1.0f : row.hovered ? 0.65f : 0.0f, 8.0f);
    const float offset = animated(ImHashStr("option text", 0, row.id), selected ? 16.0f : 0.0f, 12.0f);
    fill(row.bounds, optionSurface, opacity);
    text({row.bounds.Min + ImVec2(px(padding), 0), row.bounds.Max}, "D",
         {accent.x, accent.y, accent.z, offset / 16.0f}, {0, 0.5f}, icons, 9.0f);
    text({row.bounds.Min + ImVec2(px(padding + offset), 0), row.bounds.Max}, label,
         ImLerp(muted, selected ? white : hoverText, opacity));
    RenderNavCursor(row.bounds, row.id);
    if (row.pressed) CloseCurrentPopup();
    return row.pressed;
}

bool combo(const char* label, int* value, const char* const* names, int count) {
    if (!beginCombo(label, *value >= 0 && *value < count ? names[*value] : "")) return false;
    bool changed = false;
    for (int i = 0; i < count; ++i) {
        PushID(i);
        const bool selected = i == *value;
        if (selectable(names[i], selected) && !selected) {
            *value = i;
            changed = true;
        }
        if (selected) SetItemDefaultFocus();
        PopID();
    }
    endCombo();
    return changed;
}

bool sliderInt(const char* label, int* value, int min, int max, const char* format, ImGuiSliderFlags flags) {
    return numeric(label, ImGuiDataType_S32, value, &min, &max, format, flags);
}

bool sliderFloat(const char* label, float* value, float min, float max, const char* format, ImGuiSliderFlags flags) {
    return numeric(label, ImGuiDataType_Float, value, &min, &max, format, flags);
}

bool dragFloat(const char* label, float* value, float speed, float min, float max, const char* format,
               ImGuiSliderFlags flags) {
    return numeric(label, ImGuiDataType_Float, value, &min, &max, format, flags, speed);
}

bool direction(const char* label, float* value, float speed, float min, float max) {
    labelText(label);
    PushID(label);
    bool changed = false;
    // Keep fine relative dragging on each axis.
    for (int i = 0; i < 3; ++i) {
        constexpr const char* axis[] = {"X", "Y", "Z"};
        changed |= dragFloat(axis[i], &value[i], speed, min, max, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    PopID();
    return changed;
}

bool colorEdit(const char* label, float* rgb) {
    PushID(label);
    const auto id = GetID("##Color");
    const auto hueId = ImHashStr("color hue", 0, id);
    auto* storage = GetStateStorage();
    const Row row("##Color", {availableWidth(), px(38)});
    if (row.pressed) OpenPopup("##ColorPopup");
    const bool open = IsPopupOpen("##ColorPopup");
    const float opacity = animated(id, open ? 1.0f : 0.0f, 8.0f, true);
    const float highlight = animated(ImHashStr("color focus", 0, id), open || row.hovered ? 1.0f : 0.0f, 12.0f);
    if (row.visible) {
        text({row.bounds.Min, row.bounds.Max - ImVec2(px(56), 0)}, label, ImLerp(muted, white, highlight));
        const ImRect swatch({row.bounds.Max.x - px(48), row.bounds.Min.y + px(9)}, row.bounds.Max - ImVec2(0, px(9)));
        fill(swatch, {rgb[0], rgb[1], rgb[2], 1});
        GetWindowDrawList()->AddRect(swatch.Min, swatch.Max, color(ImLerp(line, white, highlight * 0.35f)), px(rounding));
        divider(row.bounds);
    }

    bool changed = false;
    if (open) {
        SetNextWindowSize({ImMin(px(250), GetIO().DisplaySize.x), 0.0f});
        PushStyleVar(ImGuiStyleVar_Alpha, GetStyle().Alpha * ImMax(0.06f, opacity));
        if (BeginPopup("##ColorPopup")) {
            heading(label);
            float h, s, v;
            ColorConvertRGBtoHSV(rgb[0], rgb[1], rgb[2], h, s, v);
            if (s == 0.0f || v == 0.0f) h = storage->GetFloat(hueId, h);
            changed = sliderFloat("Hue", &h, 0, 1, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            changed |= sliderFloat("Saturation", &s, 0, 1, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            changed |= sliderFloat("Brightness", &v, 0, 1, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            if (changed) {
                storage->SetFloat(hueId, h);
                ColorConvertHSVtoRGB(h, s, v, rgb[0], rgb[1], rgb[2]);
            }
            constexpr auto clamp = ImGuiSliderFlags_AlwaysClamp;
            changed |= dragFloat("Red", &rgb[0], 0.005f, 0, 1, "%.3f", clamp);
            changed |= dragFloat("Green", &rgb[1], 0.005f, 0, 1, "%.3f", clamp);
            changed |= dragFloat("Blue", &rgb[2], 0.005f, 0, 1, "%.3f", clamp);
            EndPopup();
        }
        PopStyleVar();
    }
    PopID();
    return changed;
}

bool inputDouble(const char* label, double* value, double step, double fastStep, const char* format) {
    labelText(label);
    PushID(label);
    const float width = ImMax(1.0f, availableWidth() - 2.0f * (px(fieldHeight) + GetStyle().ItemSpacing.x));
    SetNextItemWidth(width);
    const bool changedInput = InputScalar("##Value", ImGuiDataType_Double, value, nullptr, nullptr, format);
    focusLine(GetItemID(), {GetItemRectMin(), GetItemRectMax()});
    const double increment = GetIO().KeyCtrl ? fastStep : step;
    SameLine();
    const bool minus = button("-##Subtract", {px(fieldHeight), px(fieldHeight)});
    SameLine();
    const bool plus = button("+##Add", {px(fieldHeight), px(fieldHeight)});
    if (minus) *value -= increment;
    if (plus) *value += increment;
    PopID();
    return changedInput || minus || plus;
}

bool textField(const char* label, const char* hint, char* buffer, size_t capacity, ImGuiInputTextFlags flags) {
    PushID(label);
    BeginGroup();
    labelText(label);
    const bool changed = InputTextEx("##Text", hint, buffer, static_cast<int>(capacity),
                                     {availableWidth(), px(fieldHeight)}, flags);
    focusLine(GetItemID(), {GetItemRectMin(), GetItemRectMax()});
    EndGroup();
    PopID();
    return changed;
}

bool textEditor(const char* label, char* buffer, size_t capacity, ImVec2 size, ImGuiInputTextFlags flags) {
    PushFont(monospace, 14.0f);
    const bool changed = InputTextEx(label, nullptr, buffer, static_cast<int>(capacity), size,
                                    flags | ImGuiInputTextFlags_Multiline);
    PopFont();
    focusLine(GetItemID(), {GetItemRectMin(), GetItemRectMax()});
    return changed;
}

} // namespace waifu::menu
