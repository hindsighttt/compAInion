#include "renderer.hpp"

#include "avatar.hpp"
#include "embedded_shaders.hpp"
#include "render_settings.hpp"

#include <glad/gl.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace waifu {
namespace {

enum class GlKind { Texture, Framebuffer, Renderbuffer, VertexArray, Buffer, Sampler };

template<GlKind Kind>
struct GlObject {
    GLuint id{};
    GlObject() {
        if constexpr (Kind == GlKind::Texture) glGenTextures(1, &id);
        if constexpr (Kind == GlKind::Framebuffer) glGenFramebuffers(1, &id);
        if constexpr (Kind == GlKind::Renderbuffer) glGenRenderbuffers(1, &id);
        if constexpr (Kind == GlKind::VertexArray) glGenVertexArrays(1, &id);
        if constexpr (Kind == GlKind::Buffer) glGenBuffers(1, &id);
        if constexpr (Kind == GlKind::Sampler) glGenSamplers(1, &id);
    }
    ~GlObject() {
        if constexpr (Kind == GlKind::Texture) glDeleteTextures(1, &id);
        if constexpr (Kind == GlKind::Framebuffer) glDeleteFramebuffers(1, &id);
        if constexpr (Kind == GlKind::Renderbuffer) glDeleteRenderbuffers(1, &id);
        if constexpr (Kind == GlKind::VertexArray) glDeleteVertexArrays(1, &id);
        if constexpr (Kind == GlKind::Buffer) glDeleteBuffers(1, &id);
        if constexpr (Kind == GlKind::Sampler) glDeleteSamplers(1, &id);
    }
    GlObject(const GlObject&) = delete;
    GlObject& operator=(const GlObject&) = delete;
};

using Texture = GlObject<GlKind::Texture>;
using Framebuffer = GlObject<GlKind::Framebuffer>;
using Renderbuffer = GlObject<GlKind::Renderbuffer>;
using VertexArray = GlObject<GlKind::VertexArray>;
using Buffer = GlObject<GlKind::Buffer>;
using Sampler = GlObject<GlKind::Sampler>;

using ShaderSources = std::map<std::string_view, std::string>;

ShaderSources readShaderSources(const std::filesystem::path& directory) {
    ShaderSources sources;
    for (const auto& entry : embeddedShaders) {
        const auto name = entry.first;
        std::ifstream file;
        file.exceptions(std::ios::badbit | std::ios::failbit);
        try {
            file.open(directory / name, std::ios::binary);
            std::string source((std::istreambuf_iterator<char>(file)), {});
            if (source.starts_with("\xef\xbb\xbf")) source.erase(0, 3);
            sources.emplace(name, std::move(source));
        } catch (const std::ios_base::failure&) {
            throw std::runtime_error("Could not read " + std::string(name));
        }
    }
    return sources;
}

std::string fragmentSource(const ShaderSources& sources, std::string_view name, std::string_view shared) {
    if (shared.empty()) return sources.at(name);
    return sources.at(shared) + "\n#line 1 1\n" + sources.at(name);
}

GLuint compile(GLenum stage, const char* source, std::string_view name) {
    const auto shader = glCreateShader(stage);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint success{};
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
    if (success) return shader;
    std::array<char, 4096> log{};
    glGetShaderInfoLog(shader, static_cast<GLsizei>(log.size()), nullptr, log.data());
    glDeleteShader(shader);
    throw std::runtime_error(std::string(name) + " shader compilation failed: " + log.data());
}

class Program {
public:
    Program(const ShaderSources& sources, std::string_view vertex, std::string_view fragment,
            std::string_view shared = {}) : id_(glCreateProgram()) {
        try {
            const auto fragmentText = fragmentSource(sources, fragment, shared);
            std::string fragmentName(fragment);
            if (!shared.empty()) {
                fragmentName = "0 = " + std::string(shared) + ", 1 = " + fragmentName;
            }
            const auto attach = [&](GLenum stage, const std::string& source, std::string_view name) {
                const auto shader = compile(stage, source.c_str(), name);
                glAttachShader(id_, shader);
                glDeleteShader(shader);
            };
            attach(GL_VERTEX_SHADER, sources.at(vertex), vertex);
            attach(GL_FRAGMENT_SHADER, fragmentText, fragmentName);
            glLinkProgram(id_);
            GLint success{};
            glGetProgramiv(id_, GL_LINK_STATUS, &success);
            if (!success) {
                std::array<char, 4096> log{};
                glGetProgramInfoLog(id_, static_cast<GLsizei>(log.size()), nullptr, log.data());
                throw std::runtime_error(std::string(vertex) + " + " + std::string(fragment) +
                                         " linking failed: " + log.data());
            }
        } catch (...) {
            glDeleteProgram(id_);
            throw;
        }
    }
    ~Program() { glDeleteProgram(id_); }
    Program(const Program&) = delete;
    Program& operator=(const Program&) = delete;

    void use() const { glUseProgram(id_); }
    GLint location(const char* name) const {
        const auto [where, added] = uniforms_.try_emplace(name);
        if (added) where->second = glGetUniformLocation(id_, name);
        return where->second;
    }
    void set(const char* name, int value) const { glUniform1i(location(name), value); }
    void set(const char* name, float value) const { glUniform1f(location(name), value); }
    void set(const char* name, glm::vec2 value) const { glUniform2fv(location(name), 1, glm::value_ptr(value)); }
    void set(const char* name, glm::vec3 value) const { glUniform3fv(location(name), 1, glm::value_ptr(value)); }
    void set(const char* name, glm::vec4 value) const { glUniform4fv(location(name), 1, glm::value_ptr(value)); }
    void set(const char* name, const glm::mat3& value) const {
        glUniformMatrix3fv(location(name), 1, GL_FALSE, glm::value_ptr(value));
    }
    void set(const char* name, const glm::mat4& value) const {
        glUniformMatrix4fv(location(name), 1, GL_FALSE, glm::value_ptr(value));
    }

private:
    GLuint id_;
    // All uniform names are string literals owned by the program.
    mutable std::unordered_map<std::string_view, GLint> uniforms_;
};

struct GeometryProgram {
    Program shader;
    MeshUniforms mesh;

    GeometryProgram(const ShaderSources& sources, std::string_view fragment)
        : shader(sources, "avatar.vert", fragment, "mesh_inputs.glsl"),
          mesh{shader.location("model"), shader.location("skinOffset"), shader.location("baseColor"),
               shader.location("alphaMode"), shader.location("alphaCutoff"), shader.location("unlit"),
               shader.location("metallicRoughness"), shader.location("isFloor"), shader.location("normalScale"),
               shader.location("occlusionStrength"), shader.location("toonData"), shader.location("hasPalette"),
               shader.location("faceBasis"), shader.location("paletteOffset"), shader.location("eyeLayer")} {
        shader.use();
        shader.set("baseTexture", 0);
        shader.set("jointMatrices", 1);
        shader.set("materialTexture", 2);
        shader.set("shadowMap", 3);
        shader.set("aoMap", 4);
        shader.set("normalMap", 5);
        shader.set("occlusionMap", 6);
        shader.set("matcapAtlas", 7);
        shader.set("rimDepth", 8);
        shader.set("toonPalette", 9);
    }
};

struct ShaderPrograms {
    GeometryProgram lit, normals, shadowMap, outline;
    Program occlusion, blur, composite;

    explicit ShaderPrograms(const ShaderSources& sources)
        : lit(sources, "lighting.frag"), normals(sources, "normals.frag"),
          shadowMap(sources, "shadow.frag"), outline(sources, "outline.frag"),
          occlusion(sources, "fullscreen.vert", "ao.frag", "screen_inputs.glsl"),
          blur(sources, "fullscreen.vert", "ao_blur.frag", "screen_inputs.glsl"),
          composite(sources, "fullscreen.vert", "composite.frag") {
        for (const Program* program : {&occlusion, &blur}) {
            program->use();
            program->set("sceneDepth", 0);
            program->set("sceneNormals", 1);
        }
        blur.set("sourceAo", 2);
        composite.use();
        composite.set("sceneColor", 0);
        composite.set("debugTexture", 1);
    }
};

void bindTexture(int unit, GLuint texture) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture);
}

void allocateTexture(GLuint id, glm::ivec2 size, GLint internal, GLenum format, GLenum type, GLint filter) {
    bindTexture(0, id);
    glTexImage2D(GL_TEXTURE_2D, 0, internal, size.x, size.y, 0, format, type, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

void attachTexture(GLenum attachment, GLuint id) {
    glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, id, 0);
}

void checkFramebuffer(const char* name) {
    const auto status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    const auto error = glGetError();
    if (status != GL_FRAMEBUFFER_COMPLETE || error != GL_NO_ERROR) {
        throw std::runtime_error(std::string(name) + " framebuffer is unavailable (status " +
                                 std::to_string(status) + ", GL error " + std::to_string(error) + ")");
    }
}

struct OverlayTarget {
    Framebuffer fbo;
    Texture color;
    glm::ivec2 size;
    // Pixel pack buffer for the readback, so the CPU can sleep while the GPU finishes the frame
    // instead of blocking inside glReadPixels.
    GLuint readback{};

    explicit OverlayTarget(glm::ivec2 dimensions) : size(dimensions) {
        allocateTexture(color.id, size, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo.id);
        attachTexture(GL_COLOR_ATTACHMENT0, color.id);
        checkFramebuffer("Desktop overlay");
        glGenBuffers(1, &readback);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, readback);
        glBufferData(GL_PIXEL_PACK_BUFFER, static_cast<GLsizeiptr>(size.x) * size.y * 4, nullptr, GL_STREAM_READ);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }
    ~OverlayTarget() { glDeleteBuffers(1, &readback); }
    OverlayTarget(const OverlayTarget&) = delete;
    OverlayTarget& operator=(const OverlayTarget&) = delete;
};

void attachRenderbuffer(GLenum attachment, GLuint id, glm::ivec2 size, GLenum format, int samples) {
    glBindRenderbuffer(GL_RENDERBUFFER, id);
    if (samples > 0) glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, format, size.x, size.y);
    else glRenderbufferStorage(GL_RENDERBUFFER, format, size.x, size.y);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, attachment, GL_RENDERBUFFER, id);
}

struct ColorTargets {
    Framebuffer resolved, multisample;
    Texture color;
    Renderbuffer colorMsaa, depth;
    glm::ivec2 size;
    int requestedSamples;
    int samples = 0;

    ColorTargets(glm::ivec2 dimensions, int requested, int maxSamples)
        : size(dimensions), requestedSamples(requested) {
        allocateTexture(color.id, size, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, GL_LINEAR);
        glBindFramebuffer(GL_FRAMEBUFFER, resolved.id);
        attachTexture(GL_COLOR_ATTACHMENT0, color.id);
        checkFramebuffer("Scene color");
        for (int candidate = requested; candidate >= 2; candidate /= 2) {
            if (candidate > maxSamples) continue;
            glBindFramebuffer(GL_FRAMEBUFFER, multisample.id);
            attachRenderbuffer(GL_COLOR_ATTACHMENT0, colorMsaa.id, size, GL_RGBA16F, candidate);
            GLint actual{};
            glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &actual);
            attachRenderbuffer(GL_DEPTH_ATTACHMENT, depth.id, size, GL_DEPTH_COMPONENT24, actual);
            const auto status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
            const auto error = glGetError();
            if (actual > 0 && status == GL_FRAMEBUFFER_COMPLETE && error == GL_NO_ERROR) {
                samples = actual;
                return;
            }
            while (glGetError() != GL_NO_ERROR) {}
        }
        glBindFramebuffer(GL_FRAMEBUFFER, resolved.id);
        attachRenderbuffer(GL_DEPTH_ATTACHMENT, depth.id, size, GL_DEPTH_COMPONENT24, 0);
        checkFramebuffer("Single-sample scene");
    }

    GLuint drawTarget() const { return samples ? multisample.id : resolved.id; }

    void resolve() const {
        if (!samples) return;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, multisample.id);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolved.id);
        glBlitFramebuffer(0, 0, size.x, size.y, 0, 0, size.x, size.y, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
};

struct GeometryTargets {
    Framebuffer fbo;
    Texture normal, depth;
    glm::ivec2 size;

    explicit GeometryTargets(glm::ivec2 dimensions) : size(dimensions) {
        allocateTexture(normal.id, size, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, GL_NEAREST);
        allocateTexture(depth.id, size, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo.id);
        attachTexture(GL_COLOR_ATTACHMENT0, normal.id);
        attachTexture(GL_DEPTH_ATTACHMENT, depth.id);
        checkFramebuffer("Normals and depth");
    }
};

struct OcclusionTargets {
    std::array<Framebuffer, 2> fbos;
    std::array<Texture, 2> maps;
    glm::ivec2 size;

    explicit OcclusionTargets(glm::ivec2 dimensions) : size(dimensions) {
        for (std::size_t i = 0; i < maps.size(); ++i) {
            allocateTexture(maps[i].id, size, GL_R8, GL_RED, GL_UNSIGNED_BYTE, GL_LINEAR);
            glBindFramebuffer(GL_FRAMEBUFFER, fbos[i].id);
            attachTexture(GL_COLOR_ATTACHMENT0, maps[i].id);
            checkFramebuffer("Ambient occlusion");
        }
    }
};

struct ShadowTarget {
    Framebuffer fbo;
    Texture depth;
    int resolution;

    explicit ShadowTarget(int dimension) : resolution(dimension) {
        allocateTexture(depth.id, glm::ivec2(resolution), GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT,
                        GL_UNSIGNED_INT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo.id);
        attachTexture(GL_DEPTH_ATTACHMENT, depth.id);
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
        checkFramebuffer("Shadow map");
    }
};

void beginTarget(GLuint framebuffer, glm::ivec2 size, bool depth, glm::ivec2 origin = {}) {
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glViewport(origin.x, origin.y, size.x, size.y);
    if (depth) {
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
}

} // namespace

struct Renderer::Impl {
    const std::filesystem::path shaderDirectory;
    std::unique_ptr<ShaderPrograms> shaders;
    std::optional<ShaderSources> pendingShaders, attemptedShaders;
    std::chrono::steady_clock::time_point nextShaderPoll{};
    std::vector<std::pair<std::filesystem::file_time_type, std::uintmax_t>> shaderStamp;
    std::string shaderStatus, shaderError;
    VertexArray fullscreenVao, floorVao;
    Buffer floorVertices;
    Sampler shadowSampler;
    struct DrawTargets {
        std::unique_ptr<ColorTargets> color;
        std::unique_ptr<GeometryTargets> geometry;
        std::unique_ptr<OcclusionTargets> ao;
    };
    DrawTargets studioTargets, overlayTargets;
    std::unique_ptr<ShadowTarget> shadow;
    std::unique_ptr<OverlayTarget> overlay;
    GLint renderLimit{}, textureLimit{}, maxSamples{};
    int shadowUsed{};
    int samplesUsed{};

    explicit Impl(std::filesystem::path directory)
        : shaderDirectory(directory.empty() ? std::filesystem::path(shaderWorkspace)
                                            : std::filesystem::absolute(directory)) {
        updateShaders(true);
        if (!shaders) {
            ShaderSources fallback;
            for (const auto& [name, source] : embeddedShaders) fallback.emplace(name, source);
            shaders = std::make_unique<ShaderPrograms>(fallback);
            glUseProgram(0);
            shaderStatus = "Using built-in shaders";
        }
        glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &renderLimit);
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &textureLimit);
        renderLimit = std::min(renderLimit, textureLimit);
        glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
        glSamplerParameteri(shadowSampler.id, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glSamplerParameteri(shadowSampler.id, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
        glSamplerParameteri(shadowSampler.id, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glSamplerParameteri(shadowSampler.id, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri(shadowSampler.id, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
        glSamplerParameteri(shadowSampler.id, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
        const std::array<float, 4> border{1.0f, 1.0f, 1.0f, 1.0f};
        glSamplerParameterfv(shadowSampler.id, GL_TEXTURE_BORDER_COLOR, border.data());

        const std::array<float, 18> plane{-1, 0, -1, -1, 0, 1, 1, 0, 1,
                                        -1, 0, -1, 1, 0, 1, 1, 0, -1};
        glBindVertexArray(floorVao.id);
        glBindBuffer(GL_ARRAY_BUFFER, floorVertices.id);
        glBufferData(GL_ARRAY_BUFFER, sizeof(plane), plane.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, nullptr);
        glBindVertexArray(0);
    }

    void updateShaders(bool force) {
        const auto now = std::chrono::steady_clock::now();
        if (!force && now < nextShaderPoll) return;
        nextShaderPoll = now + std::chrono::milliseconds(250);
        // Reading every shader four times a second is wasted work when nothing changed. Compare modification
        // times and sizes first; read again only on a change or while an edit is still settling.
        try {
            std::vector<std::pair<std::filesystem::file_time_type, std::uintmax_t>> stamp;
            for (const auto& entry : embeddedShaders) {
                const auto path = shaderDirectory / entry.first;
                stamp.emplace_back(std::filesystem::last_write_time(path), std::filesystem::file_size(path));
            }
            if (!force && !pendingShaders && attemptedShaders && stamp == shaderStamp) return;
            shaderStamp = std::move(stamp);
        } catch (const std::filesystem::filesystem_error&) {
            shaderStamp.clear(); // Let the full read below report the missing file.
        }
        bool sourcesRead = false;
        try {
            auto sources = readShaderSources(shaderDirectory);
            sourcesRead = true;
            if (!force && attemptedShaders == sources) {
                pendingShaders.reset();
                return;
            }
            // Give editor saves a second poll to settle before compiling the full set.
            if (!force && pendingShaders != sources) {
                pendingShaders = std::move(sources);
                return;
            }
            pendingShaders.reset();
            attemptedShaders = std::move(sources);
            auto replacement = std::make_unique<ShaderPrograms>(*attemptedShaders);
            glUseProgram(0);
            shaders = std::move(replacement);
            shaderStatus = "Live shaders loaded";
            shaderError.clear();
            std::clog << shaderStatus << " from " << shaderDirectory << '\n';
        } catch (const std::exception& error) {
            if (!sourcesRead) {
                pendingShaders.reset();
                attemptedShaders.reset();
            }
            glUseProgram(0);
            if (shaderError != error.what() || force) {
                shaderError = error.what();
                std::cerr << "Shader reload rejected in " << shaderDirectory << '\n' << shaderError << '\n';
            }
        }
    }

    void fullscreen() const {
        glDisable(GL_CULL_FACE);
        glBindVertexArray(fullscreenVao.id);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    void drawFloor(const GeometryProgram& program, const glm::mat4& transform, const RenderSettings::Floor& floor) const {
        if (!floor.enabled) return;
        glDisable(GL_CULL_FACE);
        glBindVertexArray(floorVao.id);
        glVertexAttrib3f(1, 0.0f, 1.0f, 0.0f);
        program.shader.set("model", transform);
        program.shader.set("skinOffset", -1);
        program.shader.set("isFloor", 1);
        program.shader.set("alphaMode", 0);
        program.shader.set("unlit", 0);
        program.shader.set("baseColor", glm::vec4(floor.color, 1.0f));
        program.shader.set("metallicRoughness", glm::vec2(0.0f, floor.roughness));
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }

    void draw(const Avatar& avatar, const SceneCamera& camera, glm::ivec2 viewport,
              const RenderSettings& settings, RenderView debugView, bool transparent = false, glm::ivec2 origin = {});
};

void Renderer::Impl::draw(const Avatar& avatar, const SceneCamera& camera, glm::ivec2 viewport,
                          const RenderSettings& settings, RenderView debugView, bool transparent, glm::ivec2 origin) {
    if (viewport.x <= 0 || viewport.y <= 0) return;
    const auto& [lit, normals, shadowMap, outline, occlusion, blur, composite] = *shaders;
    auto& [color, geometry, ao] = transparent ? overlayTargets : studioTargets;
    const auto size = glm::min(viewport, glm::ivec2(renderLimit));
    const auto& light = settings.lighting;
    const auto& sh = settings.shadows;
    const auto& occ = settings.ao;
    const auto& style = settings.style;
    const bool final = debugView == RenderView::Final;
    const bool useShadow = final && light.enabled && sh.enabled && sh.strength > 0.0f && light.key.intensity > 0.0f;
    const bool useAo = final && light.enabled && occ.enabled && occ.strength > 0.0f;
    const bool showShadow = useShadow || debugView == RenderView::ShadowMap;
    const bool showAo = useAo || debugView == RenderView::Occlusion;
    const bool useRimDepth = final && light.enabled && light.toon && style.rim &&
                             style.rimStrength > 0.0f && style.rimDepthPixels > 0.0f;
    const bool showGeometry = showAo || useRimDepth || debugView == RenderView::Normals || debugView == RenderView::Depth;

    const glm::mat4 viewProjection = camera.projection * camera.view;
    const glm::mat4 inverseProjection = glm::inverse(camera.projection);
    const auto bounds = avatar.bounds();
    const glm::vec3 center = (bounds.min + bounds.max) * 0.5f + avatar.groundMotion();
    const glm::vec3 floorPosition(center.x, bounds.min.y - camera.radius * settings.floor.offset, center.z);
    const glm::mat4 floorTransform = glm::translate(glm::mat4(1.0f), floorPosition) *
        glm::scale(glm::mat4(1.0f), glm::vec3(camera.radius * settings.floor.radius, 1.0f,
                                             camera.radius * settings.floor.radius));

    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glEnable(GL_MULTISAMPLE);
    glBindSampler(3, 0);
    const auto key = glm::normalize(light.key.direction);
    glm::mat4 lightViewProjection(1.0f);
    shadowUsed = 0;
    if (showShadow) {
        const int resolution = std::min(sh.resolution, textureLimit);
        if (!shadow || shadow->resolution != resolution) shadow = std::make_unique<ShadowTarget>(resolution);
        shadowUsed = resolution;
        const float span = camera.radius * sh.padding;
        const glm::vec3 up = std::abs(key.y) > 0.95f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
        const auto lightView = glm::lookAt(center + key * span * 2.0f, center, up);
        lightViewProjection = glm::ortho(-span, span, -span, span, span * 0.05f, span * 4.0f) * lightView;
        beginTarget(shadow->fbo.id, glm::ivec2(resolution), true);
        glClear(GL_DEPTH_BUFFER_BIT);
        shadowMap.shader.use();
        shadowMap.shader.set("viewProjection", lightViewProjection);
        shadowMap.shader.set("blendCutoff", sh.blendCutoff);
        avatar.draw(shadowMap.mesh, lightViewProjection, MeshPass::Shadow, sh.blendedCasters);
    }
    if (showGeometry) {
        if (!geometry || geometry->size != size) geometry = std::make_unique<GeometryTargets>(size);
        beginTarget(geometry->fbo.id, size, true);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        normals.shader.use();
        normals.shader.set("viewProjection", viewProjection);
        normals.shader.set("viewRotation", glm::mat3(camera.view));
        if (!transparent) drawFloor(normals, floorTransform, settings.floor);
        avatar.draw(normals.mesh, viewProjection, MeshPass::Opaque);
    }
    if (showAo) {
        const auto aoSize = glm::max(glm::ivec2(glm::vec2(size) * occ.scale), glm::ivec2(1));
        if (!ao || ao->size != aoSize) ao = std::make_unique<OcclusionTargets>(aoSize);
        beginTarget(ao->fbos[0].id, aoSize, false);
        bindTexture(0, geometry->depth.id);
        bindTexture(1, geometry->normal.id);
        occlusion.use();
        occlusion.set("inverseProjection", inverseProjection);
        occlusion.set("projection", camera.projection);
        occlusion.set("sampleCount", occ.samples);
        occlusion.set("radius", camera.radius * occ.radius);
        occlusion.set("bias", camera.radius * occ.bias);
        occlusion.set("strength", occ.strength);
        occlusion.set("power", occ.power);
        fullscreen();

        if (occ.blurRadius > 0) {
            blur.use();
            blur.set("inverseProjection", inverseProjection);
            blur.set("blurRadius", occ.blurRadius);
            blur.set("depthSharpness", occ.depthSharpness / (camera.radius * occ.radius));
            blur.set("normalSharpness", occ.normalSharpness);
            for (int pass = 0; pass < 2; ++pass) {
                beginTarget(ao->fbos[1 - pass].id, aoSize, false);
                bindTexture(2, ao->maps[pass].id);
                blur.set("stepUv", pass == 0 ? glm::vec2(1.0f / aoSize.x, 0.0f) : glm::vec2(0.0f, 1.0f / aoSize.y));
                fullscreen();
            }
        }
    }

    if (final) {
        if (!color || color->size != size || color->requestedSamples != settings.aa.msaa) {
            color = std::make_unique<ColorTargets>(size, settings.aa.msaa, maxSamples);
        }
        samplesUsed = color->samples;
        beginTarget(color->drawTarget(), size, true);
        if (transparent) glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        else glClearColor(light.background.r, light.background.g, light.background.b, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        lit.shader.use();
        lit.shader.set("viewProjection", viewProjection);
        lit.shader.set("camera", camera.eye);
        lit.shader.set("viewRotation", glm::mat3(camera.view));
        lit.shader.set("lightingEnabled", light.enabled);
        lit.shader.set("studioToon", style.studioToon);
        lit.shader.set("faceMapEnabled", style.faceMap);
        lit.shader.set("faceSoftness", style.faceSoftness);
        lit.shader.set("toonEnabled", light.toon);
        lit.shader.set("toonBands", light.toonBands);
        lit.shader.set("toonSoftness", light.toonSoftness);
        lit.shader.set("toonDiffuse", light.toonDiffuse);
        lit.shader.set("toonShadowTint", light.toonShadowTint);
        lit.shader.set("toonMapInfluence", style.toonMaps);
        lit.shader.set("matcapStrength", style.matcapStrength);
        lit.shader.set("paletteStrength", style.paletteStrength);
        lit.shader.set("paletteMidpoint", style.paletteMidpoint);
        lit.shader.set("paletteShadowBand", style.paletteShadowBand);
        lit.shader.set("paletteSoftness", style.paletteSoftness);
        lit.shader.set("toonSpecular", style.toonSpecular);
        lit.shader.set("rimColor", style.rimColor);
        lit.shader.set("rimStrength", style.rim ? style.rimStrength : 0.0f);
        lit.shader.set("rimPower", style.rimPower);
        lit.shader.set("rimDepthPixels", useRimDepth ? style.rimDepthPixels : 0.0f);
        lit.shader.set("rimDepthThreshold", camera.radius * style.rimDepthThreshold);
        lit.shader.set("inverseProjection", inverseProjection);
        lit.shader.set("ambientSky", light.ambientSky);
        lit.shader.set("ambientGround", light.ambientGround);
        lit.shader.set("ambientIntensity", light.ambientIntensity);
        lit.shader.set("keyDirection", key);
        lit.shader.set("keyColor", light.key.color * light.key.intensity);
        lit.shader.set("fillDirection", glm::normalize(light.fill.direction));
        lit.shader.set("fillColor", light.fill.color * light.fill.intensity);
        lit.shader.set("specularStrength", light.specular);
        lit.shader.set("useAo", useAo);
        lit.shader.set("inverseViewport", 1.0f / glm::vec2(size));
        lit.shader.set("useShadow", useShadow);
        lit.shader.set("lightViewProjection", lightViewProjection);
        lit.shader.set("shadowStrength", sh.strength);
        lit.shader.set("shadowBias", sh.bias);
        lit.shader.set("shadowSlopeBias", sh.slopeBias);
        lit.shader.set("shadowFilterRadius", sh.filterRadius);
        lit.shader.set("shadowStep", sh.filterSpacing / std::max(shadowUsed, 1));
        lit.shader.set("floorFadeStart", settings.floor.fadeStart);
        lit.shader.set("floorShadowOnly", settings.floor.shadowOnly);
        lit.shader.set("floorContactStrength", settings.floor.contactStrength);
        lit.shader.set("floorCastStrength", settings.floor.castStrength);
        lit.shader.set("background", light.background);
        bindTexture(3, useShadow ? shadow->depth.id : 0);
        glBindSampler(3, useShadow ? shadowSampler.id : 0);
        bindTexture(4, useAo ? ao->maps[0].id : 0);
        bindTexture(8, useRimDepth ? geometry->depth.id : 0);
        if (!transparent) drawFloor(lit, floorTransform, settings.floor);
        if (light.enabled && light.toon && style.outline && style.outlineWidth > 0.0f) {
            outline.shader.use();
            outline.shader.set("viewProjection", viewProjection);
            outline.shader.set("outlineViewport", glm::vec2(size));
            outline.shader.set("outlinePixels", style.outlineWidth);
            outline.shader.set("outlineColor", style.outlineColor);
            outline.shader.set("outlineTint", style.outlineTint);
            avatar.draw(outline.mesh, viewProjection, MeshPass::Outline);
            lit.shader.use();
        }
        avatar.draw(lit.mesh, viewProjection, MeshPass::Color);
        color->resolve();
    }

    beginTarget(transparent ? overlay->fbo.id : 0, viewport, false, origin);
    GLuint debugTexture = 0;
    switch (debugView) {
    case RenderView::Final: break;
    case RenderView::Occlusion: debugTexture = ao->maps[0].id; break;
    case RenderView::Normals: debugTexture = geometry->normal.id; break;
    case RenderView::Depth: debugTexture = geometry->depth.id; break;
    case RenderView::ShadowMap: debugTexture = shadow->depth.id; break;
    }
    composite.use();
    composite.set("debugView", static_cast<int>(debugView));
    composite.set("inverseProjection", inverseProjection);
    composite.set("depthBounds", glm::vec2(camera.distance - camera.radius, camera.distance + camera.radius * 2.0f));
    composite.set("texel", 1.0f / glm::vec2(size));
    composite.set("exposure", light.exposure);
    composite.set("toneMapping", light.toneMapping);
    composite.set("studioToneCurve", style.studioToon);
    composite.set("fxaaEnabled", settings.aa.fxaa && !transparent);
    composite.set("transparentBackground", transparent);
    composite.set("fxaaContrast", settings.aa.fxaaContrast);
    composite.set("fxaaMinimum", settings.aa.fxaaMinimum);
    composite.set("fxaaStrength", settings.aa.fxaaStrength);
    composite.set("fxaaSpan", settings.aa.fxaaSpan);
    bindTexture(0, final ? color->color.id : 0);
    bindTexture(1, debugTexture);
    fullscreen();
}

Renderer::Renderer(std::filesystem::path shaderDirectory)
    : impl_(std::make_unique<Impl>(std::move(shaderDirectory))) {}
Renderer::~Renderer() = default;

void Renderer::updateShaders(bool force) { impl_->updateShaders(force); }
const std::filesystem::path& Renderer::shaderDirectory() const { return impl_->shaderDirectory; }
const std::string& Renderer::shaderStatus() const { return impl_->shaderStatus; }
const std::string& Renderer::shaderError() const { return impl_->shaderError; }

void Renderer::draw(const Avatar& avatar, const SceneCamera& camera, int width, int height,
                    const RenderSettings& settings, RenderView view, glm::ivec2 origin) {
    impl_->draw(avatar, camera, {width, height}, settings, view, false, origin);
}

void Renderer::drawOverlay(const Avatar& avatar, const SceneCamera& camera, int width, int height,
                           const RenderSettings& settings, void* bgraPixels) {
    if (impl_->shaders->composite.location("transparentBackground") < 0) {
        throw std::runtime_error("Live mode requires transparentBackground support in composite.frag");
    }
    const glm::ivec2 size(width, height);
    if (!impl_->overlay || impl_->overlay->size != size) {
        impl_->overlay = std::make_unique<OverlayTarget>(size);
    }
    impl_->draw(avatar, camera, size, settings, RenderView::Final, true);
    // Same frame, same pixels as a direct glReadPixels: read into a buffer, fence, and sleep until the GPU is done.
    const auto bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, impl_->overlay->readback);
    glReadPixels(0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
    GLsync done = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();
    while (glClientWaitSync(done, 0, 0) == GL_TIMEOUT_EXPIRED) {
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    glDeleteSync(done);
    if (const auto* mapped = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, static_cast<GLsizeiptr>(bytes), GL_MAP_READ_BIT)) {
        std::memcpy(bgraPixels, mapped, bytes);
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    } else {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glReadPixels(0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, bgraPixels);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

int Renderer::actualSamples() const { return impl_->samplesUsed; }
int Renderer::actualShadowResolution() const { return impl_->shadowUsed; }

} // namespace waifu
