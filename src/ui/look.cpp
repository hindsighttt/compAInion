// Look: presets, and every rendering setting. The settings come from the same visitor their file is saved with,
// so names, ranges and defaults are the app's own.

#include "app.hpp"

#include "render_settings_fields.hpp"

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <map>

namespace studio {

using namespace ui;
using waifu::RenderSettings;

namespace {

int tab = 0;

struct Place { int tab = -1; const char* group = ""; const char* prefix = ""; };
// Which card a setting is on. Tab 3 is the Motion workspace.
Place placeOf(std::string_view key) {
    static constexpr struct { const char* starts; Place place; } places[]{
        {"lighting.toon_", {0, "Toon shading", "toon_"}}, {"lighting.toon", {0, "Toon shading"}}, {"lighting.tone", {0, "Exposure & background"}},
        {"lighting.key", {0, "Key light", "key_"}}, {"lighting.fill", {0, "Fill light", "fill_"}}, {"lighting.ambient", {0, "Ambient", "ambient_"}},
        {"lighting.enabled", {-1}}, {"lighting.", {0, "Exposure & background"}},
        {"style.palette", {1, "Palette", "palette_"}}, {"style.toon_specular", {1, "Highlights", "toon_"}}, {"style.outline", {1, "Outline", "outline_"}},
        {"style.rim", {1, "Rim light", "rim_"}}, {"style.", {1, "Shading"}},
        {"ao.", {2, "Ambient occlusion"}}, {"shadows.", {2, "Shadows"}}, {"aa.", {2, "Anti-aliasing"}}, {"floor.", {2, "Floor & contact shadow"}},
        {"display.", {2, "Display"}}, {"hair.", {3, "Hair motion"}}, {"cloth.", {3, "Cloth & hair physics"}}};
    for (const auto& [starts, place] : places)
        if (key.starts_with(starts)) return place;
    return {};
}
constexpr std::array groupOrder{"Toon shading", "Key light", "Fill light", "Ambient", "Exposure & background", "Shading", "Palette", "Highlights",
                                "Outline", "Rim light", "Ambient occlusion", "Shadows", "Anti-aliasing", "Floor & contact shadow", "Display",
                                "Hair motion", "Cloth & hair physics"};
// The switches in the cards' titles.
constexpr std::array switches{"lighting.toon", "style.outline", "style.rim", "ao.enabled", "shadows.enabled", "floor.enabled", "hair.enabled", "cloth.enabled"};
// These come first on their card. Colors come last.
constexpr std::array first{"lighting.key_direction", "lighting.fill_direction", "ao.strength", "ao.radius", "ao.power", "ao.samples", "ao.blur_radius",
                           "shadows.strength", "shadows.filter_radius", "shadows.filter_spacing", "shadows.resolution", "floor.contact_strength", "floor.radius"};

std::string labelOf(std::string_view key, const Place& place) {
    std::string_view name = key.substr(key.find('.') + 1);
    if (name.starts_with(place.prefix)) name.remove_prefix(std::string_view(place.prefix).size());
    if (name == "max_bend_degrees") return "Max bend";
    if (name.ends_with("_max_bend_degrees")) name.remove_suffix(8);
    if (name == "preview_degrees") return "Preview sway";
    if (name == "frequency_hz") return "Frequency";
    if (name == "damping_ratio") return "Damping";
    if (name == "vsync") return "VSync";
    std::string out(name);
    std::ranges::replace(out, '_', ' ');
    out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
    if (name.starts_with("msaa") || name.starts_with("fxaa"))
        for (std::size_t i = 0; i < 4; ++i) out[i] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[i])));
    return out;
}

struct Field {
    std::string key, label;
    std::string_view group;
    int tab = 0, order = 0;
    bool* flag = nullptr;
    std::function<void(Column&, const RowText&)> draw;
};

const RenderSettings& defaults() {
    static const RenderSettings value;
    return value;
}
double defaultOf(std::string_view key) {
    static const std::map<std::string, double, std::less<>> values = [] {
        std::map<std::string, double, std::less<>> out;
        auto settings = defaults();
        waifu::visitRenderSettings(settings, [](const char*) {}, [&](const char* k, auto& value, auto, auto) { out[k] = static_cast<double>(value); },
                                   [](const char*, bool&) {}, [](const char*, glm::vec3&, bool = false) {}, [](const char*, int&, const auto&) {});
        return out;
    }();
    const auto found = values.find(key);
    return found == values.end() ? 0 : found->second;
}

std::vector<Field> fieldsOf(RenderSettings& settings, int wanted) {
    std::vector<Field> out;
    const auto add = [&](const char* key, int rank, bool* flag, std::function<void(Column&, const RowText&)> draw) {
        const Place place = placeOf(key);
        if (place.tab < 0 || (wanted >= 0 && place.tab != wanted)) return;
        const auto early = std::ranges::find(first, std::string_view(key), [](const char* k) { return std::string_view(k); });
        const int order = early != first.end() ? static_cast<int>(early - first.begin()) : 100 * rank + static_cast<int>(out.size());
        out.push_back({key, labelOf(key, place), place.group, place.tab, order, flag, std::move(draw)});
    };
    waifu::visitRenderSettings(settings, [](const char*) {},
        [&](const char* key, auto& value, auto minimum, auto maximum) {
            add(key, 1, nullptr, [&value, minimum, maximum, key](Column& c, const RowText& text) {
                if constexpr (std::is_same_v<std::remove_reference_t<decltype(value)>, int>) {
                    rowSlider(c, text, value, minimum, maximum, {.reset = defaultOf(key)});
                } else {
                    const std::string_view k(key);
                    const char* format = maximum <= 0.1f ? "%.5f" : "%.3f";
                    if (k.find("degrees") != std::string_view::npos) format = "%.1f°";
                    else if (k == "lighting.exposure") format = "%+.2f EV";
                    else if (k == "hair.frequency_hz") format = "%.2f Hz";
                    rowSlider(c, text, value, minimum, maximum, {.format = format, .reset = defaultOf(key)});
                }
            });
        },
        [&](const char* key, bool& value) { add(key, 1, &value, [&value](Column& c, const RowText& text) { rowToggle(c, text, value); }); },
        [&](const char* key, glm::vec3& value, bool direction = false) {
            if (direction) {
                const bool isKey = std::string_view(key) == "lighting.key_direction";
                add(key, 0, nullptr, [&, isKey](Column& c, const RowText& text) {
                    const auto& light = isKey ? settings.lighting.key : settings.lighting.fill;
                    rowBall(c, text.label, isKey ? settings.lighting.key.direction : settings.lighting.fill.direction, linearColor(glm::value_ptr(light.color)),
                            isKey ? defaults().lighting.key.direction : defaults().lighting.fill.direction);
                });
            } else {
                add(key, 2, nullptr, [&value](Column& c, const RowText& text) { rowLinearColor(c, text, glm::value_ptr(value)); });
            }
        },
        [&](const char* key, int& value, const auto& values) {
            add(key, 1, nullptr, [&value, values, key](Column& c, const RowText& text) {
                std::vector<std::string> names;
                int index = 0;
                const bool samples = std::string_view(key) == "aa.msaa";
                for (std::size_t i = 0; i < values.size(); ++i) {
                    if (values[i] == value) index = static_cast<int>(i);
                    names.push_back(values[i] == 0 ? "Off" : std::to_string(values[i]) + (samples ? "x" : ""));
                }
                if (samples ? rowSegments(c, text, names, index) : rowSelect(c, text, names, index)) value = values[static_cast<std::size_t>(index)];
            });
        });
    std::ranges::stable_sort(out, {}, [](const Field& f) {
        return static_cast<int>(std::ranges::find(groupOrder, f.group, [](const char* g) { return std::string_view(g); }) - groupOrder.begin()) * 10000 + f.order;
    });
    return out;
}

bool isSwitch(std::string_view key) { return std::ranges::any_of(switches, [&](const char* k) { return key == k; }); }

const std::array<const char*, 3> presetFiles{"", "cissia-render.cfg", "cissia-studio-render.cfg"};
// What each preset looks like, read once. Empty when its file is missing.
const std::vector<float>& presetLook(const std::filesystem::path& directory, int index) {
    static std::array<std::vector<float>, 3> looks;
    static std::array<bool, 3> read{};
    const auto i = static_cast<std::size_t>(index);
    if (!std::exchange(read[i], true)) {
        try {
            looks[i] = fingerprint(waifu::loadRenderSettings(directory / presetFiles[i]));
        } catch (const std::exception&) {
        }
    }
    return looks[i];
}

} // namespace

void renderSettingCards(Column& c, RenderSettings& settings, int which, std::string_view only) {
    auto fields = fieldsOf(settings, which);
    for (std::size_t i = 0; i < fields.size();) {
        std::size_t end = i;
        bool* onOff = nullptr;
        for (; end < fields.size() && fields[end].group == fields[i].group; ++end)
            if (isSwitch(fields[end].key)) onOff = fields[end].flag;
        if (only.empty() || only == fields[i].group) {
            Card card = beginCard(c, fields[i].group, true, onOff);
            if (card.visible)
                for (std::size_t k = i; k < end; ++k)
                    if (!isSwitch(fields[k].key)) fields[k].draw(card.inner, {fields[k].label, {}, fields[k].key});
            endCard(c, card);
        }
        i = end;
    }
}

const std::vector<LookEntry>& lookEntries() {
    static const std::vector<LookEntry> entries = [] {
        std::vector<LookEntry> out;
        RenderSettings settings;
        for (const auto& f : fieldsOf(settings, -1))
            if (f.tab < 3) out.push_back({f.tab, std::string(f.group), isSwitch(f.key) ? std::string(f.group) : f.label, f.key});
        return out;
    }();
    return entries;
}
void showLookSetting(const LookEntry& entry) {
    tab = entry.tab;
    app.spotlight = entry.key;
    app.spotlightGroup = entry.group;
    app.spotlightAt = now();
    app.spotlightSeen = false;
}

} // namespace studio

namespace waifu {

using namespace studio;

void StudioUi::applyPreset(TuningPanel& t, int index) {
    try {
        auto& s = *t.frame_.settings;
        auto loaded = loadRenderSettings(t.presetDirectory_ / presetFiles[static_cast<std::size_t>(index)]);
        loaded.vsync = s.vsync;
        s = loaded;
        *t.frame_.view = RenderView::Final;
        t.status_ = "Applied " + lookPresetNames[static_cast<std::size_t>(index)];
    } catch (const std::exception& error) {
        t.status_ = error.what();
    }
}

namespace {
void passBar(bool open, RenderView& view) {
    using namespace ui;
    const Shown shown = presence(id(0u, "passes"), open);
    if (!shown.draw) return;
    static constexpr std::array<std::pair<const char*, Icon>, 5> passes{{{"Final picture", Icon::Box}, {"Ambient occlusion", Icon::CircleDot},
        {"Normals", Icon::Layers}, {"Depth", Icon::SunMedium}, {"Shadow map", Icon::Eclipse}}};
    constexpr float height = 12 + 6 * 40 + 9 + 6 * 4;
    const Rect box{24, (screen().y - height) * 0.5f, 52, height};
    auto* list = beginLayer("##passes", box, open);
    const Group group(list, true);
    ui::panel(list, box, 20);
    float y = box.y + 6;
    for (std::size_t i = 0; i < passes.size(); ++i, y += 44)
        if (iconButton(id(passes[i].first), box.x + 6, y, passes[i].second, passes[i].first,
                       {.size = 40, .glyph = 18, .active = static_cast<std::size_t>(view) == i, .tip = 2}))
            view = static_cast<RenderView>(i);
    fill(list, {box.x + 14, y + 4, 24, 1}, theme.line);
    y += 13;
    if (iconButton(id("Frame her"), box.x + 6, y, Icon::ScanFace, "Frame her", {.size = 40, .glyph = 18, .tip = 2})) app.reframe = true;
    group.end(1, {}, {-40 * (1 - shown.amount), 0}, std::clamp(shown.amount, 0.0f, 1.0f));
    endLayer();
}
} // namespace

void StudioUi::look(TuningPanel& t, bool open) {
    using namespace ui;
    auto& s = *t.frame_.settings;
    passBar(open, *t.frame_.view);
    Panel p = beginPanel("Look", open, true, 372);
    if (!p.draw) return;
    const Rect box = p.box;
    const Rect title = panelTitle(p, "Look");
    const std::string_view lights = s.lighting.enabled ? "Lights on" : "Lights off";
    const float lightsWidth = buttonWidth(lights, false, 12);
    if (button(id("lights"), {title.r() - lightsWidth, box.y + 16, lightsWidth, 32}, lights)) s.lighting.enabled = !s.lighting.enabled;

    // Presets: what was saved, the two that come with the app, and its defaults.
    struct Preset { const char* name; std::array<Color, 3> colors; std::function<void()> apply; const std::vector<float>* look; };
    static const std::vector<float> plain = fingerprint(RenderSettings{});
    const std::array<Preset, 4> presets{{
        {"Saved", {rgb(0xffe9dc), rgb(0xff9fc0), rgb(0x7f8cf0)}, [&] { reloadLook(t); }, &app.savedLook},
        {"Web toon", {rgb(0xfff0b8), rgb(0xff8a5c), rgb(0xa0286b)}, [&] { applyPreset(t, 1); }, &presetLook(t.presetDirectory_, 1)},
        {"Studio toon", {rgb(0xdfe8ff), rgb(0x6f86e8), rgb(0x1d2350)}, [&] { applyPreset(t, 2); }, &presetLook(t.presetDirectory_, 2)},
        {"Default", {rgb(0xffffff), rgb(0xf6d3df), rgb(0xcfd2ff)}, [&] {
            const bool vsync = s.vsync;
            s = RenderSettings{};
            s.vsync = vsync;
            *t.frame_.view = RenderView::Final;
            t.status_ = "Restored defaults";
        }, &plain}}};
    const auto look = fingerprint(s);
    int active = -1;
    for (int i = 3; i >= 0; --i)
        if (*presets[static_cast<std::size_t>(i)].look == look) active = i;
    for (std::size_t i = 0; i < presets.size(); ++i) {
        const float column = (box.w - 48 - 4 * 64) / 3 + 64;
        const Rect r{box.x + 24 + column * static_cast<float>(i), box.y + 64, 64, 72};
        const Id key = id(presets[i].name);
        const Hit h = hit(key, r, presets[i].name);
        const bool on = active == static_cast<int>(i);
        const float lit = tween(id(key, "on"), on ? 1.0f : 0.0f, 0.3f, swift), over = tween(id(key, "h"), h.hovered ? 1.0f : 0.0f, 0.3f, swift);
        const Group press(p.list);
        const float radius = 24 * (1 + 0.05f * over), cx = r.cx(), cy = r.y + 24;
        gradientBall(p.list, cx, cy, radius, presets[i].colors);
        if (lit > 0) outline(p.list, {cx - radius, cy - radius, radius * 2, radius * 2}, theme.a.fade(lit), radius, 2, 3);
        textIn(p.list, {r.x - 10, r.y + 56, r.w + 20, 16}, presets[i].name, regular12, lerp(theme.dim, theme.fg, tween(id(key, "name"), on ? 1.0f : 0.0f, 0.18f, cssEase)), Align::Center);
        press.end(1 - 0.05f * tween(id(key, "press"), h.held ? 1.0f : 0.0f, 0.18f), {r.cx(), r.cy()}, {}, 1);
        if (h.focused) focusRing(r, 12);
        if (i == 1 || i == 2) tip(h, key, r, lookPresetNames[i]);
        if (h.clicked) presets[i].apply();
    }

    static const std::array<std::string, 3> names{"Light", "Style", "Render"};
    segments(id("section"), {box.x + 16, box.y + 152, box.w - 32, 36}, names, tab, true, "Look section");

    // The unsaved bar slides in at the bottom.
    const bool changed = lookChanged(s);
    const float bar = 69 * tween(id("unsaved"), changed ? 1.0f : 0.0f, 0.35f);
    const Rect area{box.x, box.y + 204, box.w, box.h - 204 - bar};
    const Id scrollId = id(id("column"), tab);
    const Scroll scroll = beginScroll(id("scroll"), area); // Keeps its place from tab to tab.
    Column c{p.list, area.x + 16, scroll.y, area.w - 32 - scroll.gutter, true, scrollId};
    {
        const Swap swap(p.list, id("swap"), tab);
        renderSettingCards(c, s, tab);
    }
    endColumn(scroll, c.y - 12 + 32);

    if (bar > 0) {
        ImGui::PushClipRect({box.x, box.b() - bar}, box.max(), true);
        const Group group(p.list, true);
        const float y = box.b() - bar;
        fill(p.list, {box.x, y, box.w, 1}, theme.line);
        textIn(p.list, {box.x + 24, y + 1, 200, 68}, "Unsaved look", regular13, theme.dim);
        const float save = buttonWidth("Save"), revert = buttonWidth("Revert");
        if (button(id("revert"), {box.r() - 16 - save - 8 - revert, y + 17, revert, 36}, "Revert")) {
            const auto before = s;
            const bool vsync = s.vsync;
            s = app.savedSettings;
            s.vsync = vsync;
            toast("Back to the saved look", Notice::Plain, [&s, before] { s = before; });
        }
        if (button(id("save"), {box.r() - 16 - save, y + 17, save, 36}, "Save", Tone::Light)) saveLook(t);
        group.end(1, box.min(), {}, bar / 69);
        ImGui::PopClipRect();
    }
    endPanel(p);
}

} // namespace waifu
