#pragma once

// The drawing kit behind every custom widget: colors, text, shapes, layers and motion.
// Everything is laid out in the design's own pixels. The window's scale is applied by ImGui's framebuffer
// scale, so nothing else has to know about it.

#include "icons.hpp"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct ImGuiWindow;

namespace ui {

inline std::filesystem::path assets = "assets"; // Set before setup().
inline std::vector<char> (*bundled)(const char* file) = nullptr; // Or where the fonts are read from instead.
inline ImVec2 smallest{1240, 700}; // In a smaller window everything is drawn smaller.

// ----- Geometry ----------------------------------------------------------------------------------
struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    [[nodiscard]] float r() const { return x + w; }
    [[nodiscard]] float b() const { return y + h; }
    [[nodiscard]] float cx() const { return x + w * 0.5f; }
    [[nodiscard]] float cy() const { return y + h * 0.5f; }
    [[nodiscard]] ImVec2 min() const { return {x, y}; }
    [[nodiscard]] ImVec2 max() const { return {x + w, y + h}; }
    [[nodiscard]] Rect grow(float d) const { return {x - d, y - d, w + 2 * d, h + 2 * d}; }
    [[nodiscard]] Rect inset(float dx, float dy) const { return {x + dx, y + dy, w - 2 * dx, h - 2 * dy}; }
    [[nodiscard]] bool contains(ImVec2 p) const { return p.x >= x && p.x < x + w && p.y >= y && p.y < y + h; }
    // Takes a strip off one side and returns it.
    Rect left(float width, float gap = 0) { Rect s{x, y, width, h}; x += width + gap; w -= width + gap; return s; }
    Rect right(float width, float gap = 0) { Rect s{x + w - width, y, width, h}; w -= width + gap; return s; }
    Rect top(float height, float gap = 0) { Rect s{x, y, w, height}; y += height + gap; h -= height + gap; return s; }
    [[nodiscard]] Rect middle(float height) const { return {x, y + (h - height) * 0.5f, w, height}; }
};

// ----- Color -------------------------------------------------------------------------------------
struct Color {
    float r = 0, g = 0, b = 0, a = 1;
    [[nodiscard]] Color fade(float alpha) const { return {r, g, b, a * alpha}; }
    [[nodiscard]] ImU32 u32() const;
    bool operator==(const Color&) const = default;
};
constexpr Color rgb(std::uint32_t hex, float a = 1.0f) {
    return {((hex >> 16) & 255) / 255.0f, ((hex >> 8) & 255) / 255.0f, (hex & 255) / 255.0f, a};
}
Color lerp(Color a, Color b, float t);             // Straight sRGB, for fades between states.
Color mixOklab(Color a, Color b, float amount);    // amount of a in b, as color-mix(in oklab, a amount, b).

struct Palette {
    Color a, bg, surface, panel, fg, dim, control, border; // Chosen in Appearance.
    Color aDeep, aSoft, onA, line, controlRest, controlHover, fill, menu;
};
extern Palette theme;
void derivePalette(Color accent, Color background, Color surface, Color panel, Color text, Color dim);
inline constexpr Color good = rgb(0x8fd6a5);
inline constexpr Color warn = rgb(0xffb86b);
inline constexpr Color warnText = rgb(0xffd3a1);
inline constexpr Color dangerText = rgb(0xff97a5);

// ----- Text --------------------------------------------------------------------------------------
enum class Face { Regular, Medium, SemiBold, Serif };
struct Type {
    Face face = Face::Regular;
    float size = 13;
    float line = 0;      // Line height. 0 uses 1.5.
    float tracking = 0;  // In em.
    bool tabular = false;
    [[nodiscard]] float lineHeight() const { return line > 0 ? line : size * 1.5f; }
};
inline constexpr Type regular13{Face::Regular, 13, 19.5f};
inline constexpr Type medium13{Face::Medium, 13, 19.5f};
inline constexpr Type regular12{Face::Regular, 12, 16};
inline constexpr Type medium12{Face::Medium, 12, 16};
inline constexpr Type regular14{Face::Regular, 14, 20};
inline constexpr Type medium14{Face::Medium, 14, 20};

float textWidth(std::string_view text, const Type& type);
// Draws one line whose line box starts at y. Returns where it ends.
float text(ImDrawList* list, float x, float y, std::string_view text, const Type& type, Color color);
// One line centered vertically in a box, cut with an ellipsis when it doesn't fit.
enum class Align { Left, Center, Right };
void textIn(ImDrawList* list, const Rect& box, std::string_view text, const Type& type, Color color, Align align = Align::Left);
std::vector<std::string_view> wrap(std::string_view text, const Type& type, float width);
// Wrapped text. Returns its height; with a null list it only measures.
float paragraph(ImDrawList* list, float x, float y, float width, std::string_view text, const Type& type, Color color,
                Align align = Align::Left);
void icon(ImDrawList* list, Icon icon, float cx, float cy, float size, Color color);
ImFont* inputFont(float size); // For ImGui text fields: 13 or 14, and 0 for the relaxed multi-line one.
std::string upper(std::string_view text);

// ----- Shapes ------------------------------------------------------------------------------------
void fill(ImDrawList* list, const Rect& r, Color color, float radius = 0, ImDrawFlags corners = 0);
void ring(ImDrawList* list, const Rect& r, Color color, float radius, float width = 1);  // Inside the box, as an inset shadow.
void outline(ImDrawList* list, const Rect& r, Color color, float radius, float width, float offset); // Outside it.
void circle(ImDrawList* list, float cx, float cy, float radius, Color color);
void shadow(ImDrawList* list, const Rect& r, float dy, float blur, float spread, Color color, float radius);
void gradientV(ImDrawList* list, const Rect& r, Color top, Color bottom);
void gradientH(ImDrawList* list, const Rect& r, Color left, Color right);
// A quarter outside a rounded corner. corner: 0 top left, 1 top right, 2 bottom right, 3 bottom left of the r x r box.
void cornerOutside(ImDrawList* list, float x, float y, float r, int corner, Color color);
void image(ImDrawList* list, ImTextureID texture, const Rect& r, ImVec2 uv0, ImVec2 uv1, float radius, Color tint = {1, 1, 1, 1});
void imageCover(ImDrawList* list, ImTextureID texture, ImVec2 size, const Rect& r, float radius, float anchorY = 0.5f, Color tint = {1, 1, 1, 1});
void gradientBall(ImDrawList* list, float cx, float cy, float radius, const std::array<Color, 3>& colors); // Diagonal, the middle color at 55%.
void panel(ImDrawList* list, const Rect& r, float radius = 28); // Surface, shadow and hairline.

// Draws what lies between them to one side, then puts it on the window at the opacity in the callback's data. In stage.cpp.
void wholeReset(); // At the start of a picture.
void wholeBegin(const ImDrawList*, const ImDrawCmd* command);
void wholeEnd(const ImDrawList*, const ImDrawCmd* command);

// Everything drawn between begin and end moves, scales and fades together.
struct Group {
    ImDrawList* list;
    int first;
    float* opacity = nullptr;
    // whole: overlapping shapes fade as one picture, like a browser does it, instead of each on its own.
    explicit Group(ImDrawList* target, bool whole = false);
    void end(float scale, ImVec2 origin, ImVec2 shift, float alpha) const;
};

void moveClips(ImDrawList* list, float amount, ImVec2 origin, ImVec2 shift); // For a whole list that moves.

// ----- Motion ------------------------------------------------------------------------------------
using Id = ImGuiID;
Id id(std::string_view name);                 // In the current ImGui id stack.
Id id(Id parent, std::string_view name);
Id id(Id parent, int index);

float ease(float t);                          // cubic-bezier(.22, 1, .36, 1)
float bezier(float t, float x1, float y1, float x2, float y2);
struct Curve { float x1 = 0.22f, y1 = 1, x2 = 0.36f, y2 = 1; };
inline constexpr Curve cssEase{0.25f, 0.1f, 0.25f, 1};
inline constexpr Curve swift{0.4f, 0, 0.2f, 1}; // Tailwind's default for transitions.
// Follows target from wherever it is. The first call starts at `from`.
float tween(Id id, float target, float seconds, Curve curve = {}, float from = NAN);
float spring(Id id, float target, float stiffness = 420, float damping = 34, float from = NAN);
// Something that comes in on a spring and leaves over a short time, still drawn while it leaves.
struct Shown { bool draw, leaving; float amount; };
Shown presence(Id id, bool on, float leaveSeconds = 0.2f, float stiffness = 260, float damping = 30, bool startShown = false);
float motionNow(Id id);                       // Where it was in the last frame.
void resetMotion(Id id);                      // The next call starts afresh.
bool moving();                                // Something is still on its way.
double now();
float dt();
extern bool still;                            // Pictures for comparison: everything is where it ends up.

// ----- Layers and input ----------------------------------------------------------------------------
void setup();                                 // Fonts and hooks, once after the ImGui context exists.
void setScale(float scale);
float scale();
ImVec2 screen();                              // Window size in design pixels.
unsigned hillsTexture(ImVec2* size);
unsigned pictureTexture(const std::filesystem::path& file, float shownWidth); // A square picture, or 0 without one.
unsigned gradientTexture(const std::array<Color, 3>& colors, float middle); // From top to bottom.

// A borderless ImGui window over exactly this box. Later layers are on top.
ImDrawList* beginLayer(const char* name, const Rect& r, bool input = true);
void endLayer();

struct Hit {
    bool hovered = false, held = false, clicked = false, focused = false, doubleClicked = false;
};
// An invisible button. Also keyboard focusable, and named for tests.
Hit hit(Id id, const Rect& r, std::string_view label = {}, bool enabled = true, ImGuiButtonFlags flags = 0);
void focusRing(const Rect& r, float radius);
void returnFocus(Id id); // Shows the keyboard's ring there until the next press.
bool pointerIn(const Rect& r);
void tip(const Hit& hit, Id id, const Rect& r, std::string_view text, int side = 0); // 0 below, 1 above, 2 right.
void drawTips();

// A scrolling column. Content is laid out from the returned y, and end takes where it stopped.
struct Scroll {
    Id id;
    Rect box;
    float y;       // Where content starts now.
    float gutter;  // Room the scrollbar takes from the content.
    float* offset;
};
Scroll beginScroll(Id id, const Rect& box);
void endScroll(const Scroll& s, float contentEnd, float fadeHeight = 0, Color fadeColor = {});
void scrollTo(Id id, float offset, bool smooth = true);

// Text fields: ImGui's own, without its looks.
bool inputLine(Id id, const Rect& r, char* buffer, std::size_t size, std::string_view placeholder, const Type& type,
               ImGuiInputTextFlags flags = 0, Align align = Align::Left, bool focus = false, Color color = {-1, 0, 0});
bool inputArea(Id id, const Rect& r, char* buffer, std::size_t size, std::string_view placeholder, float textSize = 14, float padding = 20);

// Test support: the box of every control drawn in the last frame, by label.
struct Named { std::string label; Rect box; };
const std::vector<Named>& controls();
// Input played by a script instead of the real mouse and keyboard.
struct Playback {
    bool on = false;
    ImVec2 mouse{-1000, -1000};
    double clock = 0;
    float step = 1.0f / 60.0f;
    std::vector<std::function<void()>> events; // Run before the next frame.
};
extern Playback playback;

} // namespace ui
