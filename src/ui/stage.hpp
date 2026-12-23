#pragma once

// Everything behind the panels: the hills, her, her floor shadow and the small desktop. She is always drawn by the
// app's own renderer; this only decides where the camera is and what goes behind her.

#include "kit.hpp"

#include "renderer.hpp"

#include <glm/glm.hpp>

namespace waifu {
class Avatar;
struct RenderSettings;
}

namespace studio {

enum class Backdrop { Hills, Night, Plain };

struct View {
    float yaw = 0, pitch = 0;
    float distance = 1;  // In window heights of her: smaller is closer.
    float height = 0.5f; // Where on her the camera looks, from feet (0) to head (1).
    float x = 0, y = 0;  // Moves her on screen, in half windows.
};

struct Figure {
    ImVec2 feet, head; // On screen, in design pixels.
    float size = 0;
};

class Stage {
public:
    void aim(const View& view, bool instant = false);
    void orbit(float dx, float dy);
    void pan(float dx, float dy);
    void zoom(float notches);

    struct Scene {
        waifu::Renderer& renderer;
        const waifu::Avatar& avatar;
        const waifu::RenderSettings& settings;
        waifu::RenderView view;
        Backdrop backdrop;
        bool desktop;       // The small desktop with its taskbar, behind the figure or portrait. Not with a plain backdrop.
        bool figure = true; // False while a corner portrait or card stands in for her.
    };
    // Draws into the window's framebuffer. Sizes in real pixels.
    void draw(const Scene& scene, int width, int height);
    [[nodiscard]] const Figure& figure() const { return figure_; }
    [[nodiscard]] float fps() const { return fps_; }

private:
    void drawHills(int width, int height, float alpha);
    View now_, to_;
    bool placed_ = false;
    Figure figure_;
    float fps_ = 60;
};

extern Stage stage;

// Blurs what has been drawn so far, darkened, as the backdrop of a dialog. Called while building the interface.
void blurBehind(ImDrawList* list, float amount, float darken);

} // namespace studio
