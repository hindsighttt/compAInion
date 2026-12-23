#pragma once

#include "scene.hpp"

namespace waifu {

// What --smoke-test runs: draws her and every workspace, and with live also the overlays, and throws when something
// is wrong. python tools/run_tests.py runs it with the other tests.
void verifyRendering(GLFWwindow* window, Renderer& renderer, Avatar& avatar, const Camera& camera, RenderSettings settings,
                     bool live);

} // namespace waifu
