#include "scene.hpp"

#include <glad/gl.h>
#include <GLFW/glfw3.h>
#pragma warning(push, 0)
#define STBI_WRITE_NO_STDIO // As in remote_view.cpp, which has the implementation.
#include <stb_image_write.h>
#pragma warning(pop)

#include <stdexcept>
#include <string_view>
#include <utility>

namespace waifu {

void drawFrame(GLFWwindow* window, Renderer& renderer, const Avatar& avatar, const Camera& camera,
               const RenderSettings& settings) {
    int width{}, height{};
    glfwGetFramebufferSize(window, &width, &height);
    auto trackingCamera = camera;
    trackingCamera.target += avatar.groundMotion();
    renderer.draw(avatar, trackingCamera.scene(width, height), width, height, settings);
}

void drawLiveFrame(Renderer& renderer, const Avatar& avatar, const Camera& camera,
                   const RenderSettings& settings, int width, int height, void* pixels) {
    auto trackingCamera = camera;
    trackingCamera.target += avatar.groundMotion();
    renderer.drawOverlay(avatar, trackingCamera.scene(width, height), width, height, settings, pixels);
}

// Head and shoulders on a transparent background, as a PNG.
std::string drawHeadshot(Renderer& renderer, const Avatar& avatar, const RenderSettings& settings) {
    constexpr int size = 512;
    const auto bounds = avatar.bounds();
    const float height = bounds.max.y - bounds.min.y;
    Camera camera;
    camera.frame(bounds);
    camera.pitch = 0.04f;
    if (avatar.facesBack()) camera.yaw += glm::pi<float>();
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size) * size * 4);
    const auto draw = [&](float shown) {
        camera.distance = shown * 0.5f / camera.verticalHalfFovTangent(1.0f);
        renderer.drawOverlay(avatar, camera.scene(size, size), size, size, settings, pixels.data());
    };
    // The first and last solid pixel of a row, counted from the top.
    const auto extent = [&](int row, int from, int to) {
        std::pair<int, int> result{size, -1};
        for (int x = from; x < to; ++x) {
            if (pixels[static_cast<std::size_t>((size - 1 - row) * size + x) * 4 + 3] < 128) continue;
            result.first = std::min(result.first, x);
            result.second = x;
        }
        return result;
    };
    glm::vec3 neck{};
    float head = 0.0f;
    if (const auto bone = avatar.head()) {
        neck = *bone;
        head = std::clamp(bounds.max.y - neck.y, height * 0.1f, height * 0.2f);
    } else {
        // No bone says where her head is, so read it from her outline: it ends where she is narrowest.
        const float shown = height * 1.3f;
        draw(shown);
        int top = 0;
        while (top < size && extent(top, 0, size).second < 0) ++top;
        const int tall = static_cast<int>(static_cast<float>(size) / 1.3f);
        int end = std::min(top + tall * 14 / 100, size - 1), narrowest = size;
        for (int row = top + tall * 8 / 100; row < std::min(top + tall * 32 / 100, size); ++row) {
            const auto [left, right] = extent(row, 0, size);
            if (right - left < narrowest) {
                narrowest = right - left;
                end = row;
            }
        }
        int left = size, right = 0;
        for (int row = top; row < end; ++row) {
            const auto edges = extent(row, 0, size);
            left = std::min(left, edges.first);
            right = std::max(right, edges.second);
        }
        const float unit = shown / size, aside = (static_cast<float>(left + right) * 0.5f - size * 0.5f) * unit;
        neck = camera.target + glm::vec3(std::cos(camera.yaw) * aside, shown * 0.5f - static_cast<float>(end) * unit, -std::sin(camera.yaw) * aside);
        head = static_cast<float>(end - top) * unit;
    }
    const float shown = head * 1.9f;
    // Look with room to spare first, to find where the hair really ends above the face.
    const float ceiling = neck.y + head * 1.5f;
    camera.target = {neck.x, ceiling - shown * 0.5f, neck.z};
    draw(shown);
    int empty = 0;
    while (empty < size && extent(empty, size / 3, size * 2 / 3).second < 0) ++empty;
    const float top = std::clamp(ceiling - shown * static_cast<float>(empty) / size, neck.y + head * 0.7f, neck.y + head * 1.3f);
    camera.target.y = top + shown * 0.05f - shown * 0.5f;
    draw(shown);
    // From premultiplied BGRA, bottom row first.
    std::vector<std::uint8_t> picture(pixels.size());
    for (std::size_t y = 0; y < size; ++y) {
        for (std::size_t x = 0; x < size; ++x) {
            const auto* from = &pixels[((size - 1 - y) * size + x) * 4];
            auto* to = &picture[(y * size + x) * 4];
            const int alpha = from[3];
            for (int c = 0; c < 3; ++c)
                to[c] = static_cast<std::uint8_t>(alpha ? std::min(255, (from[2 - c] * 255 + alpha / 2) / alpha) : 0);
            to[3] = static_cast<std::uint8_t>(alpha);
        }
    }
    std::string png;
    stbi_write_png_to_func([](void* to, void* data, int bytes) { static_cast<std::string*>(to)->append(static_cast<const char*>(data), static_cast<std::size_t>(bytes)); },
                           &png, size, size, 4, picture.data(), size * 4);
    if (png.empty()) throw std::runtime_error("Could not write the headshot");
    return png;
}

#ifdef _WIN32
void drawCornerPeekFrame(Renderer& renderer, const Avatar& avatar, const Camera& camera,
                         const RenderSettings& settings, DesktopOverlay::Surface surface,
                         const DesktopPresentation& presentation) {
    drawLiveFrame(renderer, avatar, camera, settings, surface.width, surface.height, surface.pixels);
    DesktopOverlay::composeCornerBackground(surface, presentation);
}

void drawCardFrame(Renderer& renderer, const Avatar& avatar, const Camera& camera,
                   const RenderSettings& settings, DesktopOverlay::Surface surface,
                   const DesktopPresentation& presentation) {
    drawLiveFrame(renderer, avatar, camera, settings, surface.width, surface.height, surface.pixels);
    DesktopOverlay::composeCard(surface, presentation.card);
}
#endif

#ifdef _WIN32
CornerPreview::CornerPreview() {
    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

CornerPreview::~CornerPreview() { glDeleteTextures(1, &texture_); }

bool CornerPreview::update(Renderer& renderer, const Avatar& avatar, const RenderSettings& settings,
                           const std::optional<TuningPanel::CornerPreviewRequest>& request, double now) {
    if (!request) {
        presentation_.reset();
        return false;
    }
    const auto& [presentation, size, headroom] = *request;
    const int height = size + headroom;
    if (now < nextFrame_ && presentation == presentation_ && size == size_ && height == height_) return false;
    nextFrame_ = now + 1.0 / 30.0;
    presentation_ = presentation;
    Camera camera;
    camera.frameCornerPortrait(avatar.bounds(), presentation);
    pixels_.resize(static_cast<std::size_t>(size) * height * 4);
    if (presentation.card.enabled) {
        drawCardFrame(renderer, avatar, camera, settings, {size, size, pixels_.data()}, presentation);
    } else {
        drawCornerPeekFrame(renderer, avatar, camera, settings, {size, size, pixels_.data()}, presentation);
    }
    DesktopOverlay::composeThoughtBubble({size, height, pixels_.data()}, size,
                                               presentation.thoughtBubble, "Thinking through a reply...");
    glBindTexture(GL_TEXTURE_2D, texture_);
    if (size != size_ || height != height_) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, height, 0, GL_BGRA, GL_UNSIGNED_BYTE, pixels_.data());
        size_ = size;
        height_ = height;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size, height, GL_BGRA, GL_UNSIGNED_BYTE, pixels_.data());
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    return true;
}
#endif

CompanionClips companionClips(const Avatar& avatar) {
    CompanionClips result;
    constexpr std::string_view cissiaPrefix = "Cissia_Ani_";
    constexpr std::string_view velinaPrefix = "Velina_Ani_";
    constexpr std::string_view janePrefix = "JaneDoe_Default_Ani_";
    constexpr std::string_view facePrefix = "Gal_Facial_Blink_";
    constexpr std::string_view janeFacePrefix = "Galgame_Facial_Blink_";
    constexpr std::array<std::string_view, 7> faces{"", "Happy", "Angry", "Sad", "Shy", "Surprise", "Think"};
    for (std::size_t index = 0; index < avatar.clipCount(); ++index) {
        auto name = avatar.clipName(index);
        if (name == "Pheony_Ani_Gal_Facial_Blink_Idle") {
            result.faces[0] = index;
            continue;
        }
        if (name.starts_with(cissiaPrefix)) name.remove_prefix(cissiaPrefix.size());
        else if (name.starts_with(velinaPrefix)) name.remove_prefix(velinaPrefix.size());
        else if (name.starts_with(janePrefix)) name.remove_prefix(janePrefix.size());
        else if (name == "JaneDoe_Nocturne_Ani_Maincity_Idle") {
            result.roles.idle = index;
            continue;
        } else continue;
        if (name == "MC_Idle_Loop") result.roles.idle = index;
        if (name == "MC_Stand_Think_Loop" || name == "Galgame_Think_Start") result.roles.thinking = index;
        const auto prefix = name.starts_with(janeFacePrefix) ? janeFacePrefix : facePrefix;
        if (name.starts_with(prefix)) {
            const auto face = std::find(faces.begin() + 1, faces.end(), name.substr(prefix.size()));
            if (face != faces.end()) result.faces[static_cast<std::size_t>(face - faces.begin())] = index;
        }
    }
    return result;
}

} // namespace waifu
