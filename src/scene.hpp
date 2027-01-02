#pragma once

// Looking at her: the camera, and drawing her into Studio, Live, the desktop looks and her headshot.

#include "avatar.hpp"
#include "render_settings.hpp"
#include "renderer.hpp"
#include "tuning_panel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

struct GLFWwindow;

namespace waifu {

struct Camera {
    glm::vec3 target{0.0f};
    float radius = 1.0f;
    float distance = 3.0f;
    float yaw = 0.15f;
    float pitch = 0.12f;

    void frame(Bounds bounds) {
        target = (bounds.max + bounds.min) * 0.5f;
        radius = glm::length(bounds.max - bounds.min) * 0.5f;
        if (!(radius > 0.0f) || !std::isfinite(radius)) radius = 1.0f;
        distance = radius * 3.0f;
        yaw = 0.15f;
        pitch = 0.12f;
    }

#if defined(_WIN32) || defined(__APPLE__)
    void frameCornerPortrait(Bounds bounds, const CornerPeekSettings& presentation) {
        frame(bounds);
        const float modelHeight = bounds.max.y - bounds.min.y;
        if (!(modelHeight > 0.0f) || !std::isfinite(modelHeight)) return;
        target.y = bounds.min.y + modelHeight * (0.76f - presentation.portraitHeight);
        distance = modelHeight * 0.94f / presentation.portraitZoom;
        pitch = 0.04f;
    }
#endif

    glm::vec3 eye() const {
        return target + distance * glm::vec3(std::sin(yaw) * std::cos(pitch), std::sin(pitch),
                                            std::cos(yaw) * std::cos(pitch));
    }

    float verticalHalfFovTangent(float aspect) const {
        return std::tan(glm::radians(19.0f)) / std::min(aspect, 1.0f);
    }

    void pan(float deltaX, float deltaY, int width, int height) {
        if (width <= 0 || height <= 0) return;
        const glm::vec3 forward = glm::normalize(target - eye());
        const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0, 1, 0)));
        const glm::vec3 up = glm::cross(right, forward);
        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        const float scale = 2.0f * distance * verticalHalfFovTangent(aspect) / static_cast<float>(height);
        target += (up * deltaY - right * deltaX) * scale;
    }

    SceneCamera scene(int width, int height) const {
        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        const float verticalFov = 2.0f * std::atan(verticalHalfFovTangent(aspect));
        const auto position = eye();
        const auto projection = glm::perspective(verticalFov, aspect, radius * 0.005f, distance + radius * 16.0f);
        return {glm::lookAt(position, target, glm::vec3(0, 1, 0)), projection, position, radius, distance};
    }
};

void drawFrame(GLFWwindow* window, Renderer& renderer, const Avatar& avatar, const Camera& camera,
               const RenderSettings& settings);
void drawLiveFrame(Renderer& renderer, const Avatar& avatar, const Camera& camera,
                   const RenderSettings& settings, int width, int height, void* pixels);
// Head and shoulders on a transparent background, as a PNG.
std::string drawHeadshot(Renderer& renderer, const Avatar& avatar, const RenderSettings& settings);
#if defined(_WIN32) || defined(__APPLE__)
void drawCornerPeekFrame(Renderer& renderer, const Avatar& avatar, const Camera& camera,
                         const RenderSettings& settings, DesktopOverlay::Surface surface,
                         const DesktopPresentation& presentation);
void drawCardFrame(Renderer& renderer, const Avatar& avatar, const Camera& camera,
                   const RenderSettings& settings, DesktopOverlay::Surface surface,
                   const DesktopPresentation& presentation);
#endif

#if defined(_WIN32) || defined(__APPLE__)
// Her picture in Studio's Desktop panel, as she will look on the desktop.
class CornerPreview {
public:
    CornerPreview();
    ~CornerPreview();
    CornerPreview(const CornerPreview&) = delete;
    CornerPreview& operator=(const CornerPreview&) = delete;
    [[nodiscard]] unsigned texture() const { return texture_; }
    // Draws again when the picture may have changed, at most 30 times a second. Says whether it did.
    bool update(Renderer& renderer, const Avatar& avatar, const RenderSettings& settings,
                const std::optional<TuningPanel::CornerPreviewRequest>& request, double now);

private:
    unsigned texture_{};
    int size_{};
    int height_{};
    double nextFrame_{};
    std::optional<DesktopPresentation> presentation_;
    std::vector<std::uint8_t> pixels_;
};
#endif

// The clips the app itself plays, found by their names.
struct CompanionClips {
    AnimationRoles roles;
    // Indexed like SpeechStream::emotion(): neutral, happy, angry, sad, shy, surprise, think.
    std::array<std::optional<std::size_t>, 7> faces{};
};

CompanionClips companionClips(const Avatar& avatar);

} // namespace waifu
