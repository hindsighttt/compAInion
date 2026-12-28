#pragma once

// Studio's window, the Dock and the other apps' windows, as macOS sees them.

#include <filesystem>
#include <string>
#include <vector>

struct GLFWwindow;

namespace waifu::mac {

// After GLFW started: the app's icon in the Dock, and listening for the app being opened again.
void prepareApp(const std::filesystem::path& icon);
// Live has no window of its own to go back to, so like a tray app it isn't in the Dock.
void showInDock(bool shown);
// True once after the person opened compAInion.app while it was already running.
[[nodiscard]] bool takeReopened();

// For pictures of the interface, whose size is in pixels on every screen. GLFW counts a window's size in points, and with
// GLFW_SCALE_FRAMEBUFFER off it still reports the pixels of a Retina framebuffer.
void setPixelSize(GLFWwindow* window, int width, int height);

// Small, lower-case names of the apps that have a window, such as "safari".
[[nodiscard]] std::vector<std::string> appsWithWindows();
[[nodiscard]] std::vector<unsigned long> processesWithWindows();
// For background_load.cpp: shows the picture of the spare context in the window, and back again.
void lendWindow(GLFWwindow* window, GLFWwindow* spare);
void returnWindow(GLFWwindow* window, GLFWwindow* spare);
void showLent(GLFWwindow* spare);

// For tests: clicks in one of this process's windows, in points from its top left. False when there is none.
bool clickWindow(const std::string& title, float x, float y);

} // namespace waifu::mac
