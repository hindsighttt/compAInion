#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include <glm/glm.hpp>

namespace waifu {

class Avatar;
struct RenderSettings;

enum class RenderView { Final, Occlusion, Normals, Depth, ShadowMap };

struct SceneCamera {
    glm::mat4 view;
    glm::mat4 projection;
    glm::vec3 eye;
    float radius;
    float distance;
};

class Renderer {
public:
    explicit Renderer(std::filesystem::path shaderDirectory = {});
    ~Renderer();
    void updateShaders(bool force = false);
    [[nodiscard]] const std::filesystem::path& shaderDirectory() const;
    [[nodiscard]] const std::string& shaderStatus() const;
    [[nodiscard]] const std::string& shaderError() const;

    void draw(const Avatar& avatar, const SceneCamera& camera, int width, int height,
              const RenderSettings& settings, RenderView view = RenderView::Final, glm::ivec2 origin = {});
    void drawOverlay(const Avatar& avatar, const SceneCamera& camera, int width, int height,
                     const RenderSettings& settings, void* bgraPixels);
    [[nodiscard]] int actualSamples() const;
    [[nodiscard]] int actualShadowResolution() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace waifu
