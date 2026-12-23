#include "cloth_physics.hpp"
#include "render_settings.hpp"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace waifu {
namespace {

constexpr float stepRate = 120.0f;  // fixed step rate, so the motion does not depend on frame rate
constexpr float step = 1.0f / stepRate;
// A skirt bone's midpoint and tip are pushed out to reach * reachGain from a collider's axis, but never more
// than reachFlare (a fraction of body height) beyond where they sat in the bind pose. Fitted on the Jane Doe run
// cycle: it roughly halves how far the skirt hem sinks into the thigh, and larger values over-push.
constexpr float reachGain = 1.0f;
constexpr float reachFlare = 0.0f;
// Collisions may swing a bone this much further from its animated direction than the bend limit allows. A short
// bone next to a big collider can otherwise be flung through a huge angle by a single push-out.
constexpr float collisionBend = 0.12f;  // radians, about 7 degrees
constexpr float resetGap = 0.15f;   // a frame gap longer than this snaps cloth back to the pose

bool contains(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

glm::vec3 closestOnSegment(glm::vec3 point, glm::vec3 a, glm::vec3 b) {
    const glm::vec3 axis = b - a;
    const float lengthSquared = glm::dot(axis, axis);
    if (lengthSquared <= 1e-12f) return a;
    return a + axis * std::clamp(glm::dot(point - a, axis) / lengthSquared, 0.0f, 1.0f);
}

// Rotation taking unit vector `from` onto unit vector `to`.
glm::quat between(glm::vec3 from, glm::vec3 to) {
    const glm::vec3 axis = glm::cross(from, to);
    const float sine = glm::length(axis);
    if (sine <= 1e-7f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    return glm::angleAxis(std::atan2(sine, glm::dot(from, to)), axis / sine);
}

} // namespace

glm::quat turnBetween(const glm::mat3& from, const glm::mat3& to) {
    const auto unit = [](glm::mat3 basis) {
        for (int column = 0; column < 3; ++column)
            basis[column] /= std::max(glm::length(basis[column]), 1e-12f);
        return basis;
    };
    const glm::mat3 start = unit(from);
    if (std::abs(glm::determinant(start)) <= 1e-3f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    return glm::normalize(glm::quat_cast(unit(to) * glm::inverse(start)));
}

void ClothRig::build(const std::vector<Node>& nodes, const std::vector<std::size_t>& order) {
    *this = ClothRig{};
    if (nodes.empty()) return;
    std::vector<glm::mat4> restWorld(nodes.size(), glm::mat4(1.0f));
    for (const auto i : order) {
        const auto& node = nodes[i];
        restWorld[i] = node.parent ? restWorld[*node.parent] * node.restLocal : node.restLocal;
    }
    const auto find = [&](std::string_view name) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].name == name) return i;
        return std::nullopt;
    };
    const auto position = [&](std::size_t i) { return glm::vec3(restWorld[i][3]); };

    head_ = find("Bip001 Head");
    const auto leftFoot = find("Bip001 L Foot"), rightFoot = find("Bip001 R Foot");
    if (head_ && leftFoot && rightFoot) {
        const glm::vec3 feet = (position(*leftFoot) + position(*rightFoot)) * 0.5f;
        height_ = std::max(glm::length(position(*head_) - feet), 1e-4f);
    }

    const auto group = [](std::string_view name) -> std::optional<Group> {
        if (!(name.starts_with("Ctr_") || name.starts_with("Skn_")) || contains(name, "Twist")) return std::nullopt;
        if (contains(name, "Hair")) return Group::Hair;
        if (contains(name, "Skirt")) return Group::Skirt;
        if (contains(name, "Pendant") || contains(name, "Lace") || contains(name, "Tie") || contains(name, "Ear"))
            return Group::Accessory;
        if (contains(name, "Tail")) return Group::Tail;
        return std::nullopt;
    };

    std::vector<std::vector<std::size_t>> children(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].parent) children[*nodes[i].parent].push_back(i);

    jointOf_.assign(nodes.size(), -1);
    for (const auto i : order) {
        const auto& node = nodes[i];
        const auto kind = group(node.name);
        if (!kind || !node.simulatable) continue;
        // The bone's tip is its child joint: prefer another dynamic bone, else the farthest child.
        std::optional<glm::vec3> tail;
        float farthest = 0.0f;
        for (const auto child : children[i]) {
            const glm::vec3 offset(nodes[child].restLocal[3]);
            const float length = glm::length(offset);
            if (length <= 1e-6f) continue;
            if (group(nodes[child].name)) {
                tail = offset;
                break;
            }
            if (length > farthest) {
                farthest = length;
                tail = offset;
            }
        }
        if (!tail) {
            // A chain's last bone has no child: continue along the segment that led to it.
            const glm::mat3 basis(node.restLocal);
            const glm::vec3 incoming(node.restLocal[3]);
            if (glm::length(incoming) <= 1e-6f || std::abs(glm::determinant(basis)) <= 1e-12f) continue;
            tail = glm::inverse(basis) * incoming * 0.75f;
        }
        const glm::vec3 restTail(restWorld[i] * glm::vec4(*tail, 1.0f));
        if (glm::length(restTail - position(i)) <= height_ * 1e-4f) continue;
        jointOf_[i] = static_cast<int>(joints_.size());
        const float radius = *kind == Group::Skirt ? 0.012f : *kind == Group::Hair ? 0.008f : 0.01f;
        joints_.push_back(Joint{i, *kind, *tail, radius, position(i), restTail});
    }
    if (joints_.empty()) {
        jointOf_.clear();
        return;
    }

    // Body capsules, sized as fractions of body height. A ZZZ rig is a 3ds Max biped, so names are fixed.
    const auto capsule = [&](const char* from, const char* to, float radius) {
        const auto a = find(from), b = find(to);
        if (a && b) colliders_.push_back(Collider{*a, *b, 0.0f, radius});
    };
    // Radii are fitted to the Jane Doe, Cissia and Velina meshes (median vertex distance to each capsule axis).
    capsule("Bip001 Pelvis", "Bip001 Spine1", 0.07f);
    capsule("Bip001 Spine1", "Bip001 Neck", 0.06f);
    capsule("Bip001 Neck", "Bip001 Head", 0.026f);
    capsule("Bip001 L Thigh", "Bip001 L Calf", 0.041f);
    capsule("Bip001 R Thigh", "Bip001 R Calf", 0.041f);
    capsule("Bip001 L Calf", "Bip001 L Foot", 0.035f);
    capsule("Bip001 R Calf", "Bip001 R Foot", 0.035f);
    capsule("Bip001 L UpperArm", "Bip001 L Forearm", 0.024f);
    capsule("Bip001 R UpperArm", "Bip001 R Forearm", 0.024f);
    // Biped head bones point up the skull along local +X, so the skull is a short capsule along that axis.
    if (head_) colliders_.push_back(Collider{*head_, std::nullopt, 0.07f, 0.065f});
    if (colliders_.size() > 16) colliders_.resize(16);
    placeColliders(restWorld, colliders_);
    for (auto& collider : colliders_) {
        collider.restA = collider.a;
        collider.restB = collider.b;
    }
    dirty_.assign(nodes.size(), 0);
    dynamic_.assign(nodes.size(), 0);
    for (const auto i : order)
        dynamic_[i] = jointOf_[i] >= 0 || (nodes[i].parent && dynamic_[*nodes[i].parent]);
    keyed_.assign(nodes.size(), glm::mat4(1.0f));
}

void ClothRig::placeColliders(const std::vector<glm::mat4>& world, std::vector<Collider>& colliders) const {
    for (auto& collider : colliders) {
        collider.a = glm::vec3(world[collider.start][3]);
        if (collider.end) {
            collider.b = glm::vec3(world[*collider.end][3]);
        } else {
            const glm::vec3 axis(world[collider.start][0]);
            const float length = glm::length(axis);
            collider.b = collider.a + (length > height_ * 1e-6f ? axis / length : glm::vec3(0, 1, 0)) * collider.extent * height_;
        }
    }
}

// A collider keeps a bone's midpoint and tip no closer than they were in the bind pose (so skirts that hang
// beside the thighs are never pushed inward, and nothing is shoved out on the first frame), up to the
// collider's own radius (plus a little flare, see reachGain). Samples that start deep inside a collider are
// left alone.
void ClothRig::updateReach(float scale) {
    reachScale_ = scale;
    for (auto& joint : joints_) {
        joint.reachMid.fill(0.0f);
        joint.reachTip.fill(0.0f);
        if (scale <= 0.0f) continue;
        const glm::vec3 samples[2] = {glm::mix(joint.restHead, joint.restTail, 0.5f), joint.restTail};
        for (std::size_t c = 0; c < colliders_.size(); ++c) {
            const auto& collider = colliders_[c];
            const float wanted = (collider.radius * scale + joint.radius) * height_;
            for (int k = 0; k < 2; ++k) {
                const float clearance = glm::length(samples[k] - closestOnSegment(samples[k], collider.restA, collider.restB));
                // Only skirts get the flare: hair and accessories stay where they were, so strands never get
                // shoved away from the skull or shoulders.
                const float gain = joint.group == Group::Skirt ? reachGain : 1.0f;
                const float flare = joint.group == Group::Skirt ? reachFlare : 0.0f;
                (k == 0 ? joint.reachMid : joint.reachTip)[c] =
                    clearance < 0.5f * wanted ? 0.0f : std::min(wanted * gain, clearance + flare * height_);
            }
        }
    }
}

void ClothRig::reset() {
    accumulator_ = 0.0f;
    lastLocal_.clear();
    for (auto& joint : joints_) joint.initialized = false;
}

void ClothRig::simulate(std::vector<glm::mat4>& world, const std::vector<glm::mat4>& local,
                        const std::vector<std::optional<std::size_t>>& parents,
                        const std::vector<std::size_t>& order, float elapsed, const ClothSettings& settings,
                        glm::vec3 groundShift, bool looped) {
    if (joints_.empty()) return;
    const float tiny = height_ * 1e-6f;  // lengths below this are treated as zero, whatever the model's scale
    const bool restart = elapsed < 0.0f || elapsed > resetGap;
    if (restart) reset();
    // Whole fixed steps fit into this frame; the remainder carries over. Each step's inputs are interpolated
    // to the moment it falls on within the frame.
    const float carried = accumulator_;
    const int steps = restart ? 0 : static_cast<int>((carried + elapsed) / step + 1e-3f);
    if (!restart) accumulator_ = std::max(carried + elapsed - static_cast<float>(steps) * step, 0.0f);

    const float scale = settings.colliders ? settings.colliderScale : 0.0f;
    if (scale != reachScale_) updateReach(scale);
    placeColliders(world, colliders_);
    for (auto& collider : colliders_) {
        collider.a -= groundShift;
        collider.b -= groundShift;
    }

    std::fill(dirty_.begin(), dirty_.end(), 0);
    // At a loop the whole physics state moves with the jump in the pose instead, which includes the keys.
    const bool followKeys = !looped && lastLocal_.size() == local.size();
    for (const auto i : order) {
        const auto parent = parents[i];
        const bool parentMoved = parent && dirty_[*parent];
        if (parentMoved) world[i] = world[*parent] * local[i];
        bool keysMoved = false;
        if (dynamic_[i]) {
            keyed_[i] = parent ? keyed_[*parent] : glm::mat4(1.0f);
            if (followKeys && local[i] != lastLocal_[i] && std::abs(glm::determinant(glm::mat3(lastLocal_[i]))) > 1e-12f) {
                const glm::mat4 above = parent ? world[*parent] : glm::mat4(1.0f);
                if (std::abs(glm::determinant(glm::mat3(above))) > 1e-18f)
                    keyed_[i] = above * local[i] * glm::inverse(lastLocal_[i]) * glm::inverse(above) * keyed_[i];
            }
            keysMoved = keyed_[i] != glm::mat4(1.0f);
        }
        const int index = jointOf_[i];
        if (index < 0) {
            dirty_[i] = parentMoved;
            continue;
        }
        auto& joint = joints_[static_cast<std::size_t>(index)];
        const auto& chain = joint.group == Group::Hair ? settings.hair
                          : joint.group == Group::Skirt ? settings.skirt
                          : joint.group == Group::Tail ? settings.tail : settings.accessory;

        const glm::vec3 head = glm::vec3(world[i][3]) - groundShift;
        const glm::vec3 target = glm::vec3(world[i] * glm::vec4(joint.localTail, 1.0f)) - groundShift;
        const float length = glm::length(target - head);
        if (length <= tiny) continue;
        if (!joint.initialized) {
            joint.tail = joint.previousTail = joint.renderFrom = target;
            joint.lastHead = head;
            joint.lastTarget = target;
            joint.headVelocity = joint.targetVelocity = glm::vec3(0.0f);
            joint.lastBasis = glm::mat3(world[i]);
            joint.initialized = true;
            dirty_[i] = parentMoved;
            continue;
        }

        if (keysMoved) {
            // Carry the physics state along with the keys, so what is left for the springs is the body's motion.
            const glm::mat4 shift = glm::translate(glm::mat4(1.0f), -groundShift) * keyed_[i] *
                                    glm::translate(glm::mat4(1.0f), groundShift);
            for (auto* point : {&joint.tail, &joint.previousTail, &joint.renderFrom, &joint.lastHead, &joint.lastTarget})
                *point = glm::vec3(shift * glm::vec4(*point, 1.0f));
        }

        if (looped) {
            // The pose jumped from where the old cycle was heading to the start of the new one. Move the whole
            // physics state by that jump, so the bone keeps its bend and swing speed relative to the body.
            const glm::vec3 expectedHead = joint.lastHead + joint.headVelocity * elapsed;
            const glm::vec3 expected = joint.lastTarget + joint.targetVelocity * elapsed - expectedHead;
            const float expectedLength = glm::length(expected);
            // The bone's orientation supplies the twist; its expected direction then corrects for one frame of motion.
            auto turn = turnBetween(joint.lastBasis, glm::mat3(world[i]));
            if (expectedLength > tiny)
                turn = between(turn * (expected / expectedLength), (target - head) / length) * turn;
            for (auto* point : {&joint.tail, &joint.previousTail, &joint.renderFrom, &joint.lastHead, &joint.lastTarget})
                *point = head + turn * (*point - expectedHead);
        }

        // Stiffness is the spring's angular frequency: the pull is an acceleration, scaled by step squared.
        // Drag is given per 1/60 s.
        const float pull = std::min(chain.stiffness * chain.stiffness * step * step, 1.0f);
        const float keep = std::pow(1.0f - chain.drag, step * 60.0f);
        const float maxBend = glm::radians(chain.maxBendDegrees);
        for (int s = 1; s <= steps; ++s) {
            // The bone's root and animated tip move smoothly across the frame's substeps.
            const float blend = std::clamp((static_cast<float>(s) * step - carried) / std::max(elapsed, 1e-6f), 0.0f, 1.0f);
            const glm::vec3 root = glm::mix(joint.lastHead, head, blend);
            const glm::vec3 goal = glm::mix(joint.lastTarget, target, blend);
            const glm::vec3 before = joint.tail;
            glm::vec3 next = joint.tail + (joint.tail - joint.previousTail) * keep + (goal - joint.tail) * pull;

            const auto restoreLength = [&] {
                const glm::vec3 offset = next - root;
                const float distance = glm::length(offset);
                next = distance > tiny ? root + offset * (length / distance) : goal;
            };
            restoreLength();
            // Keep the swing within a cone around the animated direction, so pieces never flip over.
            const glm::vec3 animated = (goal - root) / length;
            const glm::vec3 direction = glm::normalize(next - root);
            const glm::vec3 axis = glm::cross(animated, direction);
            const float sine = glm::length(axis);
            const float angle = std::atan2(sine, glm::dot(animated, direction));
            if (angle > maxBend && sine > 1e-7f) next = root + glm::angleAxis(maxBend, axis / sine) * animated * length;

            // Collisions have the last word, so the bend limit cannot put a panel back inside a thigh. The
            // midpoint and the tip both push out (moving a point at fraction t along the bone by d moves the tip
            // by d / t). Only the last pass skips restoring the length: rendering uses the direction alone.
            glm::vec3 contact(0.0f);
            for (int pass = 0; pass < 3; ++pass) {
                bool hit = false;
                for (std::size_t c = 0; c < colliders_.size(); ++c) {
                    const auto& collider = colliders_[c];
                    for (int k = 0; k < 2; ++k) {
                        const float reach = (k == 0 ? joint.reachMid : joint.reachTip)[c];
                        if (reach <= 0.0f) continue;
                        const float fraction = k == 0 ? 0.5f : 1.0f;
                        if (k == 0 && glm::length(root - closestOnSegment(root, collider.a, collider.b)) < 0.6f * reach) continue;
                        const glm::vec3 point = root + (next - root) * fraction;
                        const glm::vec3 away = point - closestOnSegment(point, collider.a, collider.b);
                        const float distance = glm::length(away);
                        if (distance >= reach) continue;
                        // Push out on the side the sample was on a step ago. A sample that has crossed the axis would
                        // otherwise be shoved out the far side, and the whole strand would flip across the body.
                        const glm::vec3 earlier = root + (before - root) * fraction;
                        const glm::vec3 awayBefore = earlier - closestOnSegment(earlier, collider.a, collider.b);
                        const float distanceBefore = glm::length(awayBefore);
                        glm::vec3 normal;
                        float depth;
                        if (distanceBefore > tiny && glm::dot(away, awayBefore) <= 0.0f) {
                            normal = awayBefore / distanceBefore;
                            depth = reach + distance;
                        } else if (distance > tiny) {
                            normal = away / distance;
                            depth = reach - distance;
                        } else {
                            continue;
                        }
                        next += normal * (depth / fraction);
                        contact += normal;
                        hit = true;
                    }
                }
                if (!hit) break;
                if (pass < 2) restoreLength();
            }

            // Keep the push-outs themselves within a bounded angle of the animated direction.
            {
                const glm::vec3 pushed = glm::normalize(next - root);
                const glm::vec3 pushAxis = glm::cross(animated, pushed);
                const float pushSine = glm::length(pushAxis);
                const float pushAngle = std::atan2(pushSine, glm::dot(animated, pushed));
                const float limit = maxBend + collisionBend;
                if (pushAngle > limit && pushSine > 1e-7f) next = root + glm::angleAxis(limit, pushAxis / pushSine) * animated * length;
            }

            // A push-out is not a swing: drop its outward velocity, so contacts slide instead of bouncing.
            joint.previousTail = joint.renderFrom = before;
            if (glm::dot(contact, contact) > 0.0f) {
                const glm::vec3 normal = glm::normalize(contact);
                const glm::vec3 velocity = next - before;
                const float outward = glm::dot(velocity, normal);
                if (outward > 0.0f) joint.previousTail = next - (velocity - normal * outward);
            }
            joint.tail = next;
        }
        if (elapsed > 1e-6f) {
            joint.headVelocity = (head - joint.lastHead) / elapsed;
            joint.targetVelocity = (target - joint.lastTarget) / elapsed;
        }
        joint.lastHead = head;
        joint.lastTarget = target;
        joint.lastBasis = glm::mat3(world[i]);

        // Settle exactly onto the pose once motion has died out, so a still character stays pixel-stable.
        const float settle = length * 1e-4f;
        if (glm::length(joint.tail - target) <= settle && glm::length(joint.tail - joint.previousTail) <= settle) {
            joint.tail = joint.previousTail = joint.renderFrom = target;
            dirty_[i] = parentMoved;
            continue;
        }
        // Show the tip between the last two physics states, so frames that happen to run 0, 1 or 2 fixed steps
        // all move it by a smooth amount (the cost is under one step, about 8 ms, of lag).
        const glm::vec3 shown = glm::mix(joint.renderFrom, joint.tail, std::clamp(accumulator_ / step, 0.0f, 1.0f));
        if (glm::length(shown - head) <= tiny) {
            dirty_[i] = parentMoved;
            continue;
        }
        const auto rotation = between((target - head) / length, glm::normalize(shown - head));
        for (int column = 0; column < 3; ++column) world[i][column] = glm::vec4(rotation * glm::vec3(world[i][column]), 0.0f);
        dirty_[i] = 1;
    }
    lastLocal_ = local;
}

} // namespace waifu
