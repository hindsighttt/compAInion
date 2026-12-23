// Desktop: how she looks in Live mode, with the real portrait or card in the scene.

#include "settings_rows.hpp"

#include <glad/gl.h>

#include <cmath>

namespace waifu {

using namespace studio;

namespace {
// Corner Peek and Card are two looks for the same portrait.
int lookOf(const DesktopPresentation& d) { return d.card.enabled ? 2 : d.cornerPeek ? 1 : 0; }
} // namespace

void StudioUi::cornerPreview(TuningPanel& t) {
    using namespace ui;
    if (const float there = tween(id(0u, "taskbar"), app.workspace == Workspace::Desktop && app.backdrop != Backdrop::Plain ? 1.0f : 0.0f, 0.45f, {0, 0, 0.58f, 1}); there > 0) {
        // The small desktop's open apps.
        const float y = screen().y - 49;
        auto* list = beginLayer("##taskbar", {32, y, 88, 24}, false);
        for (int i = 0; i < 3; ++i) fill(list, {32 + 32 * static_cast<float>(i), y, 24, 24}, rgb(std::array{0xff7aa8u, 0xffe08au, 0x5fb98au}[static_cast<std::size_t>(i)]).fade(there), 6);
        endLayer();
    }
    if (app.workspace != Workspace::Desktop) return;
    auto& d = t.desktopDraftActive_ ? t.desktopDraft_ : t.desktopPresentation_;
    if (!lookOf(d) || !t.cornerPreviewTexture_) {
        t.draggingThought_ = false;
        return;
    }
    const auto [W, H] = screen();
    const auto layout = DesktopOverlay::previewLayout(t.window_, d);
    const int height = layout.size + layout.headroom;
    t.cornerPreviewRequest_.emplace(TuningPanel::CornerPreviewRequest{d, layout.size, layout.headroom});
    // The free part of the scene stands for the screen. She is drawn at her real size when there is room for it.
    const Rect area{28, 86, W - 28 - (t.visible_ ? 424.0f : 28.0f), H - 86 - 84};
    const float fit = std::min({1.0f, area.w / static_cast<float>(layout.size), area.h / static_cast<float>(height)});
    const float k = spring(id(0u, "corner scale"), fit, 260, 30);
    const float w = static_cast<float>(layout.size) * k, h = static_cast<float>(height) * k;
    const bool right = d.corner % 2 == 1, bottom = d.corner >= 2;
    const Rect box{spring(id(0u, "corner x"), right ? area.r() - w : area.x, 260, 30), spring(id(0u, "corner y"), bottom ? area.b() - h : area.y, 260, 30), w, h};
    auto* list = beginLayer("##corner", box);
    if (!t.cornerPreviewError_.empty()) {
        fill(list, box, rgb(0x120a0e, 0.8f), 24);
        paragraph(list, box.x + 24, box.y + 24, box.w - 48, t.cornerPreviewError_, regular13, warnText);
        endLayer();
        return;
    }

    auto& thought = d.thoughtBubble;
    const auto bounds = DesktopOverlay::thoughtBubbleBounds(layout.size, height, layout.size, thought);
    const Rect bubble = bounds ? Rect{box.x + bounds->left * k, box.y + bounds->top * k, bounds->width * k, bounds->height * k}.grow(3) : Rect{};
    bool over = false;
    if (bounds) {
        const Hit grab = hit(id("Thought bubble preview"), bubble, "Thought bubble preview");
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        over = grab.hovered || grab.held;
        if (grab.held && !t.draggingThought_) {
            t.draggingThought_ = true;
            t.thoughtGrabMouseX_ = mouse.x;
            t.thoughtGrabMouseY_ = mouse.y;
            t.thoughtGrabOffsetX_ = thought.offsetX;
            t.thoughtGrabOffsetY_ = thought.offsetY;
        }
        if (t.draggingThought_ && grab.held && (mouse.x != t.thoughtGrabMouseX_ || mouse.y != t.thoughtGrabMouseY_)) {
            // Screen y grows downward; a positive offset raises the bubble.
            thought.offsetX = t.thoughtGrabOffsetX_ + static_cast<int>(std::lround((mouse.x - t.thoughtGrabMouseX_) / k));
            thought.offsetY = t.thoughtGrabOffsetY_ - static_cast<int>(std::lround((mouse.y - t.thoughtGrabMouseY_) / k));
            DesktopOverlay::clampThoughtOffset(thought, layout.size);
        }
        if (!grab.held) t.draggingThought_ = false;
        if (over) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        tip(grab, id("bubble tip"), bubble, "Drag to move the thought bubble", 1);
    }
    // The texture uses the same premultiplied BGRA pixels as the Windows layered window.
    list->AddCallback([](const ImDrawList*, const ImDrawCmd*) { glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }, nullptr);
    list->AddImage(static_cast<ImTextureID>(t.cornerPreviewTexture_), box.min(), box.max(), {0, 1}, {1, 0});
    list->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
    if (over) ring(list, bubble, theme.a, 8, 1.5f);
    endLayer();
}

void StudioUi::desktop(TuningPanel& t, bool open) {
    using namespace ui;
    // Leaving drops an unsaved draft. Coming back starts from what is saved.
    if (app.workspace != Workspace::Desktop) t.desktopDraftActive_ = false;
    else if (!t.desktopDraftActive_) {
        t.desktopDraftActive_ = true;
        t.desktopDraft_ = t.desktopPresentation_;
        t.desktopSettingsError_.clear();
    }
    Panel p = beginPanel("Desktop", open, true, 372);
    if (!p.draw) return;
    const Rect box = p.box;
    const Rect title = panelTitle(p, "Desktop");
    const float live = splitWidth("Go Live");
    if (splitButton(id("Go Live"), {title.r() - live, box.y + 14, live, 36}, "Go Live")) goLive(t);

    auto& d = t.desktopDraftActive_ ? t.desktopDraft_ : t.desktopPresentation_;
    const bool changed = t.desktopDraftActive_ && d != t.desktopPresentation_;
    const float bar = 69 * tween(id("unsaved"), changed ? 1.0f : 0.0f, 0.35f);
    const Id column = id("desktop");
    const Scroll scroll = beginScroll(column, {box.x, box.y + 64, box.w, box.h - 64 - bar});
    Column c{p.list, box.x + 16, scroll.y, box.w - 32 - scroll.gutter, true, column};
    {
        Settings s(t, Settings::Mode::Cards, &c);
        const CornerPeekSettings standard;
        auto& card = d.card;
        s.section("Live mode");
        static const std::array<std::string, 3> looks{"Full figure", "Corner Peek", "Card"};
        static constexpr const char* lookHelp[]{"She stands on your desktop.", "A portrait that appears in a corner when you call her.", "A rounded card you can move and resize."};
        int look = lookOf(d);
        if (s.segments("Show her as", lookHelp[look], looks, look)) {
            d.cornerPeek = look == 1;
            card.enabled = look == 2;
        }
        s.when(look != 0, "corner", [&] {
            static const std::array<std::string, 4> corners{"Top left", "Top right", "Bottom left", "Bottom right"};
            s.select(look == 2 ? "Starting corner" : "Screen corner", {}, corners, d.corner);
        });
        s.when(look == 1, "size", [&] { s.slider("Overlay size", {}, d.size, 260, 640, "%.0f px", standard.size); });
        s.when(look == 2, "card size", [&] {
            s.slider("Card size", {}, card.size, CardSettings::minSize, CardSettings::maxSize, "%.0f px", standard.card.size);
            static const std::array<std::string, 2> behaviors{"Always on top", "Peek"};
            int behavior = card.peek ? 1 : 0;
            if (s.segments("Card behavior", card.peek ? "Appears when you call her or she replies." : "Stays in front of other windows.", behaviors, behavior)) card.peek = behavior == 1;
        });
        if (!t.desktopSettingsError_.empty()) s.warning(t.desktopSettingsError_);

        if (look != 0) {
            s.section("Portrait");
            s.slider("Zoom and crop", {}, d.portraitZoom, 0.60f, 1.65f, "%.2fx", standard.portraitZoom);
            s.slider("Portrait height", {}, d.portraitHeight, -0.32f, 0.32f, "%+.2f", standard.portraitHeight);
            if (look == 1) s.slider("Bottom fade", {}, d.portraitBottomFade, 0.0f, 0.50f, "%.2f", standard.portraitBottomFade);
            else {
                s.linearColor("Backdrop", {}, card.backdrop);
                s.slider("Backdrop opacity", {}, card.backdropOpacity, 0.0f, 1.0f, "%.2f", standard.card.backdropOpacity);
            }
        }
        if (look == 1) {
            s.section("Gradient");
            s.linearColor("Center", {}, d.centerColor);
            s.linearColor("Edge", {}, d.edgeColor);
            s.slider("Background opacity", {}, d.opacity, 0.0f, 1.0f, "%.2f", standard.opacity);
            s.slider("Size", {}, d.gradientSize, 0.25f, 1.65f, "%.2fx", standard.gradientSize);
            s.slider("Softness", {}, d.feather, 0.2f, 1.0f, "%.2f", standard.feather);
            s.slider("Edge falloff", {}, d.gradientAlphaFalloff, 0.25f, 4.0f, "%.2f", standard.gradientAlphaFalloff);
            s.slider("Color falloff", {}, d.gradientColorFalloff, 0.25f, 4.0f, "%.2f", standard.gradientColorFalloff);
        }
        if (look == 2) {
            s.section("Card frame");
            s.toggle("Graphite frame", "The microphone overlay's look. Turn off to choose the frame and border colors.", card.graphite);
            s.slider("Corner rounding", {}, card.rounding, 0, 120, "%.0f px", standard.card.rounding);
            s.slider("Frame thickness", {}, card.padding, 0, 24, "%.0f px", standard.card.padding);
            s.toggle("Inner outline", {}, card.innerOutline);
            s.toggle("Shadow", {}, card.shadow);
            s.slider("Card opacity", {}, card.opacity, 0.15f, 1.0f, "%.2f", standard.card.opacity);
            s.when(!card.graphite, "frame", [&] {
                s.linearColor("Frame color", {}, card.frame);
                s.slider("Border width", {}, card.borderWidth, 0, 5, "%.0f px", standard.card.borderWidth);
                if (card.borderWidth || card.innerOutline) s.linearColor("Border color", {}, card.border);
            });
        }
        if (d.peekMode()) {
            s.section("Calling her");
            bool ignored = false;
            calling(s, d, ignored, 30);
        }

        auto& thought = d.thoughtBubble;
        const auto& plain = standard.thoughtBubble;
        s.section("Thought bubble", {}, &thought.enabled);
        static const std::array<std::string, 2> appearances{"Microphone overlay", "Custom"};
        int appearance = thought.microphoneStyle ? 0 : 1;
        if (s.segments("Appearance", {}, appearances, appearance)) thought.microphoneStyle = appearance == 0;
        static const std::array<std::string, 4> typefaces{"Segoe UI", "Georgia", "Consolas", "Inter (Hex)"};
        s.select("Typeface", {}, typefaces, thought.typeface);
        s.slider("Bubble width", {}, thought.widthPercent, 45, 100, "%.0f%%", plain.widthPercent);
        s.slider("Text size", {}, thought.textSize, 12, 32, "%.0f px", plain.textSize);
        s.slider("Padding", {}, thought.padding, 4, 24, "%.0f px", plain.padding);
        s.when(!thought.microphoneStyle, "rounding", [&] { s.slider("Corner rounding", {}, thought.rounding, 0, 40, "%.0f px", plain.rounding); });
        s.slider("Space above portrait", {}, thought.gap, 0, 45, "%.0f px", plain.gap);
        bool moved = s.slider("Horizontal offset", {}, thought.offsetX, -ThoughtBubbleSettings::maxOffsetX, ThoughtBubbleSettings::maxOffsetX, "%+.0f px", 0);
        moved |= s.slider("Vertical offset", {}, thought.offsetY, -ThoughtBubbleSettings::maxLower, ThoughtBubbleSettings::maxRaise, "%+.0f px", 0);
        if (s.button("Position", "Drag the bubble in the preview to place it.", "Reset", thought.offsetX != 0 || thought.offsetY != 0)) thought.offsetX = thought.offsetY = 0;
        if (moved) DesktopOverlay::clampThoughtOffset(thought, DesktopOverlay::previewLayout(t.window_, d).size);
        s.toggle(thought.microphoneStyle ? "Show activity dots" : "Show thought dots", {}, thought.tail);
        s.slider("Bubble opacity", {}, thought.opacity, 0.15f, 1.0f, "%.2f", plain.opacity);
        s.linearColor("Text color", {}, thought.text);
        s.when(!thought.microphoneStyle, "colors", [&] {
            s.linearColor("Background", {}, thought.background);
            s.slider("Border width", {}, thought.borderWidth, 0, 5, "%.0f px", plain.borderWidth);
            if (thought.borderWidth) s.linearColor("Border color", {}, thought.border);
        });
    }
    endColumn(scroll, c.y - 12 + 32);

    if (bar > 0) {
        ImGui::PushClipRect({box.x, box.b() - bar}, box.max(), true);
        const Group group(p.list, true);
        const float y = box.b() - bar;
        fill(p.list, {box.x, y, box.w, 1}, theme.line);
        textIn(p.list, {box.x + 24, y + 1, 200, 68}, "Unsaved changes", regular13, theme.dim);
        const float save = buttonWidth("Save"), revert = buttonWidth("Revert");
        if (button(id("revert"), {box.r() - 16 - save - 8 - revert, y + 17, revert, 36}, "Revert")) {
            t.desktopDraft_ = t.desktopPresentation_;
            t.desktopSettingsError_.clear();
        }
        if (button(id("save"), {box.r() - 16 - save, y + 17, save, 36}, "Save", Tone::Light)) t.saveDesktopDraft(false, true);
        group.end(1, box.min(), {}, bar / 69);
        ImGui::PopClipRect();
    }
    endPanel(p);
}

} // namespace waifu
