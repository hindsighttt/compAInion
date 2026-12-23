#include "avatar.hpp"
#include "cloth_physics.hpp"
#include "render_settings.hpp"

#include <glad/gl.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace waifu {
namespace {

constexpr std::array<std::string_view, 5> speechMorphNames{
    "Fac_Mth_AaTalk", "Fac_Mth_Ee", "Fac_Mth_Ii", "Fac_Mth_UuOo", "Fac_Mth_Uu"
};
// HeadAudio orders the five vowel visemes first, followed by consonants and silence.
// This rig has five speech shapes, so consonants use subtle variants of those shapes.
constexpr std::array<std::array<float, 5>, 15> mouthShapes{{
    {0.90f, 0, 0, 0, 0}, {0, 0.80f, 0, 0, 0}, {0, 0, 0.76f, 0, 0},
    {0, 0, 0, 0.85f, 0}, {0, 0, 0, 0, 0.85f},
    {0, 0, 0, 0, 0}, {0, 0, 0.26f, 0, 0}, {0.13f, 0.18f, 0, 0, 0},
    {0.23f, 0, 0.15f, 0, 0}, {0, 0, 0.14f, 0, 0},
    {0.29f, 0, 0, 0, 0}, {0.13f, 0, 0.19f, 0, 0}, {0, 0, 0, 0.24f, 0},
    {0, 0, 0.22f, 0, 0.22f}, {0, 0, 0, 0, 0}
}};

struct Vertex {
    glm::vec3 position{};
    glm::vec3 normal{};
    glm::vec2 uv{};
    glm::uvec4 joints{};
    glm::vec4 weights{};
    glm::vec4 color{1.0f};
    glm::vec2 materialUv{};
    glm::vec2 normalUv{}, occlusionUv{};
};

struct Primitive {
    GLuint vao{}, vbo{}, ebo{}, texture{}, materialTexture{};
    GLsizei count{};
    const cgltf_node* node{};
    glm::vec3 center{};
    glm::vec4 color{1.0f};
    glm::vec2 metallicRoughness{1.0f};
    GLuint normalTexture{}, occlusionTexture{};
    float normalScale{}, occlusionStrength{};
    int toonData{};
    int faceJoint = -1;
    int paletteOffset{};
    int alpha{};
    float cutoff{0.5f};
    bool doubleSided{}, unlit{};
    // A blended layer painted on the face (lashes, eyeshadow, brows) whose triangles overlap each other.
    bool layered{};
    // Each morph target lists only the vertices it moves, so blending skips untouched vertices.
    struct MorphTarget {
        std::vector<std::uint32_t> positionVertices, normalVertices;
        std::vector<glm::vec3> positionDeltas, normalDeltas;
    };
    std::vector<MorphTarget> morphTargets;
    // Morphed attributes live in their own small buffers; the rest of the vertex stays static.
    GLuint positionVbo{}, normalVbo{};
    std::vector<glm::vec3> basePositions, morphedPositions, baseNormals, morphedNormals;
    std::vector<float> appliedWeights;
    // Where the phone finds the same data: the glTF primitive, and per map (base, material, normal, occlusion)
    // the texture, coordinate set and KHR_texture_transform that upload() applied.
    const cgltf_primitive* source{};
    struct MapSource {
        int texture = -1;
        int set = 0;
        glm::vec2 offset{0.0f};
        glm::mat2 transform{1.0f};
    };
    std::array<MapSource, 4> maps{};
};

struct Transform {
    glm::vec3 translation{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};
};

// Channels of one clip usually share a single keyframe-time array. A KeySearch remembers the last
// upper_bound result for one array and time, so the search runs once per clip instead of once per channel.
struct KeySearch {
    const std::vector<float>* times{};
    float time{};
    std::size_t right{};

    std::size_t upperBound(const std::vector<float>& keys, float at) {
        if (times != &keys || time != at) {
            times = &keys;
            time = at;
            right = static_cast<std::size_t>(std::upper_bound(keys.begin(), keys.end(), at) - keys.begin());
        }
        return right;
    }
};

struct Channel {
    std::size_t node;
    cgltf_animation_path_type path;
    cgltf_interpolation_type interpolation;
    std::shared_ptr<const std::vector<float>> keyTimes; // Shared by channels that use the same accessor.
    std::vector<float> values;

    void sampleWeights(float time, std::vector<float>& weights, KeySearch& search) const {
        const auto& times = *keyTimes;
        const bool cubic = interpolation == cgltf_interpolation_type_cubic_spline;
        const auto value = [&](std::size_t key, std::size_t part, std::size_t index) {
            return values[(cubic ? 3 * key + part : key) * weights.size() + index];
        };
        const auto right = search.upperBound(times, time);
        if (right == 0 || right == times.size() || interpolation == cgltf_interpolation_type_step) {
            const auto key = right == 0 ? 0 : right - 1;
            for (std::size_t i = 0; i < weights.size(); ++i) weights[i] = value(key, 1, i);
            return;
        }
        const auto left = right - 1;
        const float span = times[right] - times[left];
        const float t = (time - times[left]) / span;
        const float t2 = t * t, t3 = t2 * t;
        for (std::size_t i = 0; i < weights.size(); ++i) {
            const float a = value(left, 1, i), b = value(right, 1, i);
            weights[i] = cubic
                ? (2 * t3 - 3 * t2 + 1) * a + (t3 - 2 * t2 + t) * span * value(left, 2, i)
                  + (-2 * t3 + 3 * t2) * b + (t3 - t2) * span * value(right, 0, i)
                : glm::mix(a, b, t);
        }
    }

    glm::vec4 sample(float time, KeySearch& search) const {
        const auto& times = *keyTimes;
        const bool rotation = path == cgltf_animation_path_type_rotation;
        const std::size_t width = rotation ? 4 : 3;
        const bool cubic = interpolation == cgltf_interpolation_type_cubic_spline;
        const auto value = [&](std::size_t key, std::size_t part) {
            const auto* data = values.data() + (cubic ? 3 * key + part : key) * width;
            return glm::vec4(data[0], data[1], data[2], rotation ? data[3] : 0.0f);
        };
        if (time <= times.front()) return value(0, 1);
        if (time >= times.back()) return value(times.size() - 1, 1);
        const auto right = search.upperBound(times, time);
        const auto left = right - 1;
        const auto a = value(left, 1);
        if (interpolation == cgltf_interpolation_type_step) return a;
        const auto b = value(right, 1);
        const float span = times[right] - times[left];
        const float t = (time - times[left]) / span;
        if (cubic) {
            const float t2 = t * t, t3 = t2 * t;
            return (2 * t3 - 3 * t2 + 1) * a + (t3 - 2 * t2 + t) * span * value(left, 2)
                 + (-2 * t3 + 3 * t2) * b + (t3 - t2) * span * value(right, 0);
        }
        if (rotation) {
            const auto q = glm::slerp(glm::quat(a.w, a.x, a.y, a.z),
                                      glm::quat(b.w, b.x, b.y, b.z), t);
            return {q.x, q.y, q.z, q.w};
        }
        return glm::mix(a, b, t);
    }
};

struct Clip {
    std::string name;
    float duration{};
    std::vector<Channel> channels;
    bool exactRig = false;
};

std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

cgltf_result readFile(const cgltf_memory_options*, const cgltf_file_options*, const char* path,
                      cgltf_size* size, void** data) {
    try {
        const std::string_view name(path);
        std::ifstream stream(std::filesystem::path(std::u8string(name.begin(), name.end())),
                             std::ios::binary | std::ios::ate);
        if (!stream) return cgltf_result_file_not_found;
        const auto length = stream.tellg();
        if (length < 0 || (*size && static_cast<cgltf_size>(length) < *size)) return cgltf_result_io_error;
        if (!*size) *size = static_cast<cgltf_size>(length);
        auto buffer = std::unique_ptr<void, decltype(&std::free)>(std::malloc(*size), std::free);
        if (!buffer) return cgltf_result_out_of_memory;
        stream.seekg(0);
        if (!stream.read(static_cast<char*>(buffer.get()), static_cast<std::streamsize>(*size))) {
            return cgltf_result_io_error;
        }
        *data = buffer.release();
        return cgltf_result_success;
    } catch (...) {
        return cgltf_result_io_error;
    }
}

void releaseFile(const cgltf_memory_options*, const cgltf_file_options*, void* data) {
    std::free(data);
}

void check(cgltf_result result, const char* action) {
    if (result != cgltf_result_success) {
        throw std::runtime_error(std::string(action) + " failed (cgltf error " + std::to_string(result) + ")");
    }
}

std::vector<float> unpack(const cgltf_accessor* accessor) {
    if (!accessor) return {};
    std::vector<float> data(accessor->count * cgltf_num_components(accessor->type));
    if (cgltf_accessor_unpack_floats(accessor, data.data(), data.size()) != data.size()) {
        throw std::runtime_error("Cannot decode glTF accessor");
    }
    return data;
}

const cgltf_accessor* attribute(const cgltf_primitive& primitive, cgltf_attribute_type type, int set = 0) {
    for (std::size_t i = 0; i < primitive.attributes_count; ++i) {
        const auto& item = primitive.attributes[i];
        if (item.type == type && item.index == set) return item.data;
    }
    return nullptr;
}

struct HairSpring {
    float tipDistance;
    float bendScale;
    glm::vec3 tip{};
    glm::vec3 velocity{};
    glm::vec3 lastTarget{};
    glm::mat3 lastBasis{1.0f};
    bool initialized = false;

    void apply(glm::mat4& world, float elapsed, const HairMotionSettings& settings, bool looped) {
        const glm::vec3 origin(world[3]);
        const glm::vec3 restOffset = glm::vec3(world[0]) * tipDistance;
        const glm::vec3 target = origin + restOffset;
        const glm::vec3 previousTarget = std::exchange(lastTarget, target);
        const glm::mat3 previousBasis = std::exchange(lastBasis, glm::mat3(world));
        if (!initialized || elapsed < 0.0f || elapsed > 0.15f) {
            tip = target;
            velocity = {};
            initialized = true;
            return;
        }

        if (looped) {
            // The pose jumped to the start of the clip: carry the bend and swing speed over to it.
            const auto turn = turnBetween(previousBasis, glm::mat3(world));
            tip = target + turn * (tip - previousTarget);
            velocity = turn * velocity;
        }

        // Integrate the damped spring exactly for a fixed target during this frame.
        const float angularFrequency = glm::two_pi<float>() * settings.frequency;
        const float decay = angularFrequency * settings.damping;
        const float oscillation = std::sqrt(angularFrequency * angularFrequency - decay * decay);
        const float envelope = std::exp(-decay * elapsed);
        const float cosine = std::cos(oscillation * elapsed);
        const float sine = std::sin(oscillation * elapsed);
        const glm::vec3 offset = tip - target;
        const glm::vec3 coefficient = (velocity + decay * offset) / oscillation;
        const glm::vec3 displacement = envelope * (offset * cosine + coefficient * sine);
        velocity = envelope * oscillation * (coefficient * cosine - offset * sine) - decay * displacement;

        const float length = glm::length(restOffset);
        // Snap below a small relative error to keep a stationary pose pixel-stable.
        const float settleDistance = length * 0.0001f;
        if (glm::length(displacement) <= settleDistance &&
            glm::length(velocity) <= settleDistance * angularFrequency) {
            tip = target;
            velocity = {};
            return;
        }
        const glm::vec3 desired = target + displacement - origin;
        const float desiredLength = glm::length(desired);
        if (length <= 1e-8f || desiredLength <= 1e-8f) {
            tip = target;
            velocity = {};
            return;
        }
        const glm::vec3 restDirection = restOffset / length;
        const glm::vec3 desiredDirection = desired / desiredLength;
        const glm::vec3 axis = glm::cross(restDirection, desiredDirection);
        const float axisLength = glm::length(axis);
        if (axisLength <= 1e-6f) {
            tip = target;
            return;
        }
        const float angle = std::atan2(axisLength, glm::dot(restDirection, desiredDirection));
        const float limit = glm::radians(settings.bendDegrees * bendScale);
        const glm::vec3 bendAxis = axis / axisLength;
        const auto rotation = glm::angleAxis(std::min(angle, limit), bendAxis);
        const glm::vec3 direction = rotation * restDirection;
        tip = origin + direction * length;
        // Discard stretch velocity and stop pushing outward against the cone limit.
        velocity -= direction * glm::dot(velocity, direction);
        if (angle > limit) {
            const auto outward = glm::cross(bendAxis, direction);
            velocity -= outward * std::max(0.0f, glm::dot(velocity, outward));
        }
        for (int column = 0; column < 3; ++column) world[column] = glm::vec4(rotation * glm::vec3(world[column]), 0.0f);
    }
};

} // namespace

struct Avatar::Impl {
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data{nullptr, cgltf_free};
    std::vector<Primitive> primitives;
    std::vector<std::array<GLuint, 2>> textures;
    std::vector<Transform> rest, local;
    std::vector<glm::mat4> world, inverseBind, joints;
    std::vector<glm::mat4> localMatrix;
    std::vector<std::optional<std::size_t>> parents;
    ClothRig cloth;
    std::vector<std::size_t> nodeOrder;
    std::vector<std::vector<float>> restWeights, morphWeights;
    std::vector<std::vector<float>> animatedWeights;
    struct PoseTransition {
        std::vector<Transform> local;
        std::vector<std::vector<float>> weights;
        float duration;
        float motion;
        float time = 0.0f;
    };
    std::optional<PoseTransition> transition;
    struct EmotionLayer {
        std::optional<std::size_t> face;
        float faceTime = 0.0f;  // Face clip is a blink; it rests on frame zero between blinks.
        float nextBlink = 2.0f;
        float target = 1.0f;
        // Critically damped spring, so expressions ease in and out without snapping.
        float weight = 0.0f, velocity = 0.0f;
    };
    std::vector<EmotionLayer> emotionLayers;
    std::uint32_t blinkSeed = 0x9e3779b9u;
    std::optional<std::size_t> transitionHead, transitionSpine;
    float transitionPhase = 0.0f;
    std::size_t speechNode{};
    std::array<std::size_t, speechMorphNames.size()> speechMorphs{};
    std::array<float, speechMorphNames.size()> speechWeights{};
    float speechBlend = 0.0f;
    bool hasSpeechMorphs = false;
    std::vector<int> skinOffsets;
    std::vector<Clip> clips;
    std::vector<std::optional<HairSpring>> hairSprings;
    std::size_t hairHead{};
    std::optional<std::size_t> followRoot;
    glm::vec3 restRootPosition{0.0f};
    Bounds bounds{glm::vec3(std::numeric_limits<float>::max()),
                  glm::vec3(std::numeric_limits<float>::lowest())};
    std::size_t triangles{};
    GLuint jointBuffer{}, jointTexture{}, white{}, matcap{}, palette{};
    int matcapIndex = -1, paletteIndex = -1;

    ~Impl() {
        for (const auto& primitive : primitives) {
            glDeleteVertexArrays(1, &primitive.vao);
            glDeleteBuffers(1, &primitive.vbo);
            glDeleteBuffers(1, &primitive.positionVbo);
            glDeleteBuffers(1, &primitive.normalVbo);
            glDeleteBuffers(1, &primitive.ebo);
        }
        for (const auto& formats : textures) glDeleteTextures(2, formats.data());
        glDeleteTextures(1, &white);
        glDeleteTextures(1, &jointTexture);
        glDeleteBuffers(1, &jointBuffer);
    }

    std::size_t nodeIndex(const cgltf_node* node) const {
        return static_cast<std::size_t>(node - data->nodes);
    }

    void orderNodes(const cgltf_node& node) {
        nodeOrder.push_back(nodeIndex(&node));
        for (std::size_t i = 0; i < node.children_count; ++i) orderNodes(*node.children[i]);
    }

    void findHairRig() {
        if (!data->nodes_count) return;
        const auto nameOf = [](const cgltf_node& node) -> std::string_view {
            return node.name ? node.name : "";
        };
        const auto* nodes = data->nodes;
        const auto* end = nodes + data->nodes_count;
        if (std::none_of(nodes, end, [&](const cgltf_node& node) {
                return node.skin && nameOf(node) == "Cissia_Hair";
            })) return;
        const auto* head = std::find_if(nodes, end, [&](const cgltf_node& node) {
            return nameOf(node) == "Bip001 Head";
        });
        if (head == end) return;
        hairHead = nodeIndex(head);
        hairSprings.resize(data->nodes_count);
        bool found = false;
        for (const auto i : nodeOrder) {
            const auto& node = nodes[i];
            const auto name = nameOf(node);
            if (!name.starts_with("Ctr_") || name.find("Hair") == std::string_view::npos || node.has_matrix) continue;
            const auto* ancestor = node.parent;
            while (ancestor && ancestor != head) ancestor = ancestor->parent;
            if (!ancestor) continue;
            // Cissia's strand bones point along local +X. Terminal joints use their own segment length.
            float distance = 0.0f;
            for (std::size_t c = 0; c < node.children_count; ++c) {
                const auto* child = node.children[c];
                distance = std::max(distance, rest[nodeIndex(child)].translation.x);
            }
            if (distance <= 0.0f) distance = glm::length(rest[i].translation) * 0.75f;
            if (distance <= 0.0f) continue;
            const float bend = name.starts_with("Ctr_F_Hair") ? 0.35f : 0.7f;
            hairSprings[i] = HairSpring{distance, node.parent == head ? bend * 0.75f : bend};
            found = true;
        }
        if (!found) hairSprings.clear();
    }

    void findClothRig() {
        std::vector<ClothRig::Node> nodes(data->nodes_count);
        for (std::size_t i = 0; i < data->nodes_count; ++i) {
            const auto& node = data->nodes[i];
            if (node.parent) parents[i] = nodeIndex(node.parent);
            const auto& transform = rest[i];
            const glm::mat4 matrix = node.has_matrix ? glm::make_mat4(node.matrix) :
                glm::translate(glm::mat4(1.0f), transform.translation) *
                    glm::mat4_cast(transform.rotation) * glm::scale(glm::mat4(1.0f), transform.scale);
            nodes[i] = {node.name ? node.name : "", parents[i], matrix, !node.mesh && !node.has_matrix};
        }
        cloth.build(nodes, nodeOrder);
        if (!cloth.empty()) std::cout << "Cloth physics: " << cloth.jointCount() << " dynamic bones\n";
    }

    void updateMorphs() {
        for (auto& primitive : primitives) {
            if (primitive.morphTargets.empty()) continue;
            const auto& weights = morphWeights[nodeIndex(primitive.node)];
            if (weights == primitive.appliedWeights) continue;
            primitive.appliedWeights = weights;
            // Same additions in the same target order as a full pass. Zero deltas are skipped because adding
            // them changes nothing.
            primitive.morphedPositions = primitive.basePositions;
            primitive.morphedNormals = primitive.baseNormals;
            for (std::size_t j = 0; j < weights.size(); ++j) {
                if (weights[j] == 0.0f) continue;
                const auto& target = primitive.morphTargets[j];
                for (std::size_t k = 0; k < target.positionVertices.size(); ++k) {
                    primitive.morphedPositions[target.positionVertices[k]] += weights[j] * target.positionDeltas[k];
                }
                for (std::size_t k = 0; k < target.normalVertices.size(); ++k) {
                    primitive.morphedNormals[target.normalVertices[k]] += weights[j] * target.normalDeltas[k];
                }
            }
            const auto upload = [](GLuint buffer, const std::vector<glm::vec3>& values) {
                if (!buffer) return;
                const auto bytes = static_cast<GLsizeiptr>(values.size() * sizeof(glm::vec3));
                glBindBuffer(GL_ARRAY_BUFFER, buffer);
                // Orphan the old storage so the driver does not wait for the previous frame to finish drawing.
                glBufferData(GL_ARRAY_BUFFER, bytes, nullptr, GL_STREAM_DRAW);
                glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, values.data());
            };
            upload(primitive.positionVbo, primitive.morphedPositions);
            upload(primitive.normalVbo, primitive.morphedNormals);
        }
    }

    void bindSpeechMorphs(const cgltf_node& node, std::size_t index) {
        if (!node.mesh || !node.name) return;
        const std::string_view name(node.name);
        if (name != "Cissia_Face" && name != "Velina_Face" && name != "JaneDoe_Face" &&
            name != "Pheony_Face") return;
        const auto& mesh = *node.mesh;
        if (!mesh.target_names) return;
        const auto end = mesh.target_names + mesh.target_names_count;
        for (std::size_t i = 0; i < speechMorphNames.size(); ++i) {
            const auto match = std::find_if(mesh.target_names, end, [&](const char* name) {
                return name && speechMorphNames[i] == name;
            });
            if (match == end) return;
            speechMorphs[i] = static_cast<std::size_t>(match - mesh.target_names);
        }
        speechNode = index;
        hasSpeechMorphs = true;
    }

    void applyEmotion(const EmotionLayer& layer) {
        if (layer.face && *layer.face < clips.size() && layer.weight > 0.001f) {
            const auto& clip = clips[*layer.face];
            const float time = std::min(layer.faceTime, clip.duration);
            KeySearch search;
            for (const auto& channel : clip.channels) {
                if (channel.path != cgltf_animation_path_type_weights) continue;
                auto& weights = animatedWeights[channel.node];
                emotionScratch = weights;
                channel.sampleWeights(time, emotionScratch, search);
                for (std::size_t j = 0; j < weights.size(); ++j) {
                    weights[j] = std::lerp(weights[j], emotionScratch[j], layer.weight);
                }
            }
        }
    }
    std::vector<float> emotionScratch;

    float nextRandom() {
        blinkSeed = blinkSeed * 1664525u + 1013904223u;
        return static_cast<float>(blinkSeed >> 8) / static_cast<float>(1u << 24);
    }

    void updatePose(std::size_t clipIndex, float seconds, float elapsed = -1.0f, float previewTime = 0.0f,
                    const HairMotionSettings* hair = nullptr, bool looped = false) {
        // Cloth runs on every clip, including exact game rigs whose keys already carry the authored motion.
        const HairMotionSettings* motion = hair;
        const bool clothActive = motion && motion->cloth.enabled && !cloth.empty();
        local = rest;
        animatedWeights = restWeights;
        glm::quat transitionHeadRotation(1.0f, 0.0f, 0.0f, 0.0f);
        glm::quat transitionSpineRotation(1.0f, 0.0f, 0.0f, 0.0f);
        if (clipIndex < clips.size()) {
            const auto& clip = clips[clipIndex];
            if (clip.exactRig) hair = nullptr;
            const auto time = std::clamp(seconds, 0.0f, clip.duration);
            KeySearch search;
            for (const auto& channel : clip.channels) {
                if (channel.path == cgltf_animation_path_type_weights) {
                    channel.sampleWeights(time, animatedWeights[channel.node], search);
                    continue;
                }
                const auto value = channel.sample(time, search);
                auto& node = local[channel.node];
                switch (channel.path) {
                case cgltf_animation_path_type_translation: node.translation = glm::vec3(value); break;
                case cgltf_animation_path_type_scale: node.scale = glm::vec3(value); break;
                case cgltf_animation_path_type_rotation:
                    node.rotation = glm::normalize(glm::quat(value.w, value.x, value.y, value.z));
                    break;
                default: break;
                }
            }
        }

        if (transition) {
            const auto& source = *transition;
            if (elapsed < 0.0f || source.time >= source.duration) {
                transition.reset();
            } else {
                const float progress = source.time / source.duration;
                const float blend = progress * progress * progress *
                    (progress * (progress * 6.0f - 15.0f) + 10.0f);
                for (std::size_t i = 0; i < local.size(); ++i) {
                    local[i].translation = glm::mix(source.local[i].translation, local[i].translation, blend);
                    local[i].rotation = glm::normalize(glm::slerp(source.local[i].rotation, local[i].rotation, blend));
                    local[i].scale = glm::mix(source.local[i].scale, local[i].scale, blend);
                    for (std::size_t j = 0; j < animatedWeights[i].size(); ++j) {
                        animatedWeights[i][j] = std::lerp(source.weights[i][j], animatedWeights[i][j], blend);
                    }
                }
                if (source.motion > 0.0f) {
                    // Zero at both endpoints so the authored poses connect without a snap.
                    const float envelope = source.motion * (4.0f * blend * (1.0f - blend));
                    const float phase = glm::two_pi<float>() * source.time;
                    const float settle = std::sin(1.6f * phase + transitionPhase);
                    const float correction = std::sin(4.5f * phase + transitionPhase);
                    const float sway = std::sin(1.15f * phase - transitionPhase);
                    transitionHeadRotation = glm::quat(glm::radians(envelope * glm::vec3(
                        0.85f * settle + 0.23f * correction, 0.50f * sway, 0.32f * settle)));
                    transitionSpineRotation = glm::quat(glm::radians(envelope * glm::vec3(
                        0.25f * settle, 0.0f, -0.28f * sway)));
                }
                transition->time += elapsed;
            }
        }
        for (const auto& layer : emotionLayers) applyEmotion(layer);
        for (const auto i : nodeOrder) {
            const auto& node = data->nodes[i];
            const auto& transform = local[i];
            const auto parent = node.parent ? world[nodeIndex(node.parent)] : glm::mat4(1.0f);
            auto rotation = transform.rotation;
            if (i == transitionHead) rotation *= transitionHeadRotation;
            if (i == transitionSpine) rotation *= transitionSpineRotation;
            const glm::mat4 matrix = node.has_matrix ? glm::make_mat4(node.matrix) :
                glm::translate(glm::mat4(1.0f), transform.translation) *
                    glm::mat4_cast(rotation) * glm::scale(glm::mat4(1.0f), transform.scale);
            world[i] = parent * matrix;
            localMatrix[i] = matrix;
            const auto swayHead = hairSprings.empty() ? cloth.head() : std::optional<std::size_t>(hairHead);
            if (i == swayHead && motion && motion->preview && (hair || clothActive)) {
                const float phase = glm::two_pi<float>() * previewTime * 0.85f;
                const float amplitude = glm::radians(motion->previewDegrees);
                const auto yaw = glm::angleAxis(amplitude * std::sin(phase), glm::vec3(0, 1, 0));
                const auto tilt = glm::angleAxis(amplitude * 0.28f * std::sin(phase * 2.0f), glm::vec3(0, 0, 1));
                for (int column = 0; column < 3; ++column) {
                    world[i][column] = glm::vec4(yaw * tilt * glm::vec3(world[i][column]), 0.0f);
                }
            }
            if (hairSprings.empty()) continue;
            if (auto& spring = hairSprings[i]; spring) {
                if (!clothActive && hair && hair->enabled && hair->bendDegrees > 0.0f) spring->apply(world[i], elapsed, *hair, looped);
                else spring->initialized = false;
            }
        }
        if (clothActive) {
            const glm::vec3 groundShift = followRoot ? glm::vec3(world[*followRoot][3]) * glm::vec3(1.0f, 0.0f, 1.0f)
                                                     : glm::vec3(0.0f);
            cloth.simulate(world, localMatrix, parents, nodeOrder, elapsed, motion->cloth, groundShift, looped);
        }
        else cloth.reset();

        for (std::size_t i = 0; i < data->skins_count; ++i) {
            const auto& skin = data->skins[i];
            for (std::size_t j = 0; j < skin.joints_count; ++j) {
                const auto index = static_cast<std::size_t>(skinOffsets[i]) + j;
                joints[index] = world[nodeIndex(skin.joints[j])] * inverseBind[index];
            }
        }
        if (!joints.empty() && jointBuffer) {
            glBindBuffer(GL_TEXTURE_BUFFER, jointBuffer);
            glBufferSubData(GL_TEXTURE_BUFFER, 0,
                            static_cast<GLsizeiptr>(joints.size() * sizeof(glm::mat4)), joints.data());
        }
        morphWeights = animatedWeights;
        if (hasSpeechMorphs && speechBlend > 0.0f) {
            auto& weights = morphWeights[speechNode];
            for (std::size_t i = 0; i < speechMorphs.size(); ++i) {
                auto& weight = weights[speechMorphs[i]];
                weight = weight * (1.0f - speechBlend) + speechWeights[i];
            }
        }
        updateMorphs();
    }

    GLuint texture(const cgltf_texture* source, const std::filesystem::path& directory, bool srgb) {
        if (!source) return white;
        auto& handle = textures[static_cast<std::size_t>(source - data->textures)][srgb ? 1 : 0];
        if (handle) return handle;
        const auto* image = source->image;
        if (!image) throw std::runtime_error("Material texture requires PNG or JPEG");
        const std::uint8_t* bytes = nullptr;
        std::size_t length = 0;
        std::unique_ptr<void, decltype(&std::free)> storage(nullptr, std::free);
        if (image->buffer_view) {
            bytes = cgltf_buffer_view_data(image->buffer_view);
            length = image->buffer_view->size;
        } else if (image->uri) {
            std::string uri(image->uri);
            void* file = nullptr;
            if (uri.starts_with("data:")) {
                const auto marker = uri.find(";base64,");
                if (marker == std::string::npos) throw std::runtime_error("Image data URI requires base64");
                const auto encoded = std::string_view(uri).substr(marker + 8);
                if (encoded.empty() || encoded.size() % 4) throw std::runtime_error("Invalid base64 image");
                length = encoded.size() / 4 * 3;
                if (uri.ends_with("==")) length -= 2;
                else if (uri.ends_with('=')) --length;
                const cgltf_options options{};
                check(cgltf_load_buffer_base64(&options, length, encoded.data(), &file), "Decoding image data URI");
            } else {
                uri.resize(cgltf_decode_uri(uri.data()));
                const auto path = directory / std::filesystem::path(std::u8string(uri.begin(), uri.end()));
                check(readFile(nullptr, nullptr, utf8(path).c_str(), &length, &file), "Reading image");
            }
            storage.reset(file);
            bytes = static_cast<const std::uint8_t*>(file);
        }
        if (!bytes || length > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            throw std::runtime_error("Invalid glTF image buffer");
        }
        int width{}, height{}, channels{};
        const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
            stbi_load_from_memory(bytes, static_cast<int>(length), &width, &height, &channels, 4), stbi_image_free);
        if (!pixels) {
            const std::string reason = stbi_failure_reason() ? stbi_failure_reason() : "";
            if (reason == "outofmem") throw std::runtime_error("Not enough memory to load the character. Close some programs and try again.");
            throw std::runtime_error("Cannot decode material texture as PNG or JPEG (" + reason + ")");
        }
        GLint textureLimit{};
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &textureLimit);
        if (width > textureLimit || height > textureLimit) {
            throw std::runtime_error("Material texture exceeds this GPU's texture size limit");
        }
        glGenTextures(1, &handle);
        glBindTexture(GL_TEXTURE_2D, handle);
        glTexImage2D(GL_TEXTURE_2D, 0, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, width, height,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.get());
        const auto* sampler = source->sampler;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, sampler && sampler->min_filter ?
                        static_cast<GLint>(sampler->min_filter) : GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, sampler && sampler->mag_filter ?
                        static_cast<GLint>(sampler->mag_filter) : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, sampler ? static_cast<GLint>(sampler->wrap_s) : GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, sampler ? static_cast<GLint>(sampler->wrap_t) : GL_REPEAT);
        glGenerateMipmap(GL_TEXTURE_2D);
        return handle;
    }

    void upload(const cgltf_node& node, const cgltf_primitive& source, const std::filesystem::path& directory) {
        if (source.type != cgltf_primitive_type_triangles || source.has_draco_mesh_compression) {
            throw std::runtime_error("Export uncompressed triangle primitives for this viewer");
        }
        if (attribute(source, cgltf_attribute_type_joints, 1)) {
            throw std::runtime_error("This viewer supports up to four joint influences per vertex");
        }
        const auto* positions = attribute(source, cgltf_attribute_type_position);
        if (!positions || !positions->count || positions->type != cgltf_type_vec3 ||
            positions->count > static_cast<std::size_t>(std::numeric_limits<GLsizei>::max())) {
            throw std::runtime_error("Invalid or oversized position accessor");
        }
        auto& primitive = primitives.emplace_back();
        primitive.node = &node;
        primitive.source = &source;
        primitive.texture = white;
        primitive.materialTexture = white;
        primitive.normalTexture = white;
        primitive.occlusionTexture = white;
        // Default to a neutral dielectric for primitives without an assigned material.
        primitive.metallicRoughness = {0.0f, 1.0f};
        std::array<const cgltf_texture_view*, 4> maps{};
        if (const auto* material = source.material) {
            primitive.alpha = static_cast<int>(material->alpha_mode);
            primitive.cutoff = material->alpha_cutoff;
            primitive.doubleSided = material->double_sided;
            primitive.unlit = material->unlit;
            primitive.layered = material->alpha_mode == cgltf_alpha_mode_blend && material->name &&
                                std::string_view(material->name).find("Eyebrows") != std::string_view::npos;
            if (material->has_pbr_metallic_roughness) {
                const auto& pbr = material->pbr_metallic_roughness;
                primitive.color = glm::make_vec4(pbr.base_color_factor);
                primitive.metallicRoughness = {pbr.metallic_factor, pbr.roughness_factor};
                maps[0] = &pbr.base_color_texture;
                maps[1] = &pbr.metallic_roughness_texture;
                primitive.texture = texture(maps[0]->texture, directory, true);
                primitive.materialTexture = texture(maps[1]->texture, directory, false);
            }
            maps[2] = &material->normal_texture;
            maps[3] = &material->occlusion_texture;
            if (maps[2]->texture) {
                primitive.normalTexture = texture(maps[2]->texture, directory, false);
                primitive.normalScale = maps[2]->scale;
            }
            if (maps[3]->texture) {
                const auto* textureInfo = maps[3]->texture;
                primitive.occlusionTexture = texture(textureInfo, directory, false);
                primitive.occlusionStrength = maps[3]->scale;
                const std::string_view name(textureInfo->name ? textureInfo->name : "");
                if (name.starts_with("WaifuAI toon data v1/")) primitive.toonData = 1;
                if (name.starts_with("WaifuAI toon data v2/")) primitive.toonData = 2;
                if (name.starts_with("WaifuAI toon data v3/")) primitive.toonData = 5;
                if (name == "WaifuAI toon face map v1") primitive.toonData = 3;
                if (name == "WaifuAI toon eye palette v1") primitive.toonData = 4;
                const std::string_view materialName(material->name ? material->name : "");
                if (primitive.toonData == 2 && materialName == "MAT_Cissia_Hair_T_UI") primitive.paletteOffset = 15;
                if (primitive.toonData == 2 && materialName == "MAT_Cissia_Weapon_T_UI") primitive.paletteOffset = 15;
            }
        }
        const auto positionData = unpack(positions);
        const auto normalData = unpack(attribute(source, cgltf_attribute_type_normal));
        struct TextureCoordinates {
            std::vector<float> values;
            glm::vec2 offset{0.0f};
            glm::mat2 transform{1.0f};

            glm::vec2 at(std::size_t i) const {
                return values.empty() ? glm::vec2(0.0f) : offset + transform * glm::make_vec2(&values[i * 2]);
            }
        };
        std::array<TextureCoordinates, 4> uv;
        for (std::size_t i = 0; i < maps.size(); ++i) {
            const auto* map = maps[i];
            if (!map || !map->texture) continue;
            const auto& transform = map->transform;
            const int set = map->has_transform && transform.has_texcoord ? transform.texcoord : map->texcoord;
            uv[i].values = unpack(attribute(source, cgltf_attribute_type_texcoord, set));
            if (map->has_transform) {
                const float c = std::cos(transform.rotation), s = std::sin(transform.rotation);
                uv[i].offset = glm::make_vec2(transform.offset);
                uv[i].transform = {c * transform.scale[0], s * transform.scale[0],
                                   -s * transform.scale[1], c * transform.scale[1]};
            }
            primitive.maps[i] = {static_cast<int>(map->texture - data->textures), set, uv[i].offset, uv[i].transform};
        }
        const auto jointData = unpack(attribute(source, cgltf_attribute_type_joints));
        const auto weightData = unpack(attribute(source, cgltf_attribute_type_weights));
        const auto* colors = attribute(source, cgltf_attribute_type_color);
        // The second set names each part of the eye: its red value picks the part's tint and opacity in the palette.
        if (primitive.toonData == 4) {
            if (const auto* parts = attribute(source, cgltf_attribute_type_color, 1)) colors = parts;
        }
        const auto colorData = unpack(colors);
        const auto colorWidth = colors ? cgltf_num_components(colors->type) : 0;
        const auto count = positions->count;
        const auto checkSize = [count](const auto& values, std::size_t width) {
            if (!values.empty() && values.size() != count * width) throw std::runtime_error("Invalid vertex attribute");
        };
        checkSize(normalData, 3);
        for (const auto& coordinates : uv) checkSize(coordinates.values, 2);
        checkSize(jointData, 4);
        checkSize(weightData, 4);
        if (colors && colorWidth != 3 && colorWidth != 4) throw std::runtime_error("Invalid vertex color");
        checkSize(colorData, colorWidth);
        if (node.skin && (jointData.empty() || weightData.empty())) {
            throw std::runtime_error("Skinned mesh is missing joints or weights");
        }
        const int offset = node.skin ? skinOffsets[static_cast<std::size_t>(node.skin - data->skins)] : -1;
        if (primitive.toonData == 3 && node.skin) {
            for (std::size_t j = 0; j < node.skin->joints_count; ++j) {
                const char* name = node.skin->joints[j]->name;
                if (name && std::string_view(name) == "Bip001 Head") {
                    primitive.faceJoint = offset + static_cast<int>(j);
                    break;
                }
            }
        }
        const auto& nodeWorld = world[nodeIndex(&node)];
        std::vector<Vertex> vertices(count);
        Bounds primitiveBounds{glm::vec3(std::numeric_limits<float>::max()),
                               glm::vec3(std::numeric_limits<float>::lowest())};
        const bool includeInBounds = !node.extras.data ||
            std::string_view(node.extras.data) != "WaifuAI exclude from framing v1";
        for (std::size_t i = 0; i < count; ++i) {
            auto& vertex = vertices[i];
            vertex.position = glm::make_vec3(&positionData[i * 3]);
            if (!normalData.empty()) vertex.normal = glm::make_vec3(&normalData[i * 3]);
            vertex.uv = uv[0].at(i);
            vertex.materialUv = uv[1].at(i);
            vertex.normalUv = uv[2].at(i);
            vertex.occlusionUv = uv[3].at(i);
            if (colors) {
                vertex.color = glm::vec4(glm::make_vec3(&colorData[i * colorWidth]),
                                         colorWidth == 4 ? colorData[i * colorWidth + 3] : 1.0f);
            }
            glm::mat4 transform = nodeWorld;
            if (offset >= 0) {
                vertex.joints = glm::uvec4(glm::make_vec4(&jointData[i * 4]));
                vertex.weights = glm::make_vec4(&weightData[i * 4]);
                const float total = glm::dot(vertex.weights, glm::vec4(1.0f));
                if (total > 0.0f) {
                    transform = glm::mat4(0.0f);
                    vertex.weights /= total;
                    for (int weight = 0; weight < 4; ++weight) {
                        if (vertex.joints[weight] >= node.skin->joints_count) {
                            if (vertex.weights[weight] > 0.0f) throw std::runtime_error("Joint index is out of range");
                            vertex.joints[weight] = 0;
                        }
                        transform += joints[offset + vertex.joints[weight]] * vertex.weights[weight];
                    }
                }
            }
            if (includeInBounds) {
                const glm::vec3 point(transform * glm::vec4(vertex.position, 1.0f));
                bounds.min = glm::min(bounds.min, point);
                bounds.max = glm::max(bounds.max, point);
            }
            primitiveBounds.min = glm::min(primitiveBounds.min, vertex.position);
            primitiveBounds.max = glm::max(primitiveBounds.max, vertex.position);
        }
        primitive.center = (primitiveBounds.min + primitiveBounds.max) * 0.5f;
        if (source.targets_count) {
            if (source.targets_count != restWeights[nodeIndex(&node)].size()) {
                throw std::runtime_error("Morph target count differs across mesh primitives");
            }
            primitive.appliedWeights.resize(source.targets_count);
            bool hasNormalTargets = false;
            for (std::size_t i = 0; i < source.targets_count; ++i) {
                const auto& target = source.targets[i];
                std::vector<float> targetPositions, targetNormals;
                for (std::size_t j = 0; j < target.attributes_count; ++j) {
                    const auto& attr = target.attributes[j];
                    if (attr.type == cgltf_attribute_type_position) targetPositions = unpack(attr.data);
                    if (attr.type == cgltf_attribute_type_normal) targetNormals = unpack(attr.data);
                }
                checkSize(targetPositions, 3);
                checkSize(targetNormals, 3);
                auto& delta = primitive.morphTargets.emplace_back();
                const auto sparse = [](const std::vector<float>& values, auto& indices, auto& deltas) {
                    for (std::size_t v = 0; v < values.size() / 3; ++v) {
                        const auto change = glm::make_vec3(&values[v * 3]);
                        if (change == glm::vec3(0.0f)) continue;
                        indices.push_back(static_cast<std::uint32_t>(v));
                        deltas.push_back(change);
                    }
                };
                sparse(targetPositions, delta.positionVertices, delta.positionDeltas);
                sparse(targetNormals, delta.normalVertices, delta.normalDeltas);
                hasNormalTargets |= !delta.normalVertices.empty();
            }
            for (const auto& vertex : vertices) primitive.basePositions.push_back(vertex.position);
            if (hasNormalTargets) {
                for (const auto& vertex : vertices) primitive.baseNormals.push_back(vertex.normal);
            }
            primitive.morphedPositions = primitive.basePositions;
            primitive.morphedNormals = primitive.baseNormals;
        }
        const auto indexCount = source.indices ? source.indices->count : count;
        if (indexCount % 3 || indexCount > static_cast<std::size_t>(std::numeric_limits<GLsizei>::max())) {
            throw std::runtime_error("Invalid triangle index count");
        }
        primitive.count = static_cast<GLsizei>(indexCount);
        triangles += indexCount / 3;
        glGenVertexArrays(1, &primitive.vao);
        glBindVertexArray(primitive.vao);
        glGenBuffers(1, &primitive.vbo);
        glBindBuffer(GL_ARRAY_BUFFER, primitive.vbo);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
                     vertices.data(), GL_STATIC_DRAW);
        if (source.indices) {
            std::vector<std::uint32_t> indices(indexCount);
            if (cgltf_accessor_unpack_indices(source.indices, indices.data(), sizeof(std::uint32_t), indexCount)
                != indexCount) throw std::runtime_error("Cannot decode triangle indices (sparse indices are unsupported)");
            if (std::any_of(indices.begin(), indices.end(), [count](auto index) { return index >= count; })) {
                throw std::runtime_error("Triangle index is out of range");
            }
            glGenBuffers(1, &primitive.ebo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, primitive.ebo);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * sizeof(indices[0])),
                         indices.data(), GL_STATIC_DRAW);
        }
        const auto bindFloat = [](GLuint index, GLint components, std::size_t offsetBytes) {
            glEnableVertexAttribArray(index);
            glVertexAttribPointer(index, components, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                                  reinterpret_cast<const void*>(offsetBytes));
        };
        bindFloat(0, 3, offsetof(Vertex, position));
        bindFloat(1, 3, offsetof(Vertex, normal));
        bindFloat(2, 2, offsetof(Vertex, uv));
        glEnableVertexAttribArray(3);
        glVertexAttribIPointer(3, 4, GL_UNSIGNED_INT, sizeof(Vertex), reinterpret_cast<const void*>(offsetof(Vertex, joints)));
        bindFloat(4, 4, offsetof(Vertex, weights));
        bindFloat(5, 4, offsetof(Vertex, color));
        bindFloat(6, 2, offsetof(Vertex, materialUv));
        bindFloat(7, 2, offsetof(Vertex, normalUv));
        bindFloat(8, 2, offsetof(Vertex, occlusionUv));
        // Morphed meshes read position (and normal, if any target changes it) from their own buffers.
        const auto separate = [](GLuint& buffer, GLuint index, const std::vector<glm::vec3>& values) {
            if (values.empty()) return;
            glGenBuffers(1, &buffer);
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(values.size() * sizeof(glm::vec3)),
                         values.data(), GL_STREAM_DRAW);
            glVertexAttribPointer(index, 3, GL_FLOAT, GL_FALSE, sizeof(glm::vec3), nullptr);
        };
        separate(primitive.positionVbo, 0, primitive.basePositions);
        separate(primitive.normalVbo, 1, primitive.baseNormals);
        glBindVertexArray(0);
    }

    void loadNode(const cgltf_node& node, const std::filesystem::path& directory) {
        const std::string_view name = node.name ? node.name : "";
        // The grapefruit is split across these two meshes. Its animated bones still load.
        const bool grapefruit = name == "Cissia_Item_1" || name == "Cissia_Item_2";
        if (node.mesh && !grapefruit) {
            for (std::size_t i = 0; i < node.mesh->primitives_count; ++i) upload(node, node.mesh->primitives[i], directory);
        }
        for (std::size_t i = 0; i < node.children_count; ++i) loadNode(*node.children[i], directory);
    }

    void load(const std::filesystem::path& path);
    void draw(const MeshUniforms& uniforms, const glm::mat4& view, MeshPass pass, bool blendedCasters) const;
};

void Avatar::Impl::load(const std::filesystem::path& path) {
    glActiveTexture(GL_TEXTURE0);
    cgltf_options options{};
    options.file.read = readFile;
    options.file.release = releaseFile;
    cgltf_data* parsed = nullptr;
    const auto filename = utf8(path);
    check(cgltf_parse_file(&options, filename.c_str(), &parsed), "Reading model");
    data.reset(parsed);
    for (std::size_t i = 0; i < data->extensions_required_count; ++i) {
        const std::string_view extension(data->extensions_required[i]);
        if (extension != "KHR_materials_unlit" && extension != "KHR_texture_transform") {
            throw std::runtime_error(std::string("Unsupported required glTF extension: ") + extension.data());
        }
    }
    check(cgltf_load_buffers(&options, data.get(), filename.c_str()), "Loading geometry buffers");
    check(cgltf_validate(data.get()), "Validating model");

    rest.resize(data->nodes_count);
    world.resize(data->nodes_count);
    localMatrix.resize(data->nodes_count);
    parents.resize(data->nodes_count);
    restWeights.resize(data->nodes_count);
    for (std::size_t i = 0; i < data->nodes_count; ++i) {
        const auto& node = data->nodes[i];
        if (node.extras.data && std::string_view(node.extras.data) == "WaifuAI follow root v1") followRoot = i;
        if (node.name) {
            const std::string_view name(node.name);
            if (name == "Bip001 Head") transitionHead = i;
            if (name == "Bip001 Spine2") transitionSpine = i;
        }
        rest[i] = {glm::make_vec3(node.translation),
                   glm::quat(node.rotation[3], node.rotation[0], node.rotation[1], node.rotation[2]),
                   glm::make_vec3(node.scale)};
        if (node.mesh && node.mesh->primitives_count) {
            auto& weights = restWeights[i];
            weights.resize(node.mesh->primitives[0].targets_count);
            const auto* defaults = node.weights ? node.weights : node.mesh->weights;
            const auto count = node.weights ? node.weights_count : node.mesh->weights_count;
            if (defaults) std::copy_n(defaults, std::min(count, weights.size()), weights.begin());
            bindSpeechMorphs(node, i);
        }
        if (!node.parent) orderNodes(node);
    }
    findHairRig();
    findClothRig();
    GLint textureBufferLimit{};
    glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &textureBufferLimit);
    for (std::size_t i = 0; i < data->skins_count; ++i) {
        const auto& skin = data->skins[i];
        if (inverseBind.size() + skin.joints_count > static_cast<std::size_t>(textureBufferLimit / 4)) {
            throw std::runtime_error("Joint matrices exceed this GPU's texture buffer limit");
        }
        skinOffsets.push_back(static_cast<int>(inverseBind.size()));
        const auto matrices = unpack(skin.inverse_bind_matrices);
        if (!matrices.empty() && matrices.size() != skin.joints_count * 16) {
            throw std::runtime_error("Invalid inverse bind matrix accessor");
        }
        for (std::size_t j = 0; j < skin.joints_count; ++j) {
            inverseBind.push_back(matrices.empty() ? glm::mat4(1.0f) : glm::make_mat4(&matrices[j * 16]));
        }
    }
    joints.resize(inverseBind.size());
    updatePose(0, 0.0f);
    if (followRoot) restRootPosition = glm::vec3(world[*followRoot][3]);

    for (std::size_t i = 0; i < data->animations_count; ++i) {
        const auto& animation = data->animations[i];
        Clip clip{animation.name ? animation.name : "Animation " + std::to_string(i + 1), 0.0f, {}};
        clip.exactRig = animation.extras.data &&
                        std::string_view(animation.extras.data) == "WaifuAI exact rig v1";
        std::map<const cgltf_accessor*, std::shared_ptr<const std::vector<float>>> sharedTimes;
        for (std::size_t j = 0; j < animation.channels_count; ++j) {
            const auto& channel = animation.channels[j];
            if (!channel.target_node || channel.target_path == cgltf_animation_path_type_invalid) continue;
            const auto& sampler = *channel.sampler;
            auto& keyTimes = sharedTimes[sampler.input];
            if (!keyTimes) keyTimes = std::make_shared<const std::vector<float>>(unpack(sampler.input));
            Channel track{nodeIndex(channel.target_node), channel.target_path, sampler.interpolation,
                          keyTimes, unpack(sampler.output)};
            const auto& times = *track.keyTimes;
            const std::size_t width = track.path == cgltf_animation_path_type_weights ? restWeights[track.node].size()
                                     : track.path == cgltf_animation_path_type_rotation ? 4 : 3;
            const std::size_t elements = track.interpolation == cgltf_interpolation_type_cubic_spline ? 3 : 1;
            if (!width || times.empty() || track.values.size() != times.size() * width * elements ||
                times.front() < 0.0f || !std::isfinite(times.back()) ||
                std::adjacent_find(times.begin(), times.end(), std::greater_equal<float>{}) != times.end()) {
                throw std::runtime_error("Invalid animation sampler");
            }
            clip.duration = std::max(clip.duration, times.back());
            clip.channels.push_back(std::move(track));
        }
        if (!clip.channels.empty()) clips.push_back(std::move(clip));
    }

    const std::array<std::uint8_t, 4> whitePixel{255, 255, 255, 255};
    glGenTextures(1, &white);
    glBindTexture(GL_TEXTURE_2D, white);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB8_ALPHA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, whitePixel.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    textures.resize(data->textures_count);
    for (std::size_t i = 0; i < data->textures_count; ++i) {
        const auto& info = data->textures[i];
        const std::string_view name(info.name ? info.name : "");
        if (name == "WaifuAI matcap atlas v1") {
            matcap = texture(&info, path.parent_path(), true);
            matcapIndex = static_cast<int>(i);
        }
        if (name == "WaifuAI toon palette v1") {
            palette = texture(&info, path.parent_path(), false);
            paletteIndex = static_cast<int>(i);
        }
    }
    const auto* scene = data->scene ? data->scene : (data->scenes_count ? data->scenes : nullptr);
    if (scene) {
        for (std::size_t i = 0; i < scene->nodes_count; ++i) loadNode(*scene->nodes[i], path.parent_path());
    } else {
        for (std::size_t i = 0; i < data->nodes_count; ++i) {
            if (!data->nodes[i].parent) loadNode(data->nodes[i], path.parent_path());
        }
    }
    if (!triangles) throw std::runtime_error("Model has no drawable triangles");
    updateMorphs();

    glGenBuffers(1, &jointBuffer);
    glBindBuffer(GL_TEXTURE_BUFFER, jointBuffer);
    const glm::mat4 identity(1.0f);
    glBufferData(GL_TEXTURE_BUFFER, static_cast<GLsizeiptr>(std::max(joints.size(), std::size_t(1)) * sizeof(glm::mat4)),
                 joints.empty() ? &identity : joints.data(), GL_DYNAMIC_DRAW);
    glGenTextures(1, &jointTexture);
    glBindTexture(GL_TEXTURE_BUFFER, jointTexture);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, jointBuffer);

    if (glGetError() != GL_NO_ERROR) throw std::runtime_error("OpenGL failed to upload model resources");
}

void Avatar::Impl::draw(const MeshUniforms& uniforms, const glm::mat4& view, MeshPass pass, bool blendedCasters) const {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_BUFFER, jointTexture);
    glUniform1i(uniforms.floor, GL_FALSE);
    if (pass == MeshPass::Color) {
        glUniform1i(uniforms.hasPalette, palette != 0);
        glActiveTexture(GL_TEXTURE7);
        glBindTexture(GL_TEXTURE_2D, matcap ? matcap : white);
        glActiveTexture(GL_TEXTURE9);
        glBindTexture(GL_TEXTURE_2D, palette ? palette : white);
    }
    const bool outline = pass == MeshPass::Outline;
    if (outline) glCullFace(GL_FRONT);
    const auto render = [&](const Primitive& primitive, int alphaOverride = -1) {
        const auto& node = *primitive.node;
        const auto& transform = world[nodeIndex(&node)];
        const int offset = node.skin ? skinOffsets[static_cast<std::size_t>(node.skin - data->skins)] : -1;
        if (primitive.doubleSided && !outline) glDisable(GL_CULL_FACE);
        else glEnable(GL_CULL_FACE);
        glFrontFace(offset < 0 && glm::determinant(glm::mat3(transform)) < 0.0f ? GL_CW : GL_CCW);
        glUniformMatrix4fv(uniforms.model, 1, GL_FALSE, glm::value_ptr(transform));
        glUniform1i(uniforms.skinOffset, offset);
        glUniform4fv(uniforms.baseColor, 1, glm::value_ptr(primitive.color));
        // alphaOverride 1 cuts out everything under half opacity; it is how the depth pre-pass below tells
        // the opaque part of a layer from its soft edge. 2 blends a primitive its material calls opaque.
        glUniform1i(uniforms.alphaMode, alphaOverride >= 0 ? alphaOverride : primitive.alpha);
        glUniform1f(uniforms.alphaCutoff, alphaOverride >= 0 ? 0.5f : primitive.cutoff);
        glUniform1i(uniforms.unlit, primitive.unlit ? 1 : 0);
        if (pass == MeshPass::Color) {
            glUniform2fv(uniforms.metallicRoughness, 1, glm::value_ptr(primitive.metallicRoughness));
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, primitive.materialTexture);
            glUniform1f(uniforms.normalScale, primitive.normalScale);
            glUniform1f(uniforms.occlusionStrength, primitive.occlusionStrength);
            const bool needsMatcap = primitive.toonData == 1 || primitive.toonData == 2 || primitive.toonData == 5;
            glUniform1i(uniforms.toonData, needsMatcap && !matcap ? -primitive.toonData : primitive.toonData);
            glUniform1i(uniforms.paletteOffset, primitive.paletteOffset);
            if (primitive.toonData == 3) {
                const glm::mat3 basis(primitive.faceJoint >= 0 ? joints[primitive.faceJoint] : transform);
                glUniformMatrix3fv(uniforms.faceBasis, 1, GL_FALSE, glm::value_ptr(basis));
            }
            glActiveTexture(GL_TEXTURE5);
            glBindTexture(GL_TEXTURE_2D, primitive.normalTexture);
            glActiveTexture(GL_TEXTURE6);
            glBindTexture(GL_TEXTURE_2D, primitive.occlusionTexture);
        }
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, primitive.texture);
        glBindVertexArray(primitive.vao);
        if (primitive.ebo) glDrawElements(GL_TRIANGLES, primitive.count, GL_UNSIGNED_INT, nullptr);
        else glDrawArrays(GL_TRIANGLES, 0, primitive.count);
    };

    std::vector<const Primitive*> transparent, eyes;
    for (const auto& primitive : primitives) {
        if (pass == MeshPass::Color && primitive.toonData == 4) {
            eyes.push_back(&primitive);
        } else if (primitive.alpha != cgltf_alpha_mode_blend || (pass == MeshPass::Shadow && blendedCasters)) {
            render(primitive);
        } else if (pass == MeshPass::Color) {
            transparent.push_back(&primitive);
        }
    }
    if (!transparent.empty()) {
        const auto depth = [&](const Primitive* primitive) {
            const auto point = world[nodeIndex(primitive->node)] * glm::vec4(primitive->center, 1.0f);
            return (view * point).w;
        };
        std::stable_sort(transparent.begin(), transparent.end(),
                         [&](const auto* a, const auto* b) { return depth(a) > depth(b); });
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);
        for (const auto* primitive : transparent) {
            if (primitive->layered) {
                // Blending without depth stacks every overlapping triangle, so layers behind the front one show
                // through as jagged shards. Write the front layer's depth first, then blend only where it is.
                glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                glDepthMask(GL_TRUE);
                render(*primitive, 1);
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                glDepthMask(GL_FALSE);
                glDepthFunc(GL_LEQUAL);
                render(*primitive);
                glDepthFunc(GL_LESS);
            } else {
                render(*primitive);
            }
        }
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
    }
    if (!eyes.empty()) {
        // Painted over the white of the eye, which belongs to the lash layer above: the iris, the shadow the
        // lashes cast on it, then the highlight.
        glEnable(GL_BLEND);
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);
        for (const auto* primitive : eyes) {
            for (int layer = 1; layer <= 3; ++layer) {
                glUniform1i(uniforms.eyeLayer, layer);
                if (layer == 2) glBlendFuncSeparate(GL_DST_COLOR, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
                else glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                render(*primitive, 2);
            }
        }
        glUniform1i(uniforms.eyeLayer, 0);
        glDepthFunc(GL_LESS);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
    }
    if (outline) glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glBindVertexArray(0);
}

Avatar::Avatar(const std::filesystem::path& path) : impl_(std::make_unique<Impl>()) { impl_->load(path); }
Avatar::~Avatar() = default;
Bounds Avatar::bounds() const { return impl_->bounds; }
glm::vec3 Avatar::groundMotion() const {
    if (!impl_->followRoot) return glm::vec3(0.0f);
    return (glm::vec3(impl_->world[*impl_->followRoot][3]) - impl_->restRootPosition) * glm::vec3(1.0f, 0.0f, 1.0f);
}
namespace {
std::string lowerName(const cgltf_node& node) {
    std::string name = node.name ? node.name : "";
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name;
}
} // namespace

std::optional<glm::vec3> Avatar::head() const {
    const auto& impl = *impl_;
    for (const auto i : impl.nodeOrder) {
        const auto name = lowerName(impl.data->nodes[i]);
        // Such as "Bip001 Head", "J_Bip_C_Head" and "mixamorig:Head".
        if (name.ends_with("head") && !name.ends_with("forehead")) return glm::vec3(impl.world[i][3]);
    }
    return std::nullopt;
}
bool Avatar::facesBack() const {
    const auto& impl = *impl_;
    // How far forward the bones named after a part are from their parent, on average.
    const auto forward = [&](std::string_view part) {
        float sum = 0.0f;
        for (const auto i : impl.nodeOrder) {
            const auto& node = impl.data->nodes[i];
            const auto name = lowerName(node);
            if (node.mesh || !node.parent || name.find(part) == std::string::npos || name.find("brow") != std::string::npos) continue;
            sum += impl.world[i][3].z - impl.world[impl.nodeIndex(node.parent)][3].z;
        }
        return sum;
    };
    const float eyes = forward("eye");
    return (eyes != 0.0f ? eyes : forward("toe")) < 0.0f;
}
std::size_t Avatar::triangleCount() const { return impl_->triangles; }
std::size_t Avatar::clipCount() const { return impl_->clips.size(); }
std::string_view Avatar::clipName(std::size_t clip) const { return impl_->clips.at(clip).name; }
float Avatar::clipDuration(std::size_t clip) const { return impl_->clips.at(clip).duration; }
bool Avatar::hasHairMotion(std::size_t clip) const {
    if (!impl_->cloth.empty()) return true;
    return !impl_->hairSprings.empty() && (clip >= impl_->clips.size() || !impl_->clips[clip].exactRig);
}
bool Avatar::hasClothPhysics() const { return !impl_->cloth.empty(); }
bool Avatar::hasSpeechMorphs() const { return impl_->hasSpeechMorphs; }
void Avatar::setSpeechViseme(int viseme, float elapsed) {
    if (!impl_->hasSpeechMorphs) return;
    constexpr int silence = static_cast<int>(mouthShapes.size()) - 1;
    const auto index = std::clamp(viseme, 0, silence);
    const bool speaking = index != silence;
    const float amount = 1.0f - std::exp(-elapsed / (speaking ? 0.024f : 0.048f));
    impl_->speechBlend = std::lerp(impl_->speechBlend, speaking ? 1.0f : 0.0f, amount);
    if (!speaking && impl_->speechBlend < 0.002f) impl_->speechBlend = 0.0f;
    for (std::size_t i = 0; i < speechMorphNames.size(); ++i) {
        auto& weight = impl_->speechWeights[i];
        weight = impl_->speechBlend == 0.0f ? 0.0f : std::lerp(weight, mouthShapes[index][i], amount);
    }
}

void Avatar::beginPoseTransition(float duration, float motion) {
    impl_->transitionPhase = std::fmod(impl_->transitionPhase + 2.4f, glm::two_pi<float>());
    impl_->transition = Impl::PoseTransition{impl_->local, impl_->animatedWeights, duration,
                                            std::clamp(motion, 0.0f, 1.0f)};
}

void Avatar::setEmotion(std::optional<std::size_t> faceClip, float elapsed) {
    auto& impl = *impl_;
    auto& layers = impl.emotionLayers;
    const bool current = !layers.empty() && layers.back().target > 0.0f && layers.back().face == faceClip;
    if (!current) {
        for (auto& layer : layers) layer.target = 0.0f;
        if (faceClip) {
            if (layers.size() >= 3) layers.erase(layers.begin());
            layers.push_back({faceClip});
            layers.back().nextBlink = 1.5f + 2.5f * impl.nextRandom();
        }
    }
    const float step = std::clamp(elapsed, 0.0f, 0.1f);
    // Critically damped spring (no overshoot): smooth start, smooth stop. smoothTime is roughly the settle time.
    const auto spring = [step](float& value, float& velocity, float target, float smoothTime) {
        const float omega = 2.0f / smoothTime;
        const float x = omega * step;
        const float decay = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
        const float change = value - target;
        const float temp = (velocity + omega * change) * step;
        velocity = (velocity - omega * temp) * decay;
        value = target + (change + temp) * decay;
    };
    for (auto& layer : layers) {
        // A new expression forms in about a quarter second; an old one relaxes a little slower.
        spring(layer.weight, layer.velocity, layer.target, layer.target > 0.0f ? 0.25f : 0.35f);
        if (!layer.face || *layer.face >= impl.clips.size()) continue;
        if (layer.faceTime > 0.0f) {
            layer.faceTime += step;
            if (layer.faceTime >= impl.clips[*layer.face].duration) layer.faceTime = 0.0f;
        } else if ((layer.nextBlink -= step) <= 0.0f) {
            layer.faceTime = 1e-4f;
            layer.nextBlink = 2.2f + 3.0f * impl.nextRandom();
        }
    }
    std::erase_if(layers, [](const auto& layer) {
        return layer.target == 0.0f && layer.weight < 0.005f;
    });
}

void Avatar::pose(std::size_t clip, float seconds) { impl_->updatePose(clip, seconds); }
void Avatar::advancePose(std::size_t clip, float seconds, float elapsed, float previewTime,
                         const HairMotionSettings& hair, bool looped) {
    impl_->updatePose(clip, seconds, elapsed, previewTime, &hair, looped);
}
void Avatar::draw(const MeshUniforms& uniforms, const glm::mat4& viewProjection, MeshPass pass,
                  bool blendedCasters) const {
    impl_->draw(uniforms, viewProjection, pass, blendedCasters);
}

namespace {

// Nodes the pose carries a transform for: every node with a drawn primitive, in first-drawn order.
std::vector<std::size_t> drawnNodes(const std::vector<Primitive>& primitives, const cgltf_node* nodes) {
    std::vector<std::size_t> order;
    for (const auto& primitive : primitives) {
        const auto index = static_cast<std::size_t>(primitive.node - nodes);
        if (std::find(order.begin(), order.end(), index) == order.end()) order.push_back(index);
    }
    return order;
}

template<class T>
void append(std::vector<std::uint8_t>& out, const T& value) {
    const auto at = out.size();
    out.resize(at + sizeof(T));
    std::memcpy(out.data() + at, &value, sizeof(T));
}

} // namespace

std::string Avatar::remoteScene() const {
    const auto& impl = *impl_;
    const auto* nodes = impl.data->nodes;
    std::ostringstream json;
    json.precision(9);
    const auto vec = [&](const float* values, int count) {
        json << '[';
        for (int i = 0; i < count; ++i) json << (i ? "," : "") << values[i];
        json << ']';
    };
    json << "{\"format\":1,\"nodes\":" << impl.data->nodes_count << ",\"joints\":" << impl.joints.size()
         << ",\"skins\":[";
    for (std::size_t i = 0; i < impl.skinOffsets.size(); ++i) json << (i ? "," : "") << impl.skinOffsets[i];
    json << "],\"bounds\":";
    const std::array<float, 6> bounds{impl.bounds.min.x, impl.bounds.min.y, impl.bounds.min.z,
                                      impl.bounds.max.x, impl.bounds.max.y, impl.bounds.max.z};
    vec(bounds.data(), 6);
    json << ",\"meshNodes\":[";
    const auto drawn = drawnNodes(impl.primitives, nodes);
    for (std::size_t i = 0; i < drawn.size(); ++i) json << (i ? "," : "") << drawn[i];
    json << "],\"morphNodes\":[";
    bool first = true;
    for (std::size_t i = 0; i < impl.restWeights.size(); ++i) {
        if (impl.restWeights[i].empty()) continue;
        json << (first ? "" : ",") << '[' << i << ',' << impl.restWeights[i].size() << ']';
        first = false;
    }
    json << "],\"speech\":";
    if (impl.hasSpeechMorphs) {
        json << "{\"node\":" << impl.speechNode << ",\"targets\":[";
        for (std::size_t i = 0; i < impl.speechMorphs.size(); ++i) json << (i ? "," : "") << impl.speechMorphs[i];
        json << "]}";
    } else {
        json << "null";
    }
    json << ",\"matcap\":" << impl.matcapIndex << ",\"palette\":" << impl.paletteIndex << ",\"primitives\":[";
    for (std::size_t i = 0; i < impl.primitives.size(); ++i) {
        const auto& primitive = impl.primitives[i];
        const auto& node = *primitive.node;
        const auto& mesh = *node.mesh;
        const int skin = node.skin ? impl.skinOffsets[static_cast<std::size_t>(node.skin - impl.data->skins)] : -1;
        json << (i ? "," : "") << "{\"node\":" << (primitive.node - nodes)
             << ",\"mesh\":" << (node.mesh - impl.data->meshes)
             << ",\"primitive\":" << (primitive.source - mesh.primitives) << ",\"skin\":" << skin
             << ",\"alpha\":" << primitive.alpha << ",\"cutoff\":" << primitive.cutoff
             << ",\"doubleSided\":" << (primitive.doubleSided ? "true" : "false")
             << ",\"unlit\":" << (primitive.unlit ? "true" : "false")
             << ",\"layered\":" << (primitive.layered ? "true" : "false") << ",\"color\":";
        vec(glm::value_ptr(primitive.color), 4);
        json << ",\"metallicRoughness\":";
        vec(glm::value_ptr(primitive.metallicRoughness), 2);
        json << ",\"normalScale\":" << primitive.normalScale << ",\"occlusionStrength\":" << primitive.occlusionStrength
             << ",\"toonData\":" << primitive.toonData << ",\"paletteOffset\":" << primitive.paletteOffset
             << ",\"faceJoint\":" << primitive.faceJoint << ",\"center\":";
        vec(glm::value_ptr(primitive.center), 3);
        json << ",\"maps\":[";
        for (std::size_t m = 0; m < primitive.maps.size(); ++m) {
            const auto& map = primitive.maps[m];
            const std::array<float, 6> transform{map.offset.x, map.offset.y, map.transform[0][0], map.transform[0][1],
                                                 map.transform[1][0], map.transform[1][1]};
            json << (m ? "," : "") << "{\"texture\":" << map.texture << ",\"set\":" << map.set << ",\"transform\":";
            vec(transform.data(), 6);
            json << '}';
        }
        json << "]}";
    }
    json << "]}";
    return json.str();
}

void Avatar::writeRemotePose(std::vector<std::uint8_t>& out, std::uint8_t flags) const {
    const auto& impl = *impl_;
    const auto& joints = impl.joints;
    // Skinning matrices are almost always rotation plus translation. Those go as a 16-bit quaternion and a
    // 16-bit translation (14 bytes); a joint with scale or shear (a hidden prop scaled to zero, say) goes as a
    // half-float 4x3 matrix (24 bytes). A bitmask after the header marks the matrix joints.
    const glm::vec3 center = (impl.bounds.min + impl.bounds.max) * 0.5f;
    float range = 1e-3f;
    std::vector<std::uint8_t> matrixJoints((joints.size() + 7) / 8, 0);
    for (std::size_t j = 0; j < joints.size(); ++j) {
        const auto& joint = joints[j];
        const glm::mat3 basis(joint);
        bool rigid = glm::determinant(basis) > 0.0f;
        for (int c = 0; c < 3 && rigid; ++c) {
            if (std::abs(glm::length(basis[c]) - 1.0f) > 2e-3f ||
                std::abs(glm::dot(basis[c], basis[(c + 1) % 3])) > 2e-3f) rigid = false;
        }
        if (!rigid) matrixJoints[j / 8] |= static_cast<std::uint8_t>(1u << (j % 8));
        else {
            const glm::vec3 offset = glm::abs(glm::vec3(joint[3]) - center);
            range = std::max({range, offset.x, offset.y, offset.z});
        }
    }
    append(out, static_cast<std::uint8_t>(2));
    append(out, flags);
    append(out, static_cast<std::uint16_t>(joints.size()));
    const auto ground = groundMotion();
    for (int i = 0; i < 3; ++i) append(out, ground[i]);
    for (int i = 0; i < 3; ++i) append(out, center[i]);
    append(out, range);
    out.insert(out.end(), matrixJoints.begin(), matrixJoints.end());
    const auto quantize = [](float value) {
        return static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0f, 1.0f) * 32767.0f));
    };
    for (std::size_t j = 0; j < joints.size(); ++j) {
        const auto& joint = joints[j];
        if (!(matrixJoints[j / 8] & (1u << (j % 8)))) {
            glm::mat3 basis(joint);
            for (int c = 0; c < 3; ++c) basis[c] = glm::normalize(basis[c]);
            auto rotation = glm::normalize(glm::quat_cast(basis));
            if (rotation.w < 0.0f) rotation = -rotation;
            for (const float value : {rotation.x, rotation.y, rotation.z, rotation.w}) append(out, quantize(value));
            const glm::vec3 offset = (glm::vec3(joint[3]) - center) / range;
            for (int i = 0; i < 3; ++i) append(out, quantize(offset[i]));
        } else {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 3; ++r) append(out, static_cast<std::uint16_t>(glm::packHalf1x16(joint[c][r])));
            }
        }
    }
    for (const auto node : drawnNodes(impl.primitives, impl.data->nodes)) {
        const auto& world = impl.world[node];
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 3; ++r) append(out, world[c][r]);
        }
    }
    for (std::size_t i = 0; i < impl.restWeights.size(); ++i) {
        if (impl.restWeights[i].empty()) continue;
        const auto& weights = impl.animatedWeights[i];
        for (std::size_t j = 0; j < impl.restWeights[i].size(); ++j) {
            append(out, static_cast<std::uint16_t>(glm::packHalf1x16(j < weights.size() ? weights[j] : 0.0f)));
        }
    }
}

} // namespace waifu
