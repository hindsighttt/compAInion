#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace waifu {

struct ClothSettings;

// Rotation taking one bone orientation to another. Both may carry the same scale or mirroring.
glm::quat turnBetween(const glm::mat3& from, const glm::mat3& to);

// Spring-bone secondary motion for hair, skirts, tails and dangling accessories, in the style of
// anime games: each dynamic bone's tip is a Verlet particle that trails behind the animated pose,
// is pulled back to it, bounces off capsule colliders on the body, and is limited to a bend cone.
// The animated pose is the rest target, so a still character settles exactly onto the clip. Game clips
// already animate these bones, so only motion that comes from the body swings them: their own keys are
// shown as authored, instead of being whipped up again by the springs.
class ClothRig {
public:
    struct Node {
        std::string_view name;
        std::optional<std::size_t> parent;
        glm::mat4 restLocal;
        bool simulatable;  // false for nodes that carry a mesh or a fixed matrix
    };

    // Finds dynamic bones by the ZZZ-style rig convention (Ctr_/Skn_ bones named Hair, Skirt, Tail, ...)
    // and builds body colliders from the Bip001 skeleton. `order` lists parents before children.
    void build(const std::vector<Node>& nodes, const std::vector<std::size_t>& order);

    // Rewrites `world` for every dynamic bone and its descendants. `local` holds each node's animated
    // local matrix for this frame. A negative `elapsed` (seek) or a hitch resets the rig. Set `looped` on the
    // frame where the clip wraps: the swing then moves with the jump in the pose, neither flicking nor stopping.
    // `groundShift` is the character's travel across the ground that the app cancels out on screen
    // (running clips carry the body forward and wrap back each loop). Simulating relative to it keeps
    // cloth from being dragged behind a body that is not really moving.
    void simulate(std::vector<glm::mat4>& world, const std::vector<glm::mat4>& local,
                  const std::vector<std::optional<std::size_t>>& parents, const std::vector<std::size_t>& order,
                  float elapsed, const ClothSettings& settings, glm::vec3 groundShift = glm::vec3(0.0f),
                  bool looped = false);

    void reset();
    [[nodiscard]] bool empty() const { return joints_.empty(); }
    [[nodiscard]] std::size_t jointCount() const { return joints_.size(); }
    [[nodiscard]] std::optional<std::size_t> head() const { return head_; }

private:
    enum class Group { Hair, Skirt, Tail, Accessory };

    struct Joint {
        std::size_t node;
        Group group;
        glm::vec3 localTail;
        float radius;          // particle radius, as a fraction of body height
        glm::vec3 restHead, restTail;  // rest-pose root and tip in model space
        // How close the bone's midpoint and tip may come to each collider's axis. Capped at the distance they
        // had in the bind pose, so a panel hanging beside a thigh is never pushed inward, and 0 when the sample
        // starts deep inside the collider (hip roots, skull roots), where there is nothing to push against.
        std::array<float, 16> reachMid{}, reachTip{};
        glm::vec3 tail{}, previousTail{}, renderFrom{}, lastHead{}, lastTarget{};
        glm::vec3 headVelocity{}, targetVelocity{};  // of the animated root and tip, to look past a loop's jump
        glm::mat3 lastBasis{1.0f};
        bool initialized = false;
    };

    struct Collider {
        std::size_t start;
        std::optional<std::size_t> end;  // capsule to this node; otherwise along the start bone's axis
        float extent;                    // axis length when there is no end node, as a fraction of height
        float radius;                    // as a fraction of height
        glm::vec3 restA{}, restB{};
        glm::vec3 a{}, b{};
    };

    void updateReach(float scale);
    void placeColliders(const std::vector<glm::mat4>& world, std::vector<Collider>& colliders) const;

    std::vector<Joint> joints_;
    std::vector<int> jointOf_;
    std::vector<Collider> colliders_;
    std::vector<char> dirty_;
    std::vector<char> dynamic_;        // simulated bones and everything below them
    std::vector<glm::mat4> lastLocal_; // last frame's animated local matrices; empty after a reset
    std::vector<glm::mat4> keyed_;     // how the clip's own keys moved each dynamic bone this frame, in world space
    std::optional<std::size_t> head_;
    float height_ = 1.0f;
    float reachScale_ = -1.0f;
    float accumulator_ = 0.0f;
};

} // namespace waifu
