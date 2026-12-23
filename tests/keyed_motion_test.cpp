// Checks that hair the clip already animates is shown as authored: the physics may only add the swing that comes
// from the body moving, not swing again from the hair's own keys. Needs no window or model. From the repository
// root:
//   python tools/run_tests.py keyed_motion
#include "cloth_physics.hpp"
#include "render_settings.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <vector>

namespace {

constexpr std::size_t links = 5;
constexpr float tau = 6.2831853f;

struct Strand {
    std::vector<waifu::ClothRig::Node> nodes{{"Bip001 Head", std::nullopt, glm::mat4(1.0f), false}};
    std::vector<std::size_t> order{0};
    std::vector<std::optional<std::size_t>> parents{std::nullopt};
    waifu::ClothRig cloth;
    waifu::ClothSettings settings;

    Strand() {
        for (std::size_t i = 1; i <= links; ++i) {
            const glm::vec3 offset = i == 1 ? glm::vec3(0.0f, 0.0f, -0.1f) : glm::vec3(0.0f, -0.1f, 0.0f);
            nodes.push_back({"Ctr_Hair", i - 1, glm::translate(glm::mat4(1.0f), offset), true});
            order.push_back(i);
            parents.push_back(i - 1);
        }
        settings.colliders = false;
        cloth.build(nodes, order);
    }

    // The largest angle between a bone as the clip poses it on its parent and as it is shown, in degrees.
    float frame(const glm::mat4& head, float keyedDegrees, float elapsed) {
        std::vector<glm::mat4> local, world(nodes.size());
        for (const auto& node : nodes) local.push_back(node.restLocal);
        local[0] = head;
        for (std::size_t i = 1; i <= links; ++i)
            local[i] = glm::rotate(local[i], glm::radians(keyedDegrees), glm::vec3(0.0f, 0.0f, 1.0f));
        for (const auto i : order) world[i] = parents[i] ? world[*parents[i]] * local[i] : local[i];
        cloth.simulate(world, local, parents, order, elapsed, settings);
        float largest = 0.0f;
        for (std::size_t i = 1; i <= links; ++i) {
            const glm::vec3 shown = glm::normalize(glm::vec3((glm::inverse(world[i - 1]) * world[i])[1]));
            const glm::vec3 posed = glm::normalize(glm::vec3(local[i][1]));
            largest = std::max(largest, glm::degrees(std::acos(std::clamp(glm::dot(shown, posed), -1.0f, 1.0f))));
        }
        return largest;
    }
};

float peakSwing(int fps, bool bodyMoves, float keyedDegrees) {
    Strand strand;
    const float elapsed = 1.0f / static_cast<float>(fps);
    float peak = 0.0f;
    for (int i = 0; i < fps * 3; ++i) {
        const float time = static_cast<float>(i) * elapsed;
        const auto head = glm::translate(glm::mat4(1.0f),
                                         glm::vec3(bodyMoves ? 0.005f * std::sin(tau * time) : 0.0f, 1.6f, 0.0f));
        // About how fast the flick in Cissia's idle is.
        peak = std::max(peak, strand.frame(head, keyedDegrees * std::sin(tau * 2.2f * time), elapsed));
    }
    return peak;
}

int failures = 0;
void check(bool ok, const char* what, float value, float low, float high) {
    std::printf("  %s  %-44s %6.2f (allowed %.2f to %.2f)\n", ok ? "ok  " : "FAIL", what, value, low, high);
    failures += !ok;
}

} // namespace

int main() {
    for (const int fps : {30, 60, 144, 200}) {
        std::printf("%d fps\n", fps);
        const float keysOnly = peakSwing(fps, false, 6.0f);
        check(keysOnly <= 0.1f, "still body, animated hair: added swing", keysOnly, 0.0f, 0.1f);
        const float bodyOnly = peakSwing(fps, true, 0.0f);
        check(bodyOnly >= 1.0f && bodyOnly <= 20.0f, "moving body, still hair: swing", bodyOnly, 1.0f, 20.0f);
        const float both = peakSwing(fps, true, 6.0f);
        check(both >= 0.7f * bodyOnly && both <= 1.4f * bodyOnly, "moving body, animated hair: swing", both,
              0.7f * bodyOnly, 1.4f * bodyOnly);
    }
    std::printf(failures ? "%d checks failed\n" : "All checks passed\n", failures);
    return failures != 0;
}
