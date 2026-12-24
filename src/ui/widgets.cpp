#include "widgets.hpp"

#include <imgui_internal.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace ui {

namespace {

constexpr float colorFade = 0.18f; // The site's color transitions.
Color between(Id key, std::string_view what, Color rest, Color other, bool on, float seconds = colorFade) {
    return lerp(rest, other, tween(id(key, what), on ? 1.0f : 0.0f, seconds, seconds == colorFade ? cssEase : swift));
}
struct Press {
    Group group;
    Rect box;
    float amount;
    Press(Id key, const Rect& r, bool held)
        : group(ImGui::GetWindowDrawList()), box(r), amount(pressScale(key, held)) {}
    ~Press() { group.end(amount, {box.cx(), box.cy()}, {}, 1); }
};
struct Dimmed {
    bool on;
    explicit Dimmed(bool off) : on(off) { if (on) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.4f); }
    ~Dimmed() { if (on) ImGui::PopStyleVar(); }
};

struct Result { int index = 0; Color color; };
std::unordered_map<Id, Result> results; // Choices made in a popover, picked up by its control on the next frame.
std::optional<Result> takeResult(Id key) {
    const auto it = results.find(key);
    if (it == results.end()) return std::nullopt;
    const Result result = it->second;
    results.erase(it);
    return result;
}

} // namespace

float pressScale(Id key, bool held) { return 1 - 0.05f * tween(id(key, "press"), held ? 1.0f : 0.0f, colorFade); }

std::string number(const char* format, double value) {
    char out[64];
    std::snprintf(out, sizeof(out), format, value);
    // "-0.00" reads as a mistake.
    if (out[0] == '-' && std::strtod(out, nullptr) == 0) return out + 1;
    return out;
}

// ----- Buttons -----------------------------------------------------------------------------------
float buttonWidth(std::string_view label, bool withIcon, float padding) {
    return textWidth(label, medium13) + padding * 2 + (withIcon ? 24.0f : 0.0f);
}

bool button(Id key, const Rect& r, std::string_view label, Tone tone, Icon glyph, bool enabled, const Type& type) {
    const Hit h = hit(key, r, label, enabled);
    const Dimmed dimmed(!enabled);
    const Press press(key, r, h.held);
    auto* list = ImGui::GetWindowDrawList();
    Color back, front;
    switch (tone) {
    case Tone::Quiet: back = between(key, "h", theme.controlRest, theme.controlHover, h.hovered); front = theme.fg; break;
    case Tone::Light: back = between(key, "h", theme.fg, theme.fg.fade(0.9f), h.hovered); front = theme.bg; break;
    case Tone::Accent: back = between(key, "h", theme.a, theme.a.fade(0.9f), h.hovered); front = theme.onA; break;
    case Tone::Danger: back = between(key, "h", rgb(0x4a1620), rgb(0x64202c), h.hovered); front = rgb(0xffb3bd); break;
    }
    fill(list, r, back, std::min(12.0f, r.h * 0.4f));
    // A faded button fades as one picture, so its dark text stays darker than the faded fill.
    if (!enabled && tone != Tone::Quiet) front = lerp(theme.panel, front, 0.4f).fade(1 / 0.4f);
    const float w = textWidth(label, type), gap = glyph == Icon::None ? 0.0f : 24.0f;
    float x = r.x + (r.w - w - gap) * 0.5f;
    if (glyph != Icon::None) {
        icon(list, glyph, x + 8, r.cy(), 16, front);
        x += gap;
    }
    textIn(list, {x, r.y, w + 1, r.h}, label, type, front);
    if (h.focused) focusRing(r, 12);
    return h.clicked;
}

bool ghostButton(Id key, const Rect& r, std::string_view label) {
    const Hit h = hit(key, r, label);
    const Press press(key, r, h.held);
    auto* list = ImGui::GetWindowDrawList();
    fill(list, r, between(key, "h", theme.controlHover.fade(0), theme.controlHover, h.hovered), 12);
    textIn(list, r, label, medium13, theme.fg, Align::Center);
    if (h.focused) focusRing(r, 12);
    return h.clicked;
}

float splitWidth(std::string_view label, const Type& type, float padding) { return textWidth(label, type) + padding * 2 + 36; }

bool splitButton(Id key, const Rect& r, std::string_view label, const Type& type, float padding, bool enabled) {
    const Hit h = hit(key, r, label, enabled);
    // Its parts overlap, so a disabled one is mixed with what is behind it instead of being see-through.
    const auto shade = [&](Color c) { return enabled ? c : lerp(theme.surface, c, 0.4f); };
    const Press press(key, r, h.held);
    auto* list = ImGui::GetWindowDrawList();
    const float t = tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.3f, swift);
    const Rect grown{r.x - 4 * t, r.y, r.w + 4 * t, r.h}; // Its neighbors make room.
    fill(list, grown, shade(theme.a), 12);
    fill(list, {grown.x, r.y, grown.w - 36, r.h}, shade(theme.fg), 12);
    textIn(list, {grown.x + padding, r.y, r.w - 36 - padding, r.h}, label, type, shade(theme.bg));
    icon(list, Icon::ArrowUpRight, r.r() - 18 + 2 * t, r.cy() - 2 * t, 16, shade(theme.onA));
    if (h.focused) focusRing(r, 12);
    return h.clicked;
}

bool iconButton(Id key, float x, float y, Icon glyph, std::string_view label, const IconOptions& o) {
    const Rect r{x, y, o.size, o.size};
    const Hit h = hit(key, r, label, o.enabled);
    const Dimmed dimmed(!o.enabled);
    {
        const Press press(key, r, h.held);
        auto* list = ImGui::GetWindowDrawList();
        const float t = tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, colorFade, cssEase);
        const float active = tween(id(key, "a"), o.active ? 1.0f : 0.0f, colorFade, cssEase);
        const Color hover = o.closes ? rgb(0xd93a4e) : theme.controlRest;
        fill(list, r, lerp(lerp(hover.fade(0), hover, t), theme.fg, active), o.radius);
        const Color front = lerp(lerp(o.accent ? theme.a : o.bright ? theme.fg : theme.dim, o.closes ? Color{1, 1, 1, 1} : o.accent ? theme.a : theme.fg, t), theme.bg, active);
        const int first = list->VtxBuffer.Size;
        icon(list, glyph, r.cx(), r.cy(), o.glyph, front);
        if (o.mirrored)
            for (int i = first; i < list->VtxBuffer.Size; ++i) list->VtxBuffer[i].pos.x = 2 * r.cx() - list->VtxBuffer[i].pos.x;
        if (h.focused) focusRing(r, o.radius);
    }
    if (o.tip >= 0) tip(h, key, r, label, o.tip);
    return h.clicked;
}

// ----- Switch and segments -------------------------------------------------------------------------
bool toggle(Id key, float x, float y, bool& on, std::string_view label) {
    const Rect r{x, y, switchWidth, switchHeight};
    const Hit h = hit(key, r, label);
    if (h.clicked) on = !on;
    auto* list = ImGui::GetWindowDrawList();
    const float back = tween(id(key, "b"), on ? 1.0f : 0.0f, 0.3f, swift);
    const float knob = tween(id(key, "k"), on ? 1.0f : 0.0f, 0.3f, {0.34f, 1.56f, 0.64f, 1});
    const float wide = 4 * tween(id(key, "w"), h.held ? 1.0f : 0.0f, 0.3f, {0.34f, 1.56f, 0.64f, 1});
    fill(list, r, lerp(theme.controlHover, theme.a, back), 12);
    fill(list, {x + 4 + (20 - (on ? wide : 0)) * knob, y + 4, 16 + wide, 16}, lerp(theme.fg, theme.onA, std::clamp(knob, 0.0f, 1.0f)), 8);
    if (h.focused) focusRing(r, 12);
    return h.clicked;
}

float segmentsWidth(Names options) {
    float width = 8;
    for (const auto& option : options) width += textWidth(option, medium13) + 24;
    return width;
}

bool segments(Id key, const Rect& r, Names options, int& value, bool grow, std::string_view label) {
    (void)label;
    auto* list = ImGui::GetWindowDrawList();
    fill(list, r, theme.controlRest, 12);
    float natural = 8;
    std::vector<float> widths;
    for (const auto& option : options) widths.push_back(textWidth(option, medium13) + 24);
    for (const float w : widths) natural += w;
    // Flex items that grow share the row evenly, unless one of them needs more.
    if (grow) {
        const float even = (r.w - 8) / static_cast<float>(options.size());
        float rest = r.w - 8;
        int flexible = 0;
        for (const float w : widths) (w > even ? rest -= w : static_cast<float>(++flexible));
        for (float& w : widths) if (w <= even) w = rest / static_cast<float>(std::max(flexible, 1));
    }
    bool changed = false;
    std::vector<Rect> boxes;
    float x = r.x + 4;
    for (std::size_t i = 0; i < options.size(); ++i) {
        boxes.push_back({x, r.y + 4, widths[i], 28});
        x += widths[i];
    }
    std::vector<Hit> hits;
    for (std::size_t i = 0; i < options.size(); ++i) {
        hits.push_back(hit(id(key, static_cast<int>(i)), boxes[i], options[i]));
        if (hits.back().clicked && value != static_cast<int>(i)) {
            value = static_cast<int>(i);
            changed = true;
        }
    }
    if (value >= 0 && value < static_cast<int>(options.size())) {
        const Rect& at = boxes[static_cast<std::size_t>(value)];
        const float px = spring(id(key, "x"), at.x - r.x), pw = spring(id(key, "w"), at.w);
        fill(list, {r.x + px, at.y, pw, 28}, theme.fg, 8);
    }
    for (std::size_t i = 0; i < options.size(); ++i) {
        const Id item = id(key, static_cast<int>(i));
        const bool on = value == static_cast<int>(i);
        const Color rest = lerp(theme.dim, theme.fg, tween(id(item, "h"), hits[i].hovered ? 1.0f : 0.0f, 0.2f, swift));
        const Color color = lerp(rest, theme.bg, tween(id(item, "c"), on ? 1.0f : 0.0f, 0.2f, swift));
        textIn(list, boxes[i], options[i], medium13, color, Align::Center);
        if (hits[i].focused) focusRing(boxes[i], 8);
    }
    return changed;
}

// ----- Slider --------------------------------------------------------------------------------------
namespace {
struct Typing { Id key = 0; char text[32]{}; bool focus = false; bool active = false; };
Typing typing;
struct Dragging { float x = 0; double value = 0; };
Dragging dragging;

double stepOf(const char* format) {
    const char* dot = std::strchr(format, '.');
    const int places = dot ? std::atoi(dot + 1) : 0;
    return std::pow(10.0, -places);
}

bool sliderCore(Id key, const Rect& r, std::string_view label, double& value, double min, double max, const SliderOptions& o) {
    auto* list = ImGui::GetWindowDrawList();
    const double step = o.step > 0 ? o.step : o.integer ? 1.0 : stepOf(o.format);
    const auto tidy = [&](double v) { return std::clamp(std::round(std::clamp(v, min, max) / step) * step, min, max); };
    const std::string shown = number(o.format, value);
    const Type numeric{Face::Medium, 13, 19.5f, 0, true};
    const float numberWidth = textWidth(shown, numeric) + 20;
    const Rect numberBox{r.r() - 4 - numberWidth, r.y + (r.h - 27.5f) * 0.5f, numberWidth, 27.5f};
    const bool typingHere = typing.key == key;
    bool changed = false;

    Hit number;
    if (!typingHere) number = hit(id(key, "number"), numberBox, {}, o.enabled, ImGuiButtonFlags_NoNavFocus);
    // The number takes its own clicks, and so does the field while one is typed.
    const Hit h = hit(key, r, label, o.enabled, static_cast<int>(ImGuiButtonFlags_PressedOnClick) | (typingHere ? static_cast<int>(ImGuiButtonFlags_AllowOverlap) : 0));
    if (h.hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (number.hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    auto& io = ImGui::GetIO();
    if (h.held && !number.held) {
        if (ImGui::IsItemActivated() || h.clicked) {
            dragging.x = io.MousePos.x;
            dragging.value = io.KeyShift ? value : tidy(min + (io.MousePos.x - r.x) / r.w * (max - min));
            if (dragging.value != value) {
                value = dragging.value;
                changed = true;
            }
        } else if (io.MousePos.x != dragging.x) {
            dragging.value = std::clamp(dragging.value + (io.MousePos.x - dragging.x) / r.w * (max - min) * (io.KeyShift ? 0.1 : 1.0), min, max);
            dragging.x = io.MousePos.x;
            const double next = tidy(dragging.value);
            if (next != value) {
                value = next;
                changed = true;
            }
        }
    }
    if (h.doubleClicked && !number.hovered && o.reset) {
        value = dragging.value = *o.reset;
        changed = true;
    }
    if (h.focused) { // Arrow keys, as on any slider.
        const int direction = ImGui::IsKeyPressed(ImGuiKey_RightArrow) - ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
        if (direction) {
            value = tidy(value + direction * std::max(step, (max - min) / 100));
            changed = true;
        }
    }
    if (number.clicked) {
        typing = {key, {}, true, false};
        std::snprintf(typing.text, sizeof(typing.text), "%s", ui::number(o.integer ? "%.0f" : "%.6g", value).c_str());
    }

    const Dimmed dimmed(!o.enabled);
    const bool lit = h.hovered || number.hovered || h.held;
    fill(list, r, lerp(theme.controlRest, theme.controlHover, tween(id(key, "h"), lit ? 1.0f : 0.0f, colorFade, cssEase)), 12);
    const float portion = max > min ? static_cast<float>((value - min) / (max - min)) : 0;
    if (portion > 0.0005f) {
        list->PushClipRect(r.min(), {r.x + r.w * portion, r.b()}, true);
        fill(list, r, theme.fill, 12);
        list->PopClipRect();
    }
    const float edge = tween(id(key, "e"), lit ? 1.0f : 0.0f, 0.25f);
    if (edge > 0.01f) {
        const float height = (r.h - 18) * edge, x = r.x + r.w * std::max(portion, 0.03f) - 7;
        fill(list, {x, r.cy() - height * 0.5f, 3, height}, theme.a, 1.5f);
    }
    if (o.showLabel) textIn(list, {r.x + 14, r.y, numberBox.x - r.x - 26, r.h}, label, regular13, theme.fg);
    if (typingHere) {
        const Rect field{r.r() - 84, r.y + 4, 80, 27.5f};
        fill(list, field, theme.bg, 8);
        ImGui::SetNextItemAllowOverlap();
        inputLine(id(key, "typed"), Rect{field.x + 10, field.y + 1, field.w - 20, field.h}, typing.text, sizeof(typing.text), {}, numeric, ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_CharsDecimal, Align::Right, typing.focus);
        typing.focus = false;
        const bool active = ImGui::IsItemActive();
        if (typing.active && !active) {
            char* end = nullptr;
            const double typed = std::strtod(typing.text, &end);
            if (end != typing.text && !ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                value = std::clamp(o.integer ? std::round(typed) : typed, min, max);
                changed = true;
            }
            typing = {};
        } else {
            typing.active = active;
        }
        outline(list, field, theme.a, 8, 2, 2);
    } else {
        if (number.hovered) fill(list, numberBox, theme.controlHover, 8);
        textIn(list, numberBox, shown, numeric, theme.fg, Align::Center);
    }
    if (h.focused) outline(list, r, theme.a, 12, 2, 0);
    return changed;
}
} // namespace

bool typingNumber() { return typing.key && typing.active; }

bool slider(Id key, const Rect& r, std::string_view label, float& value, float min, float max, const SliderOptions& options) {
    double v = value;
    if (!sliderCore(key, r, label, v, min, max, options)) return false;
    value = static_cast<float>(v);
    return true;
}
bool slider(Id key, const Rect& r, std::string_view label, int& value, int min, int max, SliderOptions options) {
    double v = value;
    options.integer = true;
    if (std::string_view(options.format) == "%.2f") options.format = "%.0f";
    if (!sliderCore(key, r, label, v, min, max, options)) return false;
    value = static_cast<int>(std::lround(v));
    return true;
}

// ----- Select --------------------------------------------------------------------------------------
bool select(Id key, const Rect& r, Names options, int& value, std::string_view label) {
    bool changed = false;
    if (const auto result = takeResult(key)) {
        changed = value != result->index;
        value = result->index;
    }
    const Hit h = hit(key, r, label);
    const bool open = popoverOpen(key);
    const std::string shown = value >= 0 && value < static_cast<int>(options.size()) ? options[static_cast<std::size_t>(value)] : std::string();
    {
        const Press press(key, r, h.held);
        auto* list = ImGui::GetWindowDrawList();
        fill(list, r, between(key, "h", theme.controlRest, theme.controlHover, h.hovered), 12);
        textIn(list, {r.x + 14, r.y, r.w - 14 - 10 - 16 - 8, r.h}, shown, medium13, theme.fg);
        const float turn = tween(id(key, "turn"), open ? 1.0f : 0.0f, 0.3f, swift);
        const Group chevron(list);
        icon(list, Icon::ChevronDown, r.r() - 18, r.cy(), 16, theme.dim);
        for (int i = chevron.first; i < list->VtxBuffer.Size; ++i) { // Half a turn.
            auto& p = list->VtxBuffer[i].pos;
            const float c = std::cos(turn * IM_PI), s = std::sin(turn * IM_PI), dx = p.x - (r.r() - 18), dy = p.y - r.cy();
            if (turn > 0) p = {r.r() - 18 + dx * c - dy * s, r.cy() + dx * s + dy * c};
        }
        if (h.focused) focusRing(r, 12);
    }
    anchorPopover(key, r);
    if (h.clicked) {
        if (open) {
            closePopover();
            return changed;
        }
        float width = 210;
        for (const auto& option : options) width = std::max(width, textWidth(option, regular13) + 24 + 24 + 16);
        const float height = std::min(288.0f, static_cast<float>(options.size()) * 36);
        if (static_cast<float>(options.size()) * 36 > 288) width += 11;
        std::vector<std::string> names(options.begin(), options.end());
        const Id scroller = id(key, "list");
        scrollTo(scroller, std::max(0.0f, static_cast<float>(value) * 36 - 126), false);
        openPopover(key, r, true, {width + 12, height + 12}, [names, key, selected = value, scroller](ImDrawList* list, const Rect& box) {
            const Rect inner = box.grow(-6);
            const Scroll scroll = beginScroll(scroller, inner);
            const float bar = static_cast<float>(names.size()) * 36 > inner.h + 1 ? 11.0f : 0.0f;
            float y = scroll.y;
            for (std::size_t i = 0; i < names.size(); ++i, y += 36) {
                const Rect row{inner.x, y, inner.w - bar, 36};
                if (row.b() < inner.y || row.y > inner.b()) continue;
                const Hit item = hit(id(key, static_cast<int>(i) + 1000), row, names[i]);
                if (item.hovered || item.focused) fill(list, row, theme.controlRest, 12);
                textIn(list, {row.x + 12, row.y, row.w - 64, 36}, names[i], regular13, theme.fg);
                if (static_cast<int>(i) == selected) icon(list, Icon::Check, row.r() - 20, row.cy(), 16, theme.a);
                if (item.clicked) {
                    results[key] = {static_cast<int>(i), {}};
                    closePopover();
                }
            }
            endScroll(scroll, y);
        });
    }
    return changed;
}

// ----- Color ---------------------------------------------------------------------------------------
Color toColor(const std::array<float, 3>& c) { return {c[0], c[1], c[2], 1}; }
std::string hexOf(Color c) {
    char out[8];
    const auto byte = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)); };
    std::snprintf(out, sizeof(out), "%02X%02X%02X", byte(c.r), byte(c.g), byte(c.b));
    return out;
}

namespace {
struct Hsv { float h = 0, s = 0, v = 0; }; // h from 0 to 1
Hsv toHsv(Color c) {
    Hsv out;
    ImGui::ColorConvertRGBtoHSV(c.r, c.g, c.b, out.h, out.s, out.v);
    return out;
}
Color toRgb(Hsv c) {
    Color out;
    ImGui::ColorConvertHSVtoRGB(c.h, c.s, c.v, out.r, out.g, out.b);
    return out;
}
struct Picker { Hsv hsv; char text[10]{}; bool typed = false; };
Picker picker;

void knob(ImDrawList* list, float x, float y, Color color) {
    shadow(list, {x - 10, y - 10, 20, 20}, 4, 6, -1, {0, 0, 0, 0.1f}, 10);
    circle(list, x, y, 10, {1, 1, 1, 1});
    circle(list, x, y, 7, color);
}

void drawPicker(Id key, ImDrawList* list, const Rect& box) {
    const auto choose = [&](Color color) {
        std::snprintf(picker.text, sizeof(picker.text), "#%s", hexOf(color).c_str());
        results[key] = {0, color};
    };
    const float x = box.x + 14, w = box.w - 28;
    auto& io = ImGui::GetIO();
    const auto portion = [](float v) { return std::clamp(v, 0.0f, 1.0f); };

    const Rect area{x, box.y + 14, w, 144};
    const Hit field = hit(id(key, "sv"), area, "Saturation and brightness", true, ImGuiButtonFlags_PressedOnClick);
    if (field.held) {
        picker.hsv.s = portion((io.MousePos.x - area.x) / area.w);
        picker.hsv.v = 1 - portion((io.MousePos.y - area.y) / area.h);
        choose(toRgb(picker.hsv));
    }
    list->AddRectFilledMultiColor(area.min(), area.max(), IM_COL32_WHITE, toRgb({picker.hsv.h, 1, 1}).u32(), toRgb({picker.hsv.h, 1, 1}).u32(), IM_COL32_WHITE);
    gradientV(list, area, {0, 0, 0, 0}, {0, 0, 0, 1});
    for (int corner = 0; corner < 4; ++corner)
        cornerOutside(list, corner == 0 || corner == 3 ? area.x : area.r() - 12, corner < 2 ? area.y : area.b() - 12, 12, corner, theme.menu);
    if (field.focused) focusRing(area, 12);
    knob(list, area.x + picker.hsv.s * area.w, area.y + (1 - picker.hsv.v) * area.h, toRgb(picker.hsv));

    const Rect hue{x, area.b() + 12, w, 16};
    const Hit band = hit(id(key, "hue"), hue, "Hue", true, ImGuiButtonFlags_PressedOnClick);
    if (band.held) {
        picker.hsv.h = portion((io.MousePos.x - hue.x) / hue.w) * 0.9997f;
        choose(toRgb(picker.hsv));
    }
    for (int i = 0; i < 6; ++i) {
        const float step = hue.w / 6;
        gradientH(list, {hue.x + step * static_cast<float>(i), hue.y, step, hue.h}, toRgb({static_cast<float>(i) / 6, 1, 1}), toRgb({static_cast<float>(i + 1) / 6, 1, 1}));
    }
    for (int corner = 0; corner < 4; ++corner)
        cornerOutside(list, corner == 0 || corner == 3 ? hue.x : hue.r() - 8, corner < 2 ? hue.y : hue.b() - 8, 8, corner, theme.menu);
    if (band.focused) focusRing(hue, 8);
    knob(list, hue.x + picker.hsv.h * hue.w, hue.cy(), toRgb({picker.hsv.h, 1, 1}));

    static constexpr std::uint32_t swatches[]{0xffffff, 0xfff4e8, 0xffc48a, 0xff7aa8, 0xc1d3ff, 0xa99bff, 0x8fd6a5, 0x1d1821};
    const float gap = (w - 20) / 7;
    for (int i = 0; i < 8; ++i) {
        const Rect dot{x + gap * static_cast<float>(i), hue.b() + 12, 20, 20};
        const Color color = rgb(swatches[i]);
        const Hit h = hit(id(id(key, "swatch"), i), dot, hexOf(color));
        const float grow = 10 * (1 + 0.1f * tween(id(id(key, "grow"), i), h.hovered ? 1.0f : 0.0f, colorFade));
        circle(list, dot.cx(), dot.cy(), grow + 1, {1, 1, 1, 0.2f});
        circle(list, dot.cx(), dot.cy(), grow, color);
        if (h.focused) focusRing(dot, 10);
        if (h.clicked) {
            picker.hsv = toHsv(color);
            choose(color);
        }
    }

    const Rect hex{x, hue.b() + 44, w, 32};
    fill(list, hex, theme.controlRest, 8);
    if (inputLine(id(key, "hex"), hex.inset(12, 0), picker.text, sizeof(picker.text), {}, {Face::Medium, 13, 19.5f, 0, true}, ImGuiInputTextFlags_CharsUppercase, Align::Center)) {
        const char* digits = picker.text[0] == '#' ? picker.text + 1 : picker.text;
        char* end = nullptr;
        const auto value = std::strtoul(digits, &end, 16);
        if (std::strlen(digits) == 6 && end == digits + 6) {
            const Color color = rgb(static_cast<std::uint32_t>(value));
            picker.hsv = toHsv(color);
            results[key] = {0, color};
        }
    }
}
} // namespace

bool colorButton(Id key, float right, float y, Color& value, std::string_view label) {
    bool changed = false;
    if (const auto result = takeResult(key)) {
        changed = !(value == result->color);
        value = result->color;
    }
    const std::string hex = hexOf(value);
    const Type numeric{Face::Regular, 13, 19.5f, 0, true};
    const float width = 8 + 20 + 10 + textWidth(hex, numeric) + 12;
    const Rect r{right - width, y, width, 36};
    const Hit h = hit(key, r, label);
    {
        const Press press(key, r, h.held);
        auto* list = ImGui::GetWindowDrawList();
        fill(list, r, between(key, "h", theme.controlRest, theme.controlHover, h.hovered), 12);
        const Rect swatch{r.x + 8, r.y + 8, 20, 20};
        fill(list, swatch, value, 6);
        ring(list, swatch.grow(1), {1, 1, 1, 0.15f}, 7);
        textIn(list, {swatch.r() + 10, r.y, r.w, r.h}, hex, numeric, theme.dim);
        if (h.focused) focusRing(r, 12);
    }
    anchorPopover(key, r);
    if (h.clicked) {
        if (popoverOpen(key)) {
            closePopover();
        } else {
            picker.hsv = toHsv(value);
            std::snprintf(picker.text, sizeof(picker.text), "#%s", hex.c_str());
            openPopover(key, r, true, {236, 14 + 144 + 12 + 16 + 12 + 20 + 12 + 32 + 14}, [key](ImDrawList* list, const Rect& box) { drawPicker(key, list, box); });
        }
    }
    return changed;
}

// ----- Shortcuts -------------------------------------------------------------------------------------
namespace {
struct ChordPart {
    std::string text;
    bool key;
};
// "Ctrl+K" is two keys. "V / Ctrl+Shift+V in Live" is two chords, with words in between.
std::vector<ChordPart> parts(std::string_view chord) {
    std::vector<ChordPart> out;
    if (const auto split = chord.find(" / "); split != std::string_view::npos) {
        out = parts(chord.substr(0, split));
        out.push_back({"or", false});
        auto second = chord.substr(split + 3);
        constexpr std::string_view where = " in Live";
        const bool live = second.ends_with(where);
        if (live) second.remove_suffix(where.size());
        for (auto& part : parts(second)) out.push_back(std::move(part));
        if (live) out.push_back({"in Live", false});
        return out;
    }
    std::size_t start = 0;
    for (std::size_t i = 0; i <= chord.size(); ++i) {
        if (i == chord.size() || (chord[i] == '+' && i > start)) {
            auto part = chord.substr(start, i - start);
            while (!part.empty() && part.front() == ' ') part.remove_prefix(1);
            while (!part.empty() && part.back() == ' ') part.remove_suffix(1);
            if (!part.empty()) out.push_back({std::string(part), true});
            start = i + 1;
        }
    }
    return out;
}
float partWidth(const ChordPart& part) { return textWidth(part.text, part.key ? medium12 : regular12) + (part.key ? 12.0f : 4.0f); }
} // namespace

float keysWidth(std::string_view chord) {
    float width = -4;
    for (const auto& part : parts(chord)) width += partWidth(part) + 4;
    return std::max(width, 0.0f);
}
void keys(ImDrawList* list, float x, float cy, std::string_view chord, Color ink) {
    if (ink.r < 0) ink = theme.fg;
    for (const auto& part : parts(chord)) {
        const Rect chip{x, cy - 10, partWidth(part), 20};
        if (part.key) fill(list, chip, theme.controlHover, 6);
        textIn(list, chip, part.text, part.key ? medium12 : regular12, part.key ? ink : theme.dim, Align::Center);
        x = chip.r() + 4;
    }
}

float shortcutWidth(std::string_view chord, bool recording) {
    const float content = recording ? textWidth("Press keys", medium13) : chord.empty() ? textWidth("Set shortcut", regular13) : keysWidth(chord);
    return std::max(108.0f, content + 20);
}

bool shortcutButton(Id key, float right, float y, std::string_view chord, bool recording, bool clearable, bool* cleared, std::string_view label) {
    const float width = shortcutWidth(chord, recording);
    const Rect r{right - width, y, width, 36};
    if (clearable && !recording && cleared && iconButton(id(key, "clear"), r.x - 4 - 28, y + 4, Icon::X, "Clear", {.size = 28, .glyph = 14, .tip = 1})) *cleared = true;
    const Hit h = hit(key, r, label);
    const Press press(key, r, h.held);
    auto* list = ImGui::GetWindowDrawList();
    if (recording) {
        const float t = still ? 0.0f : std::fmod(static_cast<float>(now()), 1.5f) / 1.5f;
        const float out = 1 - (1 - t) * (1 - t);
        if (t > 0) outline(list, r, theme.a.fade(0.55f * (1 - out)), 12, 16 * out, 0);
        fill(list, r, theme.a, 12);
        textIn(list, r, "Press keys", medium13, theme.onA, Align::Center);
    } else {
        fill(list, r, between(key, "h", theme.controlRest, theme.controlHover, h.hovered), 12);
        if (chord.empty()) textIn(list, r, "Set shortcut", regular13, theme.dim, Align::Center);
        else keys(list, r.x + (r.w - keysWidth(chord)) * 0.5f, r.cy(), chord);
    }
    if (h.focused) focusRing(r, 12);
    return h.clicked;
}

// ----- Fields ----------------------------------------------------------------------------------------
bool searchField(Id key, const Rect& r, char* buffer, std::size_t size, std::string_view placeholder, bool focus) {
    auto* list = ImGui::GetWindowDrawList();
    const Id field = id(key, "active");
    static std::unordered_map<Id, bool> active;
    fill(list, r, active[field] ? theme.controlHover : theme.controlRest, 12);
    icon(list, Icon::Search, r.x + 22, r.cy(), 16, theme.dim);
    const float end = buffer[0] ? 40.0f : 14.0f;
    bool changed = inputLine(key, {r.x + 40, r.y, r.w - 40 - end, r.h}, buffer, size, placeholder, regular13, 0, Align::Left, focus);
    active[field] = ImGui::IsItemActive();
    if (active[field]) outline(list, r, theme.a, 12, 2, 0);
    if (buffer[0]) {
        const Rect clear{r.r() - 30, r.cy() - 8, 16, 16};
        const Hit h = hit(id(key, "clear"), clear, "Clear search");
        icon(list, Icon::X, clear.cx(), clear.cy(), 16, between(key, "ch", theme.dim, theme.fg, h.hovered));
        if (h.clicked) {
            buffer[0] = 0;
            changed = true;
        }
    }
    return changed;
}

bool textField(Id key, const Rect& r, char* buffer, std::size_t size, std::string_view placeholder, ImGuiInputTextFlags flags, bool focus) {
    auto* list = ImGui::GetWindowDrawList();
    fill(list, r, theme.controlRest, 12);
    const bool changed = inputLine(key, r.inset(14, 0), buffer, size, placeholder, regular13, flags, Align::Left, focus);
    if (ImGui::IsItemActive()) outline(list, r, theme.a, 12, 2, 2);
    return changed;
}

void codeBoxes(ImDrawList* list, float x, float y, std::string_view code) {
    for (std::size_t i = 0; i < code.size(); ++i) {
        if (i && i * 2 == code.size()) x += 14;
        fill(list, {x, y, 39, 56}, theme.controlRest, 12);
        textIn(list, {x, y, 39, 56}, code.substr(i, 1), {Face::Medium, 20, 28, 0, true}, theme.fg, Align::Center);
        x += 45;
    }
}
void warning(ImDrawList* list, const Rect& r, std::string_view value) {
    fill(list, r, warn.fade(0.12f), 12);
    paragraph(list, r.x + 12, r.y + 10, r.w - 24, value, regular12, warnText);
}

// ----- Fold ------------------------------------------------------------------------------------------
namespace { std::unordered_map<Id, float> foldHeights; }

Fold beginFold(Id key, float y, bool open, float width, float x) {
    const float amount = tween(id(key, "fold"), open ? 1.0f : 0.0f, 0.35f);
    auto* list = ImGui::GetWindowDrawList();
    if (amount <= 0) return {key, y};
    const auto it = foldHeights.find(key);
    if (amount < 1 && it != foldHeights.end()) ImGui::PushClipRect({x, y}, {x + width, y + it->second * amount}, true);
    else ImGui::PushClipRect({x, y - 200}, {x + width, y + 100000}, true);
    return {key, y, true, Group(list, amount < 1), amount};
}

float endFold(const Fold& fold, float contentEnd) {
    if (!fold.visible) return fold.y;
    ImGui::PopClipRect();
    const float height = contentEnd - fold.y;
    foldHeights[fold.id] = height;
    fold.group->end(1, {}, {}, fold.amount);
    return fold.y + height * fold.amount;
}

// ----- Popovers --------------------------------------------------------------------------------------
namespace {
struct Popover {
    Id owner = 0;
    Rect anchor;
    bool alignEnd = false;
    ImVec2 size;
    PopoverBody body;
    bool open = false;
    int openedAt = 0;
};
std::vector<Popover> popovers; // At most one is open. Others are on their way out.
} // namespace

void openPopover(Id owner, const Rect& anchor, bool alignEnd, ImVec2 size, PopoverBody body) {
    closePopover();
    std::erase_if(popovers, [&](const Popover& p) { return p.owner == owner; });
    resetMotion(id(owner, "pop"));
    popovers.push_back({owner, anchor, alignEnd, size, std::move(body), true, ImGui::GetFrameCount()});
}
bool popoverOpen(Id owner) { return std::ranges::any_of(popovers, [&](const Popover& p) { return p.owner == owner && p.open; }); }
bool anyPopover() { return std::ranges::any_of(popovers, &Popover::open); }
Id closePopover() {
    Id last = 0;
    for (auto& p : popovers) if (std::exchange(p.open, false)) last = p.owner;
    return last;
}
void anchorPopover(Id owner, const Rect& anchor) { for (auto& p : popovers) if (p.owner == owner) p.anchor = anchor; }

void drawPopovers() {
    const auto [width, height] = screen();
    for (std::size_t i = 0; i < popovers.size(); ++i) {
        Popover p = popovers[i]; // The body may open or close popovers.
        const Id motion = id(p.owner, "pop");
        const float t = p.open ? spring(motion, 1, 420, 34, 0) : 1.0f;
        const float gone = p.open ? 0.0f : tween(id(motion, "out"), 1, 0.12f, {0, 0, 0.58f, 1}, 0);
        if (gone >= 1) {
            popovers.erase(popovers.begin() + static_cast<std::ptrdiff_t>(i--));
            continue;
        }
        const Rect& a = p.anchor;
        const bool up = a.b() + 8 + p.size.y > height - 12 && a.y - 8 - p.size.y > 12;
        const Rect box{std::clamp(p.alignEnd ? a.r() - p.size.x : a.x, 16.0f, std::max(16.0f, width - p.size.x - 16)),
                       std::max(12.0f, std::min(up ? a.y - 8 - p.size.y : a.b() + 8, height - p.size.y - 12)), p.size.x, p.size.y};
        char name[32];
        std::snprintf(name, sizeof(name), "##popover%08X", p.owner);
        auto* list = beginLayer(name, box, p.open);
        const bool first = p.openedAt == ImGui::GetFrameCount() || ImGui::IsWindowAppearing();
        if (first) ImGui::SetWindowFocus();
        const Group group(list, true);
        shadow(list, box, 20, 50, -12, {0, 0, 0, 0.7f}, 18);
        fill(list, box, theme.menu, 18);
        ring(list, box, theme.line, 18);
        p.body(list, box);
        group.end((0.94f + 0.06f * t) * (1 - 0.04f * gone), {p.alignEnd ? box.r() : box.x, up ? box.b() : box.y},
                  {0, -6 * (1 - t) - 4 * gone}, std::clamp(t, 0.0f, 1.0f) * (1 - gone));
        endLayer();
        if (p.open && !first && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !box.contains(ImGui::GetIO().MousePos) &&
            !a.contains(ImGui::GetIO().MousePos))
            for (auto& other : popovers) if (other.owner == p.owner) other.open = false;
    }
}

// ----- Menus -----------------------------------------------------------------------------------------
void tintFill(ImDrawList* list, const Rect& r, int character, float radius) {
    struct Tint { std::uint32_t top, middle, bottom; float at; };
    static constexpr std::array<Tint, 5> tints{{{0xcfd2ff, 0xffdce8, 0xff9fc0, 0.6f}, {0x1d2350, 0x6f86e8, 0x6f86e8, 1}, {0xfff0b8, 0xff8a5c, 0xff8a5c, 1},
                                                {0xd7f5e0, 0x5fb98a, 0x5fb98a, 1}, {0xe8dcff, 0x8f74f0, 0x8f74f0, 1}}};
    const Tint& tint = tints[static_cast<std::size_t>(std::max(character, 0)) % tints.size()];
    image(list, gradientTexture({rgb(tint.top), rgb(tint.middle), rgb(tint.bottom)}, tint.at), r, {0, 0}, {1, 1}, radius);
}

void initial(ImDrawList* list, const Rect& r, std::string_view name) {
    std::size_t length = name.empty() ? 0 : 1; // One letter can be several bytes.
    while (length < name.size() && (static_cast<unsigned char>(name[length]) & 0xC0) == 0x80) ++length;
    textIn(list, r, name.substr(0, length), {Face::SemiBold, r.h * 0.45f, r.h * 0.6f}, rgb(0x2a1a22), Align::Center);
}

void portrait(ImDrawList* list, float x, float y, float size, std::string_view name, int character, const std::filesystem::path& picture) {
    const Rect r{x, y, size, size};
    tintFill(list, r, character, size * 0.5f);
    if (const auto texture = pictureTexture(picture, size)) image(list, texture, r, {0, 0}, {1, 1}, size * 0.5f);
    else initial(list, r, name);
}

void openMenu(Id owner, const Rect& anchor, float width, std::vector<MenuItem> items, bool alignEnd) {
    float height = 12;
    for (const auto& item : items) height += item.label.empty() ? 13.0f : 36.0f;
    openPopover(owner, anchor, alignEnd, {width + 12, height}, [items = std::move(items), owner](ImDrawList* list, const Rect& box) {
        float y = box.y + 6;
        for (std::size_t i = 0; i < items.size(); ++i) {
            const auto& item = items[i];
            if (item.label.empty()) {
                fill(list, {box.x + 18, y + 6, box.w - 36, 1}, theme.line);
                y += 13;
                continue;
            }
            const Rect row{box.x + 6, y, box.w - 12, 36};
            y += 36;
            const Hit h = hit(id(owner, static_cast<int>(i)), row, item.label, !item.disabled);
            const Dimmed dimmed(item.disabled);
            if (h.hovered || h.focused) fill(list, row, theme.controlRest, 12);
            float x = row.x + 12, right = row.r() - 12;
            if (item.portrait) {
                portrait(list, x, row.cy() - 12, 24, item.label, item.portrait - 1, item.picture);
                x += 34;
            } else if (item.icon != Icon::None) {
                icon(list, item.icon, x + 8, row.cy(), 16, item.danger ? dangerText : theme.dim);
                x += 26;
            }
            if (!item.hint.empty()) {
                const float w = textWidth(item.hint, regular12);
                textIn(list, {right - w, row.y, w + 1, 36}, item.hint, regular12, theme.dim);
                right -= w + 10;
            }
            if (item.checked == 1) {
                icon(list, Icon::Check, right - 8, row.cy(), 16, theme.a);
                right -= 26;
            }
            textIn(list, {x, row.y, right - x, 36}, item.label, regular13, item.danger ? dangerText : theme.fg);
            if (h.clicked) {
                closePopover();
                if (item.run) item.run();
            }
        }
    });
}

} // namespace ui
