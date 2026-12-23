// Rows, group cards and panels: how the views lay their controls out.

#include "app.hpp"

#include "render_settings_fields.hpp"

#include <imgui_internal.h>

#include <unordered_map>

namespace studio {

using namespace ui;

namespace {
constexpr Type help12{Face::Regular, 12, 19.5f};
std::unordered_map<Id, bool> openGroups;

// Marks a setting that search just opened, and asks its column to scroll to it.
void spotlight(Column& c, const RowText& text, float height) {
    const std::string_view key = text.key.empty() ? text.label : text.key;
    const bool lit = !app.spotlight.empty() && app.spotlight == key && now() - app.spotlightAt < 1.6;
    const float t = tween(id(c.key(key), "lit"), lit ? 1.0f : 0.0f, 0.5f, swift);
    if (t > 0) fill(c.list, {c.x - 8, c.y, c.w + 16, height}, theme.aSoft.fade(t), 12);
    if (lit && !app.spotlightSeen) {
        app.spotlightSeen = true;
        app.scrollTo = c.y + height * 0.5f;
    }
}
} // namespace

Backing::Backing(ImDrawList* list, float x, float y, float w, Color color, float radius)
    : list_(list), first_(list->VtxBuffer.Size), top_(y) {
    fill(list, {x, y, w, 1000}, color, radius);
    last_ = list->VtxBuffer.Size;
}
void Backing::finish(float bottom) {
    const float move = bottom - top_ - 1000;
    for (int i = first_; i < last_; ++i)
        if (auto& at = list_->VtxBuffer[i].pos; at.y > top_ + 500) at.y += move;
}

// ----- Cards -------------------------------------------------------------------------------------
Card beginCard(Column& c, std::string_view name, bool startsOpen, bool* toggled, bool* changed) {
    const Id key = c.key(name);
    auto [open, fresh] = openGroups.try_emplace(key, startsOpen);
    if (!app.spotlight.empty() && !app.spotlightSeen && app.spotlightGroup == name) open->second = true;
    const bool on = !toggled || *toggled;
    Card g{{c.list, c.x + 16, c.y + 48, c.w - 32, true, key}};
    g.back.emplace(c.list, c.x, c.y, c.w, theme.panel, 20.0f);

    const Rect head{c.x, c.y, c.w - (toggled ? 64.0f : 0.0f), 48};
    const Hit h = hit(id(key, "head"), head, name, on);
    if (h.clicked) open->second = !open->second;
    const float titleWidth = textWidth(name, medium13);
    textIn(c.list, {c.x + 16, c.y, c.w, 48}, name, medium13, theme.fg);
    const float turn = tween(id(key, "turn"), open->second && on ? 1.0f : 0.0f, 0.3f, swift);
    const float cx = c.x + 16 + titleWidth + 8 + 8, cy = c.y + 24;
    const int from = c.list->VtxBuffer.Size;
    icon(c.list, Icon::ChevronDown, cx, cy, 16, theme.dim);
    if (turn < 1) {
        const float angle = -IM_PI * 0.5f * (1 - turn), s = std::sin(angle), k = std::cos(angle);
        for (int i = from; i < c.list->VtxBuffer.Size; ++i) {
            auto& p = c.list->VtxBuffer[i].pos;
            const ImVec2 d{p.x - cx, p.y - cy};
            p = {cx + d.x * k - d.y * s, cy + d.x * s + d.y * k};
        }
    }
    if (h.focused) focusRing(head.inset(4, 6), 10);
    if (toggled && toggle(id(key, "switch"), c.x + c.w - 12 - switchWidth, c.y + 12, *toggled, name)) {
        if (*toggled) open->second = true;
        if (changed) *changed = true;
    }
    g.fold = beginFold(key, c.y + 48, open->second && (!toggled || *toggled), c.w, c.x);
    g.visible = g.fold.visible;
    return g;
}

void endCard(Column& c, Card& g) {
    const float bottom = g.visible ? endFold(g.fold, g.inner.y + 12) : c.y + 48;
    g.back->finish(bottom);
    c.y = bottom + 12;
}

// ----- Rows --------------------------------------------------------------------------------------
Rect rowBox(Column& c, const RowText& text, float control, float height) {
    const float pad = c.compact ? 8.0f : 10.0f;
    const float labelWidth = c.w - control - (control > 0 ? 24 : 0);
    const float label = paragraph(nullptr, 0, 0, labelWidth, text.label, regular13, theme.fg);
    const float help = text.help.empty() ? 0 : 2 + paragraph(nullptr, 0, 0, labelWidth, text.help, help12, theme.dim);
    const float inner = std::max({c.compact ? 0.0f : 36.0f, label + help, height});
    spotlight(c, text, inner + pad * 2);
    const float y = c.y + pad + (inner - label - help) * 0.5f;
    paragraph(c.list, c.x, y, labelWidth, text.label, regular13, theme.fg);
    if (help > 0) paragraph(c.list, c.x, y + label + 2, labelWidth, text.help, help12, theme.dim);
    const Rect box{c.x + c.w - control, c.y + pad, control, inner};
    c.y += inner + pad * 2;
    return box;
}

namespace {
template<class Number>
bool sliderRow(Column& c, const RowText& text, Number& value, Number min, Number max, const SliderOptions& options) {
    const Id key = c.key(text.key.empty() ? text.label : text.key);
    if (c.compact) {
        spotlight(c, text, 44);
        const bool changed = slider(key, {c.x, c.y + 4, c.w, 36}, text.label, value, min, max, options);
        c.y += 44;
        return changed;
    }
    const Rect box = rowBox(c, text, 240, 36);
    return slider(key, box.middle(36), text.label, value, min, max, options);
}
} // namespace
bool rowSlider(Column& c, const RowText& text, float& value, float min, float max, const SliderOptions& options) {
    return sliderRow(c, text, value, min, max, options);
}
bool rowSlider(Column& c, const RowText& text, int& value, int min, int max, const SliderOptions& options) {
    return sliderRow(c, text, value, min, max, options);
}

bool rowToggle(Column& c, const RowText& text, bool& value, std::string_view caution, bool enabled) {
    const Id key = c.key(text.key.empty() ? text.label : text.key);
    const Rect box = rowBox(c, text, switchWidth, switchHeight);
    if (!enabled) ImGui::BeginDisabled();
    const bool changed = toggle(key, box.x, box.cy() - switchHeight * 0.5f, value, text.label);
    if (!enabled) ImGui::EndDisabled();
    if (!caution.empty()) {
        const float pad = c.compact ? 8.0f : 10.0f;
        const Fold fold = beginFold(id(key, "warning"), c.y - pad, value, c.w, c.x);
        if (fold.visible) {
            Column inner = c;
            inner.y = c.y - pad + 10;
            rowWarning(inner, caution);
            c.y = endFold(fold, inner.y) + pad;
        }
    }
    return changed;
}

void rowWarning(Column& c, std::string_view text) {
    const float height = paragraph(nullptr, 0, 0, c.w - 24 - 26, text, help12, warnText);
    fill(c.list, {c.x, c.y, c.w, height + 20}, warn.fade(0.12f), 12);
    icon(c.list, Icon::TriangleAlert, c.x + 20, c.y + 10 + 1 + 8, 16, warnText);
    paragraph(c.list, c.x + 38, c.y + 10, c.w - 50, text, help12, warnText);
    c.y += height + 20;
}

bool rowSegments(Column& c, const RowText& text, Names names, int& value) {
    const Id key = c.key(text.key.empty() ? text.label : text.key);
    if (!c.compact) {
        const float width = segmentsWidth(names);
        const Rect box = rowBox(c, text, width, 36);
        return segments(key, box.middle(36), names, value, false, text.label);
    }
    const float help = text.help.empty() ? 0 : 8 + paragraph(nullptr, 0, 0, c.w, text.help, help12, theme.dim);
    spotlight(c, text, 16 + 19.5f + 8 + 36 + help);
    ui::text(c.list, c.x, c.y + 8, text.label, regular13, theme.fg);
    const bool changed = segments(key, {c.x, c.y + 35.5f, c.w, 36}, names, value, true, text.label);
    if (help > 0) paragraph(c.list, c.x, c.y + 79.5f, c.w, text.help, help12, theme.dim);
    c.y += 79.5f + help;
    return changed;
}

bool rowSelect(Column& c, const RowText& text, Names names, int& value, bool enabled) {
    float width = 208;
    if (c.compact) {
        width = 60;
        for (const auto& name : names) width = std::max(width, textWidth(name, regular13) + 14 + 8 + 16 + 12);
        width = std::min(std::ceil(width), 190.0f);
    }
    const Id key = c.key(text.key.empty() ? text.label : text.key);
    const Rect box = rowBox(c, text, width, 36);
    if (!enabled) ImGui::BeginDisabled();
    const bool changed = select(key, box.middle(36), names, value, text.label);
    if (!enabled) ImGui::EndDisabled();
    return changed;
}

bool rowColor(Column& c, const RowText& text, std::array<float, 3>& gamma) {
    const Rect box = rowBox(c, text, 110, 36);
    Color value = toColor(gamma);
    if (!colorButton(c.key(text.key.empty() ? text.label : text.key), box.r(), box.cy() - 18, value, text.label)) return false;
    gamma = {value.r, value.g, value.b};
    return true;
}

Color linearColor(const float* rgb) {
    const auto shown = [](float v) { return std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / 2.2f); };
    return {shown(rgb[0]), shown(rgb[1]), shown(rgb[2]), 1};
}
bool rowLinearColor(Column& c, const RowText& text, float* rgb) {
    const Color shown = linearColor(rgb);
    std::array<float, 3> gamma{shown.r, shown.g, shown.b};
    if (!rowColor(c, text, gamma)) return false;
    for (std::size_t i = 0; i < 3; ++i) rgb[i] = std::pow(gamma[i], 2.2f);
    return true;
}

bool rowButton(Column& c, const RowText& text, std::string_view label, Tone tone, bool enabled) {
    const float width = buttonWidth(label);
    const Rect box = rowBox(c, text, width, 36);
    return button(c.key(text.key.empty() ? text.label : text.key), box.middle(36), label, tone, Icon::None, enabled);
}

void rowValue(Column& c, const RowText& text, std::string_view value, Color color) {
    if (color.r < 0) color = theme.dim;
    const float width = std::min(std::ceil(textWidth(value, regular13)) + 1, c.w * 0.62f);
    const Rect box = rowBox(c, text, width, 19.5f);
    const float height = paragraph(nullptr, 0, 0, width, value, regular13, color);
    if (height < 20) textIn(c.list, box, value, regular13, color, Align::Right);
    else textIn(c.list, box, value, regular13, color, Align::Left);
}

void rowNote(Column& c, std::string_view text, Color color) {
    if (color.r < 0) color = theme.dim;
    c.y += c.compact ? 8.0f : 12.0f;
    c.y += paragraph(c.list, c.x, c.y, c.w, text, help12, color);
    c.y += c.compact ? 8.0f : 12.0f;
}

bool rowField(Column& c, const RowText& text, char* buffer, std::size_t size, std::string_view placeholder, ImGuiInputTextFlags flags) {
    const Id key = c.key(text.key.empty() ? text.label : text.key);
    if (!c.compact) {
        const Rect box = rowBox(c, text, 240, 36);
        return textField(key, box.middle(36), buffer, size, placeholder, flags);
    }
    const float help = text.help.empty() ? 0 : 8 + paragraph(nullptr, 0, 0, c.w, text.help, help12, theme.dim);
    ui::text(c.list, c.x, c.y + 8, text.label, regular13, theme.fg);
    const bool changed = textField(key, {c.x, c.y + 35.5f, c.w, 36}, buffer, size, placeholder, flags);
    if (help > 0) paragraph(c.list, c.x, c.y + 79.5f, c.w, text.help, help12, theme.dim);
    c.y += 79.5f + help;
    return changed;
}

bool rowBall(Column& c, std::string_view name, glm::vec3& direction, Color light, const glm::vec3& standard) {
    const Id key = c.key(name);
    const Rect ball{c.x, c.y + 8, 96, 96};
    const float length = std::max(glm::length(direction), 1e-4f);
    const glm::vec3 unit = direction / length;
    const Hit h = hit(key, ball, name);
    bool changed = false;
    if (h.held) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        float dx = (mouse.x - ball.cx()) / 48, dy = (ball.cy() - mouse.y) / 48;
        const float reach = std::max(1.0f, std::sqrt(dx * dx + dy * dy) / 0.97f);
        dx /= reach;
        dy /= reach;
        // A light from behind her stays behind her.
        const float z = std::sqrt(std::max(0.02f, 1 - dx * dx - dy * dy));
        direction = glm::vec3(dx, dy, unit.z < 0 ? -z : z) * length;
        changed = true;
    }
    const float lx = ball.x + (unit.x + 1) * 48, ly = ball.y + (1 - unit.y) * 48;
    // A lit ball: rings of color around the light, clipped to the circle by drawing them on its own fan.
    const Color mid = mixOklab(light, rgb(0x3a2a44), 0.45f), dark = rgb(0x17121b);
    const float far = std::sqrt(std::pow(std::max(lx - ball.x, ball.r() - lx), 2.0f) + std::pow(std::max(ly - ball.y, ball.b() - ly), 2.0f));
    constexpr int around = 72, rings = 40;
    auto* list = c.list;
    const auto shade = [&](float x, float y) {
        const float t = std::sqrt((x - lx) * (x - lx) + (y - ly) * (y - ly)) / far;
        if (t < 0.38f) return ui::lerp(light, mid, t / 0.38f);
        return ui::lerp(mid, dark, std::min((t - 0.38f) / 0.44f, 1.0f));
    };
    const float soft = 0.5f / scale();
    list->PrimReserve(around * rings * 6, (around + 1) * (rings + 1));
    const auto base = list->_VtxCurrentIdx;
    for (int i = 0; i <= rings; ++i) {
        const float radius = i == rings ? 48 + soft : (48 - soft) * static_cast<float>(i) / (rings - 1);
        for (int k = 0; k <= around; ++k) {
            const float angle = static_cast<float>(k) / around * 2 * IM_PI;
            const ImVec2 at{ball.cx() + std::cos(angle) * radius, ball.cy() + std::sin(angle) * radius};
            list->PrimWriteVtx(at, list->_Data->TexUvWhitePixel, shade(at.x, at.y).fade(i == rings ? 0.0f : 1.0f).u32());
        }
    }
    for (int i = 0; i < rings; ++i)
        for (int k = 0; k < around; ++k) {
            const auto a = base + static_cast<unsigned>(i * (around + 1) + k), b = a + around + 1;
            for (const unsigned v : {a, a + 1, b + 1, a, b + 1, b}) list->PrimWriteIdx(static_cast<ImDrawIdx>(v));
        }
    shadow(list, {lx - 10, ly - 10, 20, 20}, 6, 12, -2, {0, 0, 0, 0.25f}, 10);
    circle(list, lx, ly, 10, theme.a);
    circle(list, lx, ly, 7, {1, 1, 1, 1});
    if (h.focused) focusRing(ball, 48);

    const float x = ball.r() + 16;
    const float middle = ball.cy() - (19.5f + 2 + 19.5f + 8 + 32) * 0.5f;
    ui::text(list, x, middle, name, regular13, theme.fg);
    ui::text(list, x, middle + 21.5f, "Drag the light around her.", help12, theme.dim);
    if (button(id(key, "reset"), {x, middle + 49, buttonWidth("Reset", true, 12) - 2, 32}, "Reset", Tone::Quiet, Icon::RotateCcw)) {
        direction = standard;
        changed = true;
    }
    c.y += 112;
    return changed;
}

void endColumn(const Scroll& s, float contentEnd) {
    if (app.scrollTo) {
        ui::scrollTo(s.id, std::max(0.0f, *app.scrollTo - s.y - s.box.h * 0.5f));
        app.scrollTo.reset();
    }
    endScroll(s, contentEnd, 28, theme.surface);
}

Swap::Swap(ImDrawList* list, Id key, int value) : group_(list, true) {
    static std::unordered_map<Id, int> values;
    const auto [last, fresh] = values.try_emplace(key, value);
    if (!fresh && std::exchange(last->second, value) != value) resetMotion(id(key, "in"));
    amount_ = tween(id(key, "in"), 1, 0.3f, {}, 0);
}
Swap::~Swap() { group_.end(1, {}, {0, 12 * (1 - amount_)}, amount_); }

// ----- Panels ------------------------------------------------------------------------------------
Panel beginPanel(const char* name, bool open, bool right, float width) {
    Panel p;
    p.right = right;
    p.shown = presence(ui::id(0u, name), open);
    if (!p.shown.draw) return p;
    p.draw = true;
    const auto [w, h] = screen();
    p.box = {right ? w - 24 - width : 24, 76, width, h - 100};
    p.list = beginLayer(name, p.box, !p.shown.leaving);
    p.motion.emplace(p.list, true);
    ui::panel(p.list, p.box);
    ImGui::PushClipRect({p.box.x + 1, p.box.y}, {p.box.r() - 1, p.box.b()}, true);
    return p;
}
void endPanel(Panel& p) {
    if (!p.draw) return;
    ImGui::PopClipRect();
    const float away = (p.right ? 48.0f : -48.0f) * (1 - p.shown.amount);
    moveClips(p.list, 1, {}, {away, 0});
    p.motion->end(1, {}, {away, 0}, std::clamp(p.shown.amount, 0.0f, 1.0f));
    endLayer();
}
Rect panelTitle(const Panel& p, std::string_view title) {
    const Rect row{p.box.x + 24, p.box.y, p.box.w - 40, 64};
    textIn(p.list, {row.x, row.y, row.w, 64}, title, {Face::Medium, 17, 25.5f, -0.025f}, theme.fg);
    return row;
}

} // namespace studio
