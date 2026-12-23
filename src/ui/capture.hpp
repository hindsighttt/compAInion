#pragma once

// Plays a script of clicks and keys with a fixed clock and saves pictures, to compare the interface with the design.

#include <filesystem>

struct GLFWwindow;

namespace studio {

bool startCapture(const std::filesystem::path& script, const std::filesystem::path& pictures);
bool capturing();
// Before each frame. Returns false when the script is done.
bool stepCapture(GLFWwindow* window);
// After the frame is drawn, before it is shown.
void takePicture(GLFWwindow* window);
// Keys held by the script, for shortcuts that ask GLFW.
bool scriptedKey(int glfwKey);

} // namespace studio
