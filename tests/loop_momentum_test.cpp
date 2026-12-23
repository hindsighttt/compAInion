// Checks that hair keeps its swing when an animation loops, without flicking when the loop's end and start
// poses differ. Needs no window or model. From the repository root:
//   python tools/run_tests.py loop_momentum
#include "cloth_physics.hpp"
#include "render_settings.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <vector>

namespace {

constexpr float period = 1.0f;

struct Rig {
    std::vector<waifu::ClothRig::Node> nodes{
        {"Bip001 Head", std::nullopt, glm::mat4(1.0f), false},
        {"Ctr_Hair_01", 0, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -0.1f)), true},
        {"Ctr_Hair_02", 1, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.1f, 0.0f)), true},
        {"Ctr_Hair_03", 2, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.1f, 0.0f)), true}};
    std::vector<std::size_t> order{0, 1, 2, 3};
    waifu::ClothRig cloth;
    waifu::ClothSettings settings;
    std::vector<glm::mat4> world = std::vector<glm::mat4>(4);

    Rig() {
        settings.colliders = false;
        cloth.build(nodes, order);
    }

    // Poses the head, runs the physics, and returns how far the strand's end is from where the animation puts it,
    // measured in the head's own frame so turning or moving the whole body does not count.
    glm::vec3 frame(const glm::mat4& head, float elapsed, bool looped) {
        std::vector<glm::mat4> local;
        std::vector<std::optional<std::size_t>> parents;
        for (const auto& node : nodes) {
            local.push_back(node.restLocal);
            parents.push_back(node.parent);
        }
        local[0] = head;
        for (const auto i : order) world[i] = parents[i] ? world[*parents[i]] * local[i] : local[i];
        const glm::vec4 end(0.0f, -0.075f, 0.0f, 1.0f);
        const glm::vec3 animated(world[3] * end);
#ifdef OLD_BEHAVIOUR
        cloth.simulate(world, local, parents, order, looped ? -1.0f : elapsed, settings);
#else
        cloth.simulate(world, local, parents, order, elapsed, settings, glm::vec3(0.0f), looped);
#endif
        return glm::transpose(glm::mat3(head)) * (glm::vec3(world[3] * end) - animated);
    }
};

glm::mat4 swayingHead(float time) {
    const float phase = 6.2831853f * time / period;
    return glm::translate(glm::mat4(1.0f), glm::vec3(0.05f * std::sin(phase), 1.6f, 0.0f)) *
           glm::rotate(glm::mat4(1.0f), 0.15f * std::sin(phase), glm::vec3(0.0f, 0.0f, 1.0f));
}

int failures = 0;
void check(bool ok, const char* what, float value, float limit) {
    std::printf("  %s  %-48s %.5f (limit %.5f)\n", ok ? "ok  " : "FAIL", what, value, limit);
    failures += !ok;
}

} // namespace

int main() {
    for (const int fps : {30, 60, 144}) {
        std::printf("%d fps\n", fps);
        const float elapsed = 1.0f / static_cast<float>(fps);
        const int perLoop = fps;  // one second per loop

        // The clip's end matches its start, so flagging the loop should change almost nothing. The physics has to
        // guess one frame of head movement at the loop, which is coarsest at 30 fps, hence the 10% allowance.
        Rig looping, endless;
        float swing = 0.0f, error = 0.0f;
        for (int i = 0; i < perLoop * 4; ++i) {
            const auto head = swayingHead(static_cast<float>(i % perLoop) * elapsed);
            const auto a = looping.frame(head, elapsed, i > 0 && i % perLoop == 0);
            const auto b = endless.frame(head, elapsed, false);
            swing = std::max(swing, glm::length(b));
            error = std::max(error, glm::length(a - b));
        }
        check(error < 0.1f * swing, "seamless loop: difference from no loop", error, 0.1f * swing);

        // The clip's end and start differ: the body jumps and turns, and the hair should go with it, still swinging.
        for (const float turn : {0.0f, 40.0f, 170.0f}) {
            Rig jumping;
            glm::vec3 before(0.0f), after(0.0f);
            float peak = 0.0f, peakAfter = 0.0f, change = 0.0f;
            for (int i = 0; i < perLoop * 3; ++i) {
                const bool looped = i == perLoop * 2;
                const auto jump = i < perLoop * 2 ? glm::mat4(1.0f)
                    : glm::rotate(glm::translate(glm::mat4(1.0f), glm::vec3(0.4f, -0.1f, 0.2f)), glm::radians(turn), glm::vec3(1, 0, 0));
                const auto shown = jumping.frame(jump * swayingHead(static_cast<float>(i) * elapsed), elapsed, looped);
                if (looped) after = shown;
                else if (i < perLoop * 2) {
                    if (i > perLoop) change = std::max(change, glm::length(shown - before));
                    before = shown;
                }
                (i < perLoop * 2 ? peak : peakAfter) = std::max(i < perLoop * 2 ? peak : peakAfter, glm::length(shown));
            }
            std::printf("  jump with a %.0f degree turn\n", turn);
            check(glm::length(after - before) < 1.5f * change, "swing change at the loop, vs normal frame", glm::length(after - before), 1.5f * change);
            check(peakAfter < 1.25f * peak, "largest swing after the loop (flick)", peakAfter, 1.25f * peak);
        }
    }
    std::printf(failures ? "%d checks failed\n" : "All checks passed\n", failures);
    return failures != 0;
}
