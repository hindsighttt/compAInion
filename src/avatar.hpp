#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

namespace waifu {

struct HairMotionSettings;

struct Bounds {
    glm::vec3 min;
    glm::vec3 max;
};

struct MeshUniforms {
    int model, skinOffset, baseColor, alphaMode, alphaCutoff, unlit, metallicRoughness, floor;
    int normalScale, occlusionStrength, toonData, hasPalette;
    int faceBasis, paletteOffset, eyeLayer;
};

enum class MeshPass { Opaque, Shadow, Outline, Color };

// Owns OpenGL resources and must be destroyed before the context.
class Avatar {
public:
    explicit Avatar(const std::filesystem::path& path);
    ~Avatar();

    [[nodiscard]] Bounds bounds() const;
    [[nodiscard]] glm::vec3 groundMotion() const;
    // Where the neck meets the head in the current pose, for rigs that name their head bone.
    [[nodiscard]] std::optional<glm::vec3> head() const;
    // Some formats, such as VRM 0, look along -Z instead of +Z. Read from the eye bones, or else the toes.
    [[nodiscard]] bool facesBack() const;
    [[nodiscard]] std::size_t triangleCount() const;
    [[nodiscard]] std::size_t clipCount() const;
    [[nodiscard]] std::string_view clipName(std::size_t clip) const;
    [[nodiscard]] float clipDuration(std::size_t clip) const;
    [[nodiscard]] bool hasHairMotion(std::size_t clip = 0) const;
    // True when the rig has spring-bone chains (hair, skirt, tail) driven by the cloth settings.
    [[nodiscard]] bool hasClothPhysics() const;

    [[nodiscard]] bool hasSpeechMorphs() const;
    void setSpeechViseme(int viseme, float elapsed);
    void beginPoseTransition(float duration, float motion);
    // Blends an emotion's facial expression over whatever clip is playing; the body is left alone.
    // Pass no clip to fade back to the clip's own face.
    void setEmotion(std::optional<std::size_t> faceClip, float elapsed);
    void pose(std::size_t clip, float seconds);
    void advancePose(std::size_t clip, float seconds, float elapsed, float previewTime,
                     const HairMotionSettings& hair, bool looped = false);
    void draw(const MeshUniforms& uniforms, const glm::mat4& viewProjection, MeshPass pass,
              bool blendedCasters = false) const;

    // The phone app draws her itself, from the same model file and shaders (tools/remote_stage).
    // remoteScene describes, as JSON, everything this loader decides beyond the file: draw order, material flags,
    // texture use and bounds. writeRemotePose appends the current pose: joint matrices, mesh node transforms and
    // morph weights before the speech overlay, which the phone applies in step with the voice it plays.
    [[nodiscard]] std::string remoteScene() const;
    void writeRemotePose(std::vector<std::uint8_t>& out, std::uint8_t flags = 0) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace waifu
