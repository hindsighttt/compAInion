#include "background_load.hpp"

#include <chrono>
#include <exception>
#include <future>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <glad/gl.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_EXPOSE_NATIVE_WGL
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

namespace studio {

BackgroundLoad::BackgroundLoad(GLFWwindow* window) : window_(window) {
    // The same hints as the window's own, so either context can draw into either window.
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    spare_ = glfwCreateWindow(64, 64, "compAInion", nullptr, window);
}
BackgroundLoad::~BackgroundLoad() {
    if (spare_) glfwDestroyWindow(spare_);
}

void BackgroundLoad::run(const std::function<void()>& work, const std::function<void()>& draw) {
    const HGLRC own = spare_ ? glfwGetWGLContext(window_) : nullptr, other = spare_ ? glfwGetWGLContext(spare_) : nullptr;
    const HDC shown = spare_ ? GetDC(glfwGetWin32Window(window_)) : nullptr, hidden = spare_ ? GetDC(glfwGetWin32Window(spare_)) : nullptr;
    const auto release = [&] {
        if (shown) ReleaseDC(glfwGetWin32Window(window_), shown);
        if (hidden) ReleaseDC(glfwGetWin32Window(spare_), hidden);
    };
    if (spare_) glfwMakeContextCurrent(spare_); // Lets go of the window's own context.
    if (!spare_ || !wglMakeCurrent(shown, other)) {
        release();
        glfwMakeContextCurrent(window_);
        work();
        return;
    }
    glfwSwapInterval(1);
    auto done = std::async(std::launch::async, [&] {
        if (!wglMakeCurrent(hidden, own)) return false;
        struct Release {
            ~Release() {
                glFinish(); // Everything is there before the window uses it.
                wglMakeCurrent(nullptr, nullptr);
            }
        } releaseContext;
        work();
        return true;
    });
    std::exception_ptr failed;
    while (done.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        if (failed) {
            done.wait();
            break;
        }
        try {
            draw();
        } catch (...) {
            failed = std::current_exception();
        }
    }
    glFinish();
    wglMakeCurrent(hidden, other); // As GLFW left it, so it can change over by itself.
    glfwMakeContextCurrent(window_);
    release();
    const bool ran = done.get();
    if (failed) std::rethrow_exception(failed);
    if (!ran) work();
}

} // namespace studio
