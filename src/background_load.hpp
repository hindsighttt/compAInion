#pragma once

#include <functional>

struct GLFWwindow;

namespace studio {

// Runs work that needs the window's OpenGL context on another thread, while this one keeps drawing the window.
// The two threads trade contexts: the work gets the window's own, so everything it makes belongs there, and the
// drawing uses a second one that shares its textures and shaders.
class BackgroundLoad {
public:
    explicit BackgroundLoad(GLFWwindow* window);
    ~BackgroundLoad();
    BackgroundLoad(const BackgroundLoad&) = delete;
    BackgroundLoad& operator=(const BackgroundLoad&) = delete;

    // Calls draw again and again until work is done. An exception from either comes out here.
    // Without a second context, work simply runs first.
    void run(const std::function<void()>& work, const std::function<void()>& draw);

    // Puts what was just drawn on the window, whichever context drew it.
    static void present(GLFWwindow* window);

private:
    GLFWwindow* window_;
    GLFWwindow* spare_ = nullptr;
};

} // namespace studio
