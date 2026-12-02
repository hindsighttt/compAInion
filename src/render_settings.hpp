#pragma once

#include <filesystem>
#include <iosfwd>

#include <glm/glm.hpp>

namespace waifu {

// One group of spring-bone chains (hair, skirt, ...). Stiffness is the spring's angular frequency (rad/s)
// pulling each bone back to its animated pose, drag bleeds off swing (per 1/60 s), and the bend limit caps
// how far a bone may leave the animated pose.
struct ClothChainSettings {
    float stiffness;
    float drag;
    float maxBendDegrees;
};

// Bone-chain secondary motion layered on top of the clip, tuned for a stiff, quick-settling anime look.
struct ClothSettings {
    bool enabled = true;
    bool colliders = true;
    float colliderScale = 1.0f;
    ClothChainSettings hair{20.0f, 0.30f, 28.0f};
    ClothChainSettings skirt{28.0f, 0.38f, 20.0f};
    ClothChainSettings tail{12.0f, 0.22f, 40.0f};
    ClothChainSettings accessory{16.0f, 0.28f, 35.0f};
};

struct HairMotionSettings {
    bool enabled = true;
    bool preview = false;
    float frequency = 2.1f;
    float damping = 0.55f;
    float bendDegrees = 14.0f;
    float previewDegrees = 22.0f;
    ClothSettings cloth;
};

struct RenderSettings {
    struct Light {
        glm::vec3 direction;
        glm::vec3 color;
        float intensity;
    };

    struct Lighting {
        bool enabled = true;
        bool toon = true;
        int toonBands = 3;
        float toonSoftness = 0.15f;
        float toonDiffuse = 0.42f;
        glm::vec3 toonShadowTint{0.72f, 0.76f, 0.86f};
        glm::vec3 ambientSky{0.78f, 0.86f, 1.0f};
        glm::vec3 ambientGround{0.62f, 0.56f, 0.55f};
        float ambientIntensity = 0.55f;
        Light key{{-0.304f, 0.391f, 0.869f}, {1.0f, 1.0f, 1.0f}, 2.3f};
        Light fill{{0.8f, 0.45f, -0.7f}, {0.60f, 0.76f, 1.0f}, 0.0f};
        float specular = 1.0f;
        float exposure = 0.0f;
        bool toneMapping = false;
        glm::vec3 background{0.005f, 0.006f, 0.008f};
    } lighting;

    struct Style {
        bool studioToon = false;
        bool faceMap = true;
        float faceSoftness = 0.02f;
        float toonMaps = 1.0f;
        float matcapStrength = 0.32f;
        float paletteStrength = 1.0f;
        float paletteMidpoint = 0.5f;
        float paletteShadowBand = 0.25f;
        float paletteSoftness = 0.05f;
        float toonSpecular = 0.10f;
        bool outline = true;
        float outlineWidth = 0.9f;
        glm::vec3 outlineColor{0.012f, 0.008f, 0.015f};
        float outlineTint = 0.55f;
        bool rim = true;
        glm::vec3 rimColor{0.76f, 0.86f, 1.0f};
        float rimStrength = 0.13f;
        float rimPower = 3.0f;
        float rimDepthPixels = 3.0f;
        float rimDepthThreshold = 0.009f;
    } style;

    struct Occlusion {
        bool enabled = true;
        int samples = 24;
        float scale = 0.5f;
        float radius = 0.18f;
        float bias = 0.008f;
        float strength = 1.35f;
        float power = 1.2f;
        int blurRadius = 2;
        float depthSharpness = 12.0f;
        float normalSharpness = 8.0f;
    } ao;

    struct Shadows {
        bool enabled = true;
        int resolution = 2048;
        float strength = 0.85f;
        float bias = 0.0004f;
        float slopeBias = 0.002f;
        int filterRadius = 1;
        float filterSpacing = 1.0f;
        float padding = 1.35f;
        bool blendedCasters = false;
        float blendCutoff = 0.65f;
    } shadows;

    struct Antialiasing {
        int msaa = 4;
        bool fxaa = false;
        float fxaaContrast = 0.125f;
        float fxaaMinimum = 0.04f;
        float fxaaStrength = 1.0f;
        float fxaaSpan = 8.0f;
    } aa;

    struct Floor {
        bool enabled = false;
        bool shadowOnly = true;
        float contactStrength = 0.55f;
        float castStrength = 0.22f;
        glm::vec3 color{0.044f, 0.056f, 0.074f};
        float radius = 3.0f;
        float offset = 0.015f;
        float fadeStart = 0.45f;
        float roughness = 0.95f;
    } floor;

    HairMotionSettings hair;
    bool vsync = true;
};

[[nodiscard]] RenderSettings readRenderSettings(std::istream& stream);
void writeRenderSettings(std::ostream& stream, const RenderSettings& settings);
[[nodiscard]] RenderSettings loadRenderSettings(const std::filesystem::path& file, bool optional = false);
void saveRenderSettings(const std::filesystem::path& file, const RenderSettings& settings);

} // namespace waifu
