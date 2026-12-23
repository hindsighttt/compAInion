#include "background_load.hpp"
#include "ui/app.hpp"
#include "ui/capture.hpp"

#include "avatar.hpp"
#include "render_settings.hpp"
#include "renderer.hpp"
#include "tuning_panel.hpp"
#ifdef _WIN32
#include "window_frame.hpp"
#endif
#ifdef _WIN32
#include "desktop_overlay.hpp"
#include "microphone_meter.hpp"
#include "dictation_shortcut.hpp"
#include "speech_stream.hpp"
#include "remote_view.hpp"
#include "app_ducking.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <imgui.h>
#pragma warning(push, 0)
#define STBI_WRITE_NO_STDIO // As in remote_view.cpp, which has the implementation.
#include <stb_image_write.h>
#pragma warning(pop)
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <set>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

struct Camera {
    glm::vec3 target{0.0f};
    float radius = 1.0f;
    float distance = 3.0f;
    float yaw = 0.15f;
    float pitch = 0.12f;

    void frame(waifu::Bounds bounds) {
        target = (bounds.max + bounds.min) * 0.5f;
        radius = glm::length(bounds.max - bounds.min) * 0.5f;
        if (!(radius > 0.0f) || !std::isfinite(radius)) radius = 1.0f;
        distance = radius * 3.0f;
        yaw = 0.15f;
        pitch = 0.12f;
    }

#ifdef _WIN32
    void frameCornerPortrait(waifu::Bounds bounds, const waifu::CornerPeekSettings& presentation) {
        frame(bounds);
        const float modelHeight = bounds.max.y - bounds.min.y;
        if (!(modelHeight > 0.0f) || !std::isfinite(modelHeight)) return;
        target.y = bounds.min.y + modelHeight * (0.76f - presentation.portraitHeight);
        distance = modelHeight * 0.94f / presentation.portraitZoom;
        pitch = 0.04f;
    }
#endif

    glm::vec3 eye() const {
        return target + distance * glm::vec3(std::sin(yaw) * std::cos(pitch), std::sin(pitch),
                                            std::cos(yaw) * std::cos(pitch));
    }

    float verticalHalfFovTangent(float aspect) const {
        return std::tan(glm::radians(19.0f)) / std::min(aspect, 1.0f);
    }

    void pan(float deltaX, float deltaY, int width, int height) {
        if (width <= 0 || height <= 0) return;
        const glm::vec3 forward = glm::normalize(target - eye());
        const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0, 1, 0)));
        const glm::vec3 up = glm::cross(right, forward);
        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        const float scale = 2.0f * distance * verticalHalfFovTangent(aspect) / static_cast<float>(height);
        target += (up * deltaY - right * deltaX) * scale;
    }

    waifu::SceneCamera scene(int width, int height) const {
        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        const float verticalFov = 2.0f * std::atan(verticalHalfFovTangent(aspect));
        const auto position = eye();
        const auto projection = glm::perspective(verticalFov, aspect, radius * 0.005f, distance + radius * 16.0f);
        return {glm::lookAt(position, target, glm::vec3(0, 1, 0)), projection, position, radius, distance};
    }
};

struct Input {
    std::optional<fs::path> nextModel;
    waifu::TuningPanel* tuning = nullptr;
    GLFWkeyfun previousKeyCallback = nullptr;
};

std::string utf8(const fs::path& path) {
    const auto value = path.u8string();
    return {value.begin(), value.end()};
}

fs::path pathFromUtf8(std::string_view value) {
    return fs::path(std::u8string(value.begin(), value.end()));
}

fs::path environmentPath(const char* variable) {
#ifdef _WIN32
    const std::string_view name(variable);
    const std::wstring wideName(name.begin(), name.end());
    wchar_t* value = nullptr;
    _wdupenv_s(&value, nullptr, wideName.c_str());
    const std::unique_ptr<wchar_t, decltype(&std::free)> selected(value, &std::free);
    if (selected && *selected) return selected.get();
#else
    if (const auto* selected = std::getenv(variable); selected && *selected) {
        return pathFromUtf8(selected);
    }
#endif
    return {};
}

#ifdef _WIN32
fs::path runningExecutable() {
    std::wstring name(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (!length || length == name.size()) throw std::runtime_error("Could not locate compAInion.exe");
    name.resize(length);
    return fs::path(name);
}

// The viewer is a windowed app, so it has no console of its own. When started from a terminal without
// redirection, print there; when a parent process passed pipes or files, those are already in place.
void attachParentConsole() {
    const auto redirected = [](DWORD id) {
        const HANDLE handle = GetStdHandle(id);
        return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
    };
    if (redirected(STD_OUTPUT_HANDLE) || redirected(STD_ERROR_HANDLE)) return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
    std::cout.clear();
    std::cerr.clear();
}

// The last part of the voice session log, for the error dialog.
std::wstring logTail(const fs::path& file, std::size_t bytes = 1200) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    in.seekg(0, std::ios::end);
    const auto size = static_cast<std::size_t>(in.tellg());
    in.seekg(static_cast<std::streamoff>(size > bytes ? size - bytes : 0));
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(std::max(length, 0)), L'\0');
    if (length > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
}

// Starts the voice session without a console window. Its output goes to build\voice-chat\session.log, and
// the end of that log is shown if it stops with an error. startup: launched at sign-in, so open in Live.
int startVoiceSession(const fs::path& executable, bool startup = false) {
    const auto fail = [](const std::wstring& message) {
        MessageBoxW(nullptr, message.c_str(), L"compAInion voice chat", MB_OK | MB_ICONERROR);
        return 1;
    };
    // Prefer the folder this executable lives in, so an installed copy uses its own files. Fall back to the
    // source folder it was built from.
    const auto launcher = fs::path("tools") / "voice_chat.py";
    fs::path project;
    for (auto candidate = executable.parent_path(); !candidate.empty(); candidate = candidate.parent_path()) {
        if (fs::is_regular_file(candidate / launcher)) {
            project = candidate;
            break;
        }
        if (candidate == candidate.root_path()) break;
    }
    if (project.empty()) project = pathFromUtf8(WAIFU_SYSTEM_PROMPT_PATH).parent_path();

    // The installer ships its own Python; a source checkout uses the virtual environment Setup.cmd creates.
    const auto bundledPython = project / "runtime" / "python" / "python.exe";
    const auto python = fs::is_regular_file(bundledPython) ? bundledPython
                                                          : project / "build" / "stt-venv" / "Scripts" / "python.exe";
    const auto script = project / launcher;
    if (!fs::is_regular_file(python) || !fs::is_regular_file(script)) {
        return fail(L"Voice chat isn't set up yet. Run \"Setup.cmd\" in the compAInion folder once, "
                    L"or start compAInion.exe --viewer-only to open Studio without voice.");
    }

    const auto logFile = project / "build" / "voice-chat" / "session.log";
    std::error_code ignored;
    fs::create_directories(logFile.parent_path(), ignored);
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    const HANDLE log = CreateFileW(logFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    const HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const auto closeHandles = [&] {
        if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
        if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    };

    const auto quote = [](const fs::path& file) { return L"\"" + file.native() + L"\""; };
    // -u: unbuffered, so the log is complete even if the session is killed.
    auto command = quote(python) + L" -u " + quote(script) + L" --viewer-exe " + quote(executable);
    if (startup) command += L" --live";
    STARTUPINFOW info{};
    info.cb = sizeof(info);
    if (log != INVALID_HANDLE_VALUE && input != INVALID_HANDLE_VALUE) {
        info.dwFlags = STARTF_USESTDHANDLES;
        info.hStdInput = input;
        info.hStdOutput = log;
        info.hStdError = log;
    }
    PROCESS_INFORMATION process{};
    // CREATE_NO_WINDOW gives the session a hidden console that its Node and viewer children share.
    if (!CreateProcessW(python.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                        nullptr, project.c_str(), &info, &process)) {
        closeHandles();
        return fail(L"Could not start the compAInion voice environment. Run \"Setup.cmd\" in the compAInion folder again.");
    }
    closeHandles();
    CloseHandle(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    const bool finished = GetExitCodeProcess(process.hProcess, &code) != FALSE;
    CloseHandle(process.hProcess);
    if (!finished || code != 0) {
        std::wstring message = L"The voice session stopped with an error.\n\n";
        if (const auto tail = logTail(logFile); !tail.empty()) message += L"..." + tail + L"\n\n";
        message += L"Full log: " + logFile.native();
        return fail(message);
    }
    return 0;
}
#endif

fs::path systemPromptFile(const fs::path& executableDirectory) {
    const auto selected = environmentPath("WAIFU_SYSTEM_PROMPT_FILE");
    if (!selected.empty()) return selected;
    // The project folder this executable belongs to comes first, so an installed copy uses its own prompt.
    for (auto candidate = executableDirectory; !candidate.empty(); candidate = candidate.parent_path()) {
        if (fs::is_regular_file(candidate / "tools" / "voice_chat.py") &&
            fs::is_regular_file(candidate / "cissia-system-prompt.txt"))
            return candidate / "cissia-system-prompt.txt";
        if (candidate == candidate.root_path()) break;
    }
    if (const auto local = executableDirectory / "cissia-system-prompt.txt"; fs::is_regular_file(local)) return local;
    return pathFromUtf8(WAIFU_SYSTEM_PROMPT_PATH);
}

fs::path characterDirectory(const fs::path& executableDirectory) {
    if (const auto custom = environmentPath("WAIFU_CHARACTER_DIRECTORY"); !custom.empty()) return fs::absolute(custom);
#ifdef _WIN32
    if (const auto local = environmentPath("LOCALAPPDATA"); !local.empty()) return local / "WaifuAI" / "characters";
#endif
    return executableDirectory / "characters";
}

void drawFrame(GLFWwindow* window, waifu::Renderer& renderer, const waifu::Avatar& avatar, const Camera& camera,
               const waifu::RenderSettings& settings) {
    int width{}, height{};
    glfwGetFramebufferSize(window, &width, &height);
    auto trackingCamera = camera;
    trackingCamera.target += avatar.groundMotion();
    renderer.draw(avatar, trackingCamera.scene(width, height), width, height, settings);
}

void drawLiveFrame(waifu::Renderer& renderer, const waifu::Avatar& avatar, const Camera& camera,
                   const waifu::RenderSettings& settings, int width, int height, void* pixels) {
    auto trackingCamera = camera;
    trackingCamera.target += avatar.groundMotion();
    renderer.drawOverlay(avatar, trackingCamera.scene(width, height), width, height, settings, pixels);
}

// Head and shoulders on a transparent background, as a PNG.
std::string drawHeadshot(waifu::Renderer& renderer, const waifu::Avatar& avatar, const waifu::RenderSettings& settings) {
    constexpr int size = 512;
    const auto bounds = avatar.bounds();
    const float height = bounds.max.y - bounds.min.y;
    Camera camera;
    camera.frame(bounds);
    camera.pitch = 0.04f;
    if (avatar.facesBack()) camera.yaw += glm::pi<float>();
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size) * size * 4);
    const auto draw = [&](float shown) {
        camera.distance = shown * 0.5f / camera.verticalHalfFovTangent(1.0f);
        renderer.drawOverlay(avatar, camera.scene(size, size), size, size, settings, pixels.data());
    };
    // The first and last solid pixel of a row, counted from the top.
    const auto extent = [&](int row, int from, int to) {
        std::pair<int, int> result{size, -1};
        for (int x = from; x < to; ++x) {
            if (pixels[static_cast<std::size_t>((size - 1 - row) * size + x) * 4 + 3] < 128) continue;
            result.first = std::min(result.first, x);
            result.second = x;
        }
        return result;
    };
    glm::vec3 neck{};
    float head = 0.0f;
    if (const auto bone = avatar.head()) {
        neck = *bone;
        head = std::clamp(bounds.max.y - neck.y, height * 0.1f, height * 0.2f);
    } else {
        // No bone says where her head is, so read it from her outline: it ends where she is narrowest.
        const float shown = height * 1.3f;
        draw(shown);
        int top = 0;
        while (top < size && extent(top, 0, size).second < 0) ++top;
        const int tall = static_cast<int>(static_cast<float>(size) / 1.3f);
        int end = std::min(top + tall * 14 / 100, size - 1), narrowest = size;
        for (int row = top + tall * 8 / 100; row < std::min(top + tall * 32 / 100, size); ++row) {
            const auto [left, right] = extent(row, 0, size);
            if (right - left < narrowest) {
                narrowest = right - left;
                end = row;
            }
        }
        int left = size, right = 0;
        for (int row = top; row < end; ++row) {
            const auto edges = extent(row, 0, size);
            left = std::min(left, edges.first);
            right = std::max(right, edges.second);
        }
        const float unit = shown / size, aside = (static_cast<float>(left + right) * 0.5f - size * 0.5f) * unit;
        neck = camera.target + glm::vec3(std::cos(camera.yaw) * aside, shown * 0.5f - static_cast<float>(end) * unit, -std::sin(camera.yaw) * aside);
        head = static_cast<float>(end - top) * unit;
    }
    const float shown = head * 1.9f;
    // Look with room to spare first, to find where the hair really ends above the face.
    const float ceiling = neck.y + head * 1.5f;
    camera.target = {neck.x, ceiling - shown * 0.5f, neck.z};
    draw(shown);
    int empty = 0;
    while (empty < size && extent(empty, size / 3, size * 2 / 3).second < 0) ++empty;
    const float top = std::clamp(ceiling - shown * static_cast<float>(empty) / size, neck.y + head * 0.7f, neck.y + head * 1.3f);
    camera.target.y = top + shown * 0.05f - shown * 0.5f;
    draw(shown);
    // From premultiplied BGRA, bottom row first.
    std::vector<std::uint8_t> picture(pixels.size());
    for (std::size_t y = 0; y < size; ++y) {
        for (std::size_t x = 0; x < size; ++x) {
            const auto* from = &pixels[((size - 1 - y) * size + x) * 4];
            auto* to = &picture[(y * size + x) * 4];
            const int alpha = from[3];
            for (int c = 0; c < 3; ++c)
                to[c] = static_cast<std::uint8_t>(alpha ? std::min(255, (from[2 - c] * 255 + alpha / 2) / alpha) : 0);
            to[3] = static_cast<std::uint8_t>(alpha);
        }
    }
    std::string png;
    stbi_write_png_to_func([](void* to, void* data, int bytes) { static_cast<std::string*>(to)->append(static_cast<const char*>(data), static_cast<std::size_t>(bytes)); },
                           &png, size, size, 4, picture.data(), size * 4);
    if (png.empty()) throw std::runtime_error("Could not write the headshot");
    return png;
}

#ifdef _WIN32
void drawCornerPeekFrame(waifu::Renderer& renderer, const waifu::Avatar& avatar, const Camera& camera,
                         const waifu::RenderSettings& settings, waifu::DesktopOverlay::Surface surface,
                         const waifu::DesktopPresentation& presentation) {
    drawLiveFrame(renderer, avatar, camera, settings, surface.width, surface.height, surface.pixels);
    waifu::DesktopOverlay::composeCornerBackground(surface, presentation);
}

void drawCardFrame(waifu::Renderer& renderer, const waifu::Avatar& avatar, const Camera& camera,
                   const waifu::RenderSettings& settings, waifu::DesktopOverlay::Surface surface,
                   const waifu::DesktopPresentation& presentation) {
    drawLiveFrame(renderer, avatar, camera, settings, surface.width, surface.height, surface.pixels);
    waifu::DesktopOverlay::composeCard(surface, presentation.card);
}

class CornerPreview {
public:
    CornerPreview() {
        glGenTextures(1, &texture_);
        glBindTexture(GL_TEXTURE_2D, texture_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    ~CornerPreview() { glDeleteTextures(1, &texture_); }
    CornerPreview(const CornerPreview&) = delete;
    CornerPreview& operator=(const CornerPreview&) = delete;
    [[nodiscard]] GLuint texture() const { return texture_; }

    bool update(waifu::Renderer& renderer, const waifu::Avatar& avatar, const waifu::RenderSettings& settings,
                const std::optional<waifu::TuningPanel::CornerPreviewRequest>& request, double now) {
        if (!request) {
            presentation_.reset();
            return false;
        }
        const auto& [presentation, size, headroom] = *request;
        const int height = size + headroom;
        if (now < nextFrame_ && presentation == presentation_ && size == size_ && height == height_) return false;
        nextFrame_ = now + 1.0 / 30.0;
        presentation_ = presentation;
        Camera camera;
        camera.frameCornerPortrait(avatar.bounds(), presentation);
        pixels_.resize(static_cast<std::size_t>(size) * height * 4);
        if (presentation.card.enabled) {
            drawCardFrame(renderer, avatar, camera, settings, {size, size, pixels_.data()}, presentation);
        } else {
            drawCornerPeekFrame(renderer, avatar, camera, settings, {size, size, pixels_.data()}, presentation);
        }
        waifu::DesktopOverlay::composeThoughtBubble({size, height, pixels_.data()}, size,
                                                   presentation.thoughtBubble, "Thinking through a reply...");
        glBindTexture(GL_TEXTURE_2D, texture_);
        if (size != size_ || height != height_) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, height, 0, GL_BGRA, GL_UNSIGNED_BYTE, pixels_.data());
            size_ = size;
            height_ = height;
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size, height, GL_BGRA, GL_UNSIGNED_BYTE, pixels_.data());
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        return true;
    }

private:
    GLuint texture_{};
    int size_{};
    int height_{};
    double nextFrame_{};
    std::optional<waifu::DesktopPresentation> presentation_;
    std::vector<std::uint8_t> pixels_;
};
#endif

struct CompanionClips {
    waifu::AnimationRoles roles;
    // Indexed like SpeechStream::emotion(): neutral, happy, angry, sad, shy, surprise, think.
    std::array<std::optional<std::size_t>, 7> faces{};
};

CompanionClips companionClips(const waifu::Avatar& avatar) {
    CompanionClips result;
    constexpr std::string_view cissiaPrefix = "Cissia_Ani_";
    constexpr std::string_view velinaPrefix = "Velina_Ani_";
    constexpr std::string_view janePrefix = "JaneDoe_Default_Ani_";
    constexpr std::string_view facePrefix = "Gal_Facial_Blink_";
    constexpr std::string_view janeFacePrefix = "Galgame_Facial_Blink_";
    constexpr std::array<std::string_view, 7> faces{"", "Happy", "Angry", "Sad", "Shy", "Surprise", "Think"};
    for (std::size_t index = 0; index < avatar.clipCount(); ++index) {
        auto name = avatar.clipName(index);
        if (name == "Pheony_Ani_Gal_Facial_Blink_Idle") {
            result.faces[0] = index;
            continue;
        }
        if (name.starts_with(cissiaPrefix)) name.remove_prefix(cissiaPrefix.size());
        else if (name.starts_with(velinaPrefix)) name.remove_prefix(velinaPrefix.size());
        else if (name.starts_with(janePrefix)) name.remove_prefix(janePrefix.size());
        else if (name == "JaneDoe_Nocturne_Ani_Maincity_Idle") {
            result.roles.idle = index;
            continue;
        } else continue;
        if (name == "MC_Idle_Loop") result.roles.idle = index;
        if (name == "MC_Stand_Think_Loop" || name == "Galgame_Think_Start") result.roles.thinking = index;
        const auto prefix = name.starts_with(janeFacePrefix) ? janeFacePrefix : facePrefix;
        if (name.starts_with(prefix)) {
            const auto face = std::find(faces.begin() + 1, faces.end(), name.substr(prefix.size()));
            if (face != faces.end()) result.faces[static_cast<std::size_t>(face - faces.begin())] = index;
        }
    }
    return result;
}

#ifdef _WIN32
// Checks that a moved thought bubble is saved with the character and drawn where Studio shows it.
void verifyThoughtBubble(GLFWwindow* window) {
    using waifu::DesktopOverlay;
    auto fail = [](const char* message) { throw std::runtime_error(std::string("Thought bubble check: ") + message); };

    waifu::CornerPeekSettings saved;
    saved.cornerPeek = true;
    saved.thoughtBubble.enabled = true;
    saved.thoughtBubble.offsetX = 37;
    saved.thoughtBubble.offsetY = -55;
    // Values on both sides of one, so a clamp or a swapped field cannot pass by accident.
    saved.gradientAlphaFalloff = 0.4f;
    saved.gradientColorFalloff = 2.75f;
    const auto file = std::filesystem::temp_directory_path() /
                      ("waifu-thought-check-" + std::to_string(GetCurrentProcessId()) + ".cfg");
    saved.save(file);
    const auto loaded = waifu::CornerPeekSettings::load(file);
    std::string text;
    {
        std::ifstream in(file);
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    // Rewrites the file without its last `lines` lines, the way an older version would have saved it.
    const auto loadWithout = [&](int lines) {
        auto trimmed = text;
        for (int i = 0; i < lines; ++i) {
            trimmed.erase(trimmed.find_last_not_of('\n') + 1);
            trimmed.erase(trimmed.find_last_of('\n') + 1);
        }
        std::ofstream(file, std::ios::trunc) << trimmed;
        return waifu::CornerPeekSettings::load(file);
    };
    // Card mode adds four lines at the end (its options, then three colors). Files from before it end after the
    // gradient falloffs and keep the default card.
    constexpr int cardLines = 4;
    const auto beforeCard = loadWithout(cardLines);
    // Files saved before the falloff sliders end at the bubble offset and keep a falloff of one.
    const auto beforeFalloff = loadWithout(cardLines + 1);
    // Files saved before bubbles could move end at the microphone style and keep the default spot.
    const auto beforeOffset = loadWithout(cardLines + 2);
    std::filesystem::remove(file);
    if (!beforeCard || *beforeCard != saved) fail("a settings file without a card did not load with the default card");

    waifu::CornerPeekSettings cardSaved;
    cardSaved.card = {true, true, 333, 21, 5, false, false, false, 3, 0.8f, 0.6f,
                      {0.1f, 0.2f, 0.3f}, {0.4f, 0.5f, 0.6f}, {0.7f, 0.8f, 0.9f}};
    cardSaved.cornerPeek = false;
    const auto cardFile = std::filesystem::temp_directory_path() /
                          ("waifu-card-check-" + std::to_string(GetCurrentProcessId()) + ".cfg");
    cardSaved.save(cardFile);
    const auto cardLoaded = waifu::CornerPeekSettings::load(cardFile);
    std::filesystem::remove(cardFile);
    if (!cardLoaded || *cardLoaded != cardSaved) fail("the card settings did not survive saving");
    if (!loaded || *loaded != saved) fail("the bubble offset or gradient falloff did not survive saving");
    auto expectedBeforeFalloff = saved;
    expectedBeforeFalloff.gradientAlphaFalloff = expectedBeforeFalloff.gradientColorFalloff = 1.0f;
    if (!beforeFalloff || *beforeFalloff != expectedBeforeFalloff)
        fail("a settings file without falloff did not load with a falloff of one");
    auto expectedBeforeOffset = expectedBeforeFalloff;
    expectedBeforeOffset.thoughtBubble.offsetX = expectedBeforeOffset.thoughtBubble.offsetY = 0;
    if (!beforeOffset || *beforeOffset != expectedBeforeOffset)
        fail("an older settings file did not load with the default spot");

    waifu::DesktopPresentation presentation;
    presentation.cornerPeek = true;
    presentation.thoughtBubble.enabled = true;
    const auto layout = DesktopOverlay::previewLayout(window, presentation);
    const int size = layout.size, height = layout.size + layout.headroom;
    const auto draw = [&](const waifu::ThoughtBubbleSettings& style) {
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size) * height * 4);
        for (std::size_t i = 0; i < static_cast<std::size_t>(size) * size * 4; i += 4)
            pixels[i] = pixels[i + 1] = pixels[i + 2] = 100, pixels[i + 3] = 255; // An opaque portrait.
        DesktopOverlay::composeThoughtBubble({size, height, pixels.data()}, size, style, "Thinking through a reply...");
        for (std::size_t i = 0; i < pixels.size(); i += 4)
            if (std::max({pixels[i], pixels[i + 1], pixels[i + 2]}) > pixels[i + 3]) fail("non-premultiplied pixel");
        return pixels;
    };
    // Bottom-up rows, as the overlay stores them.
    const auto at = [&](const std::vector<std::uint8_t>& pixels, int x, int top) {
        return pixels.data() + (static_cast<std::size_t>(height - 1 - top) * size + x) * 4;
    };

    const auto standard = DesktopOverlay::thoughtBubbleBounds(size, height, size, presentation.thoughtBubble);
    const auto first = draw(presentation.thoughtBubble);
    if (!standard || standard->top + standard->height > layout.headroom ||
        std::abs(standard->left * 2 + standard->width - size) > 1)
        fail("the default bubble is not centered above the portrait");
    if (at(first, size / 2, standard->top + standard->height / 2)[3] == 0) fail("the default bubble was not drawn");
    for (std::size_t i = 0; i < static_cast<std::size_t>(size) * size * 4; i += 4)
        if (first[i] != 100 || first[i + 1] != 100 || first[i + 2] != 100 || first[i + 3] != 255)
            fail("the default bubble changed the portrait");

    auto moved = presentation.thoughtBubble;
    moved.offsetX = 60;
    moved.offsetY = -200;
    DesktopOverlay::clampThoughtOffset(moved, size);
    const auto shifted = DesktopOverlay::thoughtBubbleBounds(size, height, size, moved);
    const auto second = draw(moved);
    if (!shifted || shifted->left - standard->left != moved.offsetX || shifted->top - standard->top != -moved.offsetY)
        fail("the moved bubble is not where Studio shows it");
    for (int top = 0; top < layout.headroom; ++top)
        if (at(second, size / 2, top)[3] != 0) fail("a lowered bubble left pixels above the portrait");
    const auto* center = at(second, shifted->left + shifted->width / 2, shifted->top + shifted->height / 2);
    if (center[3] != 255 || (center[0] == 100 && center[1] == 100 && center[2] == 100))
        fail("the lowered bubble was not drawn over the portrait");
    if (at(second, 2, height - 3)[0] != 100) fail("the lowered bubble covered the rest of the portrait");

    auto extreme = presentation.thoughtBubble;
    extreme.offsetX = 10000;
    extreme.offsetY = -10000;
    DesktopOverlay::clampThoughtOffset(extreme, size);
    const auto clamped = DesktopOverlay::thoughtBubbleBounds(size, height, size, extreme);
    if (!clamped || clamped->left + clamped->width > size || clamped->top + clamped->height > height)
        fail("an extreme offset placed the bubble outside the overlay");
    std::cout << "Thought bubble moved by " << moved.offsetX << ", " << moved.offsetY
              << " px and stayed inside the overlay\n";
}

// Checks that quiet and loud microphones fill the meter alike, noise does not, and the wave moves evenly.
void verifyMicrophoneMeter() {
    using waifu::MicrophoneMeter;
    auto check = [](bool passed, const char* message) {
        if (!passed) throw std::runtime_error(std::string("Microphone meter check: ") + message);
    };
    // Four seconds of syllables with pauses over constant noise, then the tallest column of the last second.
    const auto tallest = [](float speech, float noise) {
        MicrophoneMeter meter;
        float tallest = 0.0f;
        for (int block = 0; block < 125; ++block) {
            meter.add(noise + (block % 10 < 6 ? speech : 0.0f));
            for (int frame = 0; frame < 2; ++frame) meter.advance(0.016f);
            if (block > 94) tallest = std::max(tallest, meter.level(MicrophoneMeter::columns / 2));
        }
        return tallest;
    };
    const float quiet = tallest(0.006f, 0.0004f), loud = tallest(0.12f, 0.002f), noise = tallest(0.0f, 0.001f);
    check(quiet > 0.7f && loud > 0.7f, "speech does not fill the meter");
    check(std::abs(quiet - loud) < 0.15f, "a quiet microphone looks different from a loud one");
    check(noise < 0.1f, "room noise is shown as speech");
    // One peak crossing the meter: no column may jump between two frames of a 144 Hz display.
    MicrophoneMeter meter;
    std::array<float, MicrophoneMeter::columns> before{};
    float largest = 0.0f;
    for (int frame = 0; frame < 200; ++frame) {
        if (frame == 0) meter.add(0.1f);
        if (frame == 14) meter.silence();
        meter.advance(1.0f / 144.0f);
        for (int column = 0; column < MicrophoneMeter::columns; ++column) {
            const float level = meter.level(column);
            largest = std::max(largest, std::abs(level - std::exchange(before[column], level)));
        }
    }
    check(largest > 0.0f && largest < 0.15f, "the wave jumps between frames");
    std::cout << "Microphone meter: quiet " << quiet << ", loud " << loud << ", noise " << noise
              << ", largest step " << largest << '\n';
}

// Checks that the live captions wrap, keep their size limit, and draw letters outside ASCII.
void verifyTranscript() {
    using waifu::TranscriptOverlay;
    auto fail = [](const char* message) { throw std::runtime_error(std::string("Transcript check: ") + message); };
    const auto draw = [&](std::string_view text) {
        const auto picture = TranscriptOverlay::draw(text, 1.5f);
        for (std::size_t i = 0; i < picture.pixels.size(); i += 4) {
            const auto* pixel = picture.pixels.data() + i;
            if (std::max({pixel[0], pixel[1], pixel[2]}) > pixel[3]) fail("non-premultiplied pixel");
        }
        return picture;
    };
    if (draw("Hello there").lines != 1) fail("a short text did not fit on one line");
    std::string words;
    for (int i = 0; i < 80; ++i) words += "several words ";
    const auto full = draw(words);
    if (full.lines != TranscriptOverlay::maxLines) fail("a long text did not stop at the line limit");
    if (draw(words + "ending").pixels == full.pixels) fail("the newest words are not visible");
    if (draw(std::string(300, 'w')).lines < 2) fail("a word wider than the box did not wrap");
    if (draw("\xC3\xA9t\xC3\xA9").pixels == draw("ete").pixels) fail("accented letters were not drawn");
    std::cout << "Live transcript wrapped to " << full.lines << " lines at " << full.width << 'x' << full.height << " px\n";

    // Messages from the app, read from a file as the voice process writes it. Time is passed in.
    const auto file = std::filesystem::temp_directory_path() /
        ("waifu-transcript-" + std::to_string(GetCurrentProcessId()) + ".txt");
    const auto write = [&](std::string_view content) { std::ofstream(file, std::ios::trunc) << content; };
    write("1 notice\nLeft over\n");
    TranscriptOverlay overlay(file);
    if (overlay.advance(10.0, true)) fail("a message from an earlier run appeared");
    write("2 notice\nHalf writ");
    if (overlay.advance(11.0, false)) fail("a half-written file was shown");
    write("2 notice\nHalf written\n");
    if (!overlay.advance(12.0, false)) fail("a message did not show while turned off");
    write("3 clear\n\n");
    if (!overlay.advance(15.9, false)) fail("clearing removed a message");
    if (overlay.advance(16.1, false)) fail("a message stayed longer than 4 seconds");
    write("4 notice\nAgain\n");
    overlay.advance(20.0, true);
    write("5 live\nWords\n");
    // Words stay longer than a message and hide when turned off.
    if (!overlay.advance(21.0, true) || !overlay.advance(26.0, true)) fail("new words did not replace a message");
    if (overlay.advance(26.1, false)) fail("words showed while turned off");
    write("6 notice\nKept\n");
    overlay.advance(27.0, true);
    write("not a transcript");
    if (!overlay.advance(28.0, true)) fail("a malformed file was not ignored");
    std::filesystem::remove(file);
}
// Checks the word list, and that the question about a word can be answered with the mouse.
void verifyDictationWords(GLFWwindow* studio) {
    auto check = [](bool passed, const char* message) {
        if (!passed) throw std::runtime_error(std::string("Dictation words check: ") + message);
    };
    const auto directory = fs::temp_directory_path() / ("waifu-words-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(directory);
    const auto write = [&](const char* name, std::string_view text) { std::ofstream(directory / name) << text; };
    write("dictation-question.txt", "1\told\tolder\n");
    {
        waifu::VoiceControls voice(directory);
        voice.setDictationLearning(true);
        double now = 1.0;
        const auto sample = [&] { voice.sampleStatus(now += 1.0); };
        sample();
        check(!voice.dictationQuestion, "a question from an earlier run was asked");
        write("dictation-question.txt", "2\tVersal\tVer");
        sample();
        check(!voice.dictationQuestion, "a half-written question was asked");
        write("dictation-question.txt", "2\tVersal\tVercel\n");
        sample();
        check(voice.dictationQuestion && voice.dictationQuestion->correct == "Vercel", "the question was not read");
        voice.answerDictationQuestion(true);
        sample();
        check(!voice.dictationQuestion, "an answered question was asked again");
        voice.saveDictationWord({" cube\tcuttle ", "kubectl"});
        voice.saveDictationWord({"versal", "Vercel Inc"});
        voice.saveDictationWord({"", "nothing"});
        check(voice.dictationWords.size() == 2 && voice.dictationWords[0].correct == "Vercel Inc", "a word was listed twice");
        voice.saveDictationWord({"Versel", "Vercel"}, 0);
        write("dictation-question.txt", "3\tJon\tJohn\n");
        sample();
        voice.answerDictationQuestion(false);
    }
    waifu::VoiceControls again(directory);
    check(again.dictationLearning && again.dictationWords.size() == 2 && again.dictationWords[0].heard == "Versel" &&
          again.dictationWords[1].heard == "cube cuttle", "the words were not saved");
    again.removeDictationWord(0);
    check(again.dictationWords.size() == 1, "a word was not removed");
    std::ifstream declined(directory / "dictation-declined.txt");
    std::string line;
    check(std::getline(declined, line) && line == "Jon\tJohn", "a refused word was not remembered");
    declined.close();
    fs::remove_all(directory);

    const std::string question = "Always write \xE2\x80\x9CVercel\xE2\x80\x9D instead of \xE2\x80\x9CVersal\xE2\x80\x9D?";
    const auto picture = waifu::QuestionOverlay::draw(question, 1.0f);
    for (std::size_t i = 0; i < picture.pixels.size(); i += 4) {
        const auto* pixel = picture.pixels.data() + i;
        check(std::max({pixel[0], pixel[1], pixel[2]}) <= pixel[3], "non-premultiplied pixel");
    }
    using Answer = waifu::QuestionOverlay::Answer;
    waifu::QuestionOverlay overlay;
    double now = 100.0;
    const auto run = [&](double seconds) {
        for (const double end = now + seconds; now < end;)
            if (const auto answer = overlay.update(now += 0.05, question, false, false, studio); answer != Answer::None) return answer;
        return Answer::None;
    };
    check(run(0.2) == Answer::None, "it was answered by itself");
    const auto window = FindWindowW(L"compAInionQuestion", nullptr);
    check(window != nullptr, "the question did not appear");
    RECT area{};
    GetWindowRect(window, &area);
    const float scale = static_cast<float>(area.right - area.left) / static_cast<float>(waifu::QuestionOverlay::draw(question, 1.0f).width);
    const auto click = [&](float x) {
        const auto at = MAKELPARAM(std::lround(x * scale), std::lround(75.0f * scale));
        SendMessageW(window, WM_LBUTTONDOWN, 0, at);
        SendMessageW(window, WM_LBUTTONUP, 0, at);
    };
    click(350.0f);
    check(run(0.1) == Answer::None, "a click just after it appeared answered it");
    run(0.5);
    click(100.0f);
    check(run(0.1) == Answer::None, "a click beside the buttons answered it");
    click(350.0f);
    check(run(0.1) == Answer::Yes, "Yes did not work");
    click(265.0f);
    check(run(0.1) == Answer::No, "No did not work");
    check(run(20.0) == Answer::Ignored, "it did not go away by itself");
    std::cout << "Dictation words and their question work\n";
}
// Checks when the dictation shortcut starts, keeps and drops a recording, and which shortcuts it accepts.
void verifyDictation() {
    using waifu::DictationEvent;
    using waifu::Shortcut;
    auto check = [](bool passed, const char* message) {
        if (!passed) throw std::runtime_error(std::string("Dictation check: ") + message);
    };
    const auto step = [&](waifu::DictationTrigger& trigger, bool down, bool otherKey, bool modifierOnly, bool toggle,
                          double now, DictationEvent expected, const char* message) {
        check(trigger.update(down, otherKey, modifierOnly, toggle, now) == expected, message);
    };
    using enum DictationEvent;
    {
        waifu::DictationTrigger hold;
        step(hold, false, false, false, false, -1.0, None, "an idle key did something");
        step(hold, true, false, false, false, 0.0, Start, "Hold did not start");
        step(hold, false, false, false, false, 0.2, Cancel, "a short hold was not cancelled");
        step(hold, true, false, false, false, 1.0, Start, "Hold did not start again");
        step(hold, false, false, false, false, 1.5, Stop, "Hold did not stop on release");
        check(!hold.recording(), "Hold kept recording");
    }
    {
        waifu::DictationTrigger toggle;
        step(toggle, false, false, false, true, -1.0, None, "an idle key did something");
        step(toggle, true, false, false, true, 0.0, Start, "Toggle did not start");
        step(toggle, false, false, false, true, 0.1, None, "Toggle stopped on release");
        check(toggle.recording(), "Toggle did not keep recording");
        step(toggle, true, false, false, true, 1.0, Stop, "Toggle did not stop on the next press");
    }
    {
        waifu::DictationTrigger chord;
        step(chord, false, false, true, false, -1.0, None, "an idle modifier did something");
        step(chord, true, false, true, false, 0.0, Start, "a lone modifier did not start");
        step(chord, true, true, true, false, 0.5, Cancel, "another key did not cancel a lone modifier");
        step(chord, true, false, true, false, 0.6, None, "it restarted while the modifier was held");
        step(chord, false, true, true, false, 0.7, None, "it restarted while the other key was held");
        step(chord, true, false, true, false, 0.8, None, "it restarted before every key was released");
        step(chord, false, false, true, false, 0.9, None, "releasing after a cancel did something");
        step(chord, true, false, true, false, 1.0, Start, "a lone modifier did not work again");
        step(chord, false, false, true, false, 2.0, Stop, "a lone modifier did not stop");
    }
    {
        // Dictating with a tapped Right Ctrl, then copying something with it, must not paste.
        waifu::DictationTrigger chord;
        step(chord, false, false, true, true, -1.0, None, "an idle modifier did something");
        step(chord, true, false, true, true, 0.0, Start, "a toggled modifier did not start");
        step(chord, false, false, true, true, 0.1, None, "a toggled modifier stopped on release");
        step(chord, false, true, true, true, 0.5, None, "typing stopped a toggled recording");
        step(chord, false, false, true, true, 0.6, None, "typing stopped a toggled recording");
        check(!chord.stopping(), "a modifier was seen stopping before it was pressed");
        step(chord, true, false, true, true, 1.0, None, "a modifier stopped before it was known to be alone");
        check(chord.stopping(), "the press that may stop a toggled recording was not reported");
        step(chord, true, true, true, true, 1.1, None, "a shortcut of the other app stopped a toggled recording");
        step(chord, false, false, true, true, 1.2, None, "a shortcut of the other app stopped a toggled recording");
        step(chord, true, false, true, true, 2.0, None, "a modifier stopped before it was released");
        step(chord, false, false, true, true, 2.1, Stop, "a toggled modifier did not stop");
    }
    for (const bool toggle : {false, true}) {
        waifu::DictationTrigger held;
        step(held, true, false, false, toggle, 0.0, None, "a key already held started a recording");
        check(!held.recording(), "a key already held started a recording");
    }
    const auto valid = [](int key, int modifiers = 0) { return waifu::validDictationShortcut(Shortcut{key, modifiers}); };
    check(valid(GLFW_KEY_UNKNOWN) && valid(GLFW_KEY_RIGHT_CONTROL) && valid(GLFW_KEY_F8) &&
              valid(GLFW_KEY_D, GLFW_MOD_CONTROL | GLFW_MOD_ALT) && valid(GLFW_KEY_PAUSE) &&
              valid(GLFW_KEY_V, GLFW_MOD_CONTROL | GLFW_MOD_ALT),
          "a usable shortcut was rejected");
    check(!valid(GLFW_KEY_D) && !valid(GLFW_KEY_D, GLFW_MOD_SHIFT) && !valid(GLFW_KEY_SPACE) && !valid(GLFW_KEY_ENTER),
          "a typing key was accepted");
    check(!valid(GLFW_KEY_V, GLFW_MOD_CONTROL), "the paste shortcut was accepted");
    std::cout << "Dictation shortcut rules hold\n";
}
#endif

void verifyRendering(GLFWwindow* window, waifu::Renderer& renderer, waifu::Avatar& avatar, const Camera& camera,
                     waifu::RenderSettings settings, bool live) {
    int width{}, height{};
    glfwGetFramebufferSize(window, &width, &height);
    if (width <= 0 || height <= 0) throw std::runtime_error("Smoke test has no framebuffer");
    const auto pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);

    if (avatar.clipCount()) avatar.pose(0, 0.0f);
    if (live) {
        std::vector<std::uint8_t> first(pixels * 4), second(pixels * 4);
        drawLiveFrame(renderer, avatar, camera, settings, width, height, first.data());
        std::size_t clearPixels = 0, modelPixels = 0;
        for (std::size_t i = 0; i < first.size(); i += 4) {
            const auto alpha = first[i + 3];
            if (alpha == 0) ++clearPixels;
            if (alpha == 255) ++modelPixels;
            if (std::max({first[i], first[i + 1], first[i + 2]}) > alpha) {
                throw std::runtime_error("Live smoke test found a non-premultiplied overlay pixel");
            }
        }
        if (clearPixels < pixels / 2 || modelPixels == 0 || first[3] != 0) {
            throw std::runtime_error("Live smoke test did not render a model over a transparent background");
        }
        if (avatar.clipCount()) {
            avatar.pose(0, avatar.clipDuration(0) * 0.37f);
            drawLiveFrame(renderer, avatar, camera, settings, width, height, second.data());
            if (first == second) throw std::runtime_error("Live smoke test animation did not change pixels");
        }
#ifdef _WIN32
        const waifu::DesktopPresentation presentation;
        Camera portrait;
        portrait.frameCornerPortrait(avatar.bounds(), presentation);
        constexpr int size = 440;
        std::vector<std::uint8_t> bubble(size * size * 4);
        drawCornerPeekFrame(renderer, avatar, portrait, settings, {size, size, bubble.data()}, presentation);
        std::size_t haloPixels = 0, portraitPixels = 0;
        for (std::size_t i = 0; i < bubble.size(); i += 4) {
            const auto alpha = bubble[i + 3];
            if (alpha > 0 && alpha < 150) ++haloPixels;
            if (alpha == 255) ++portraitPixels;
            if (std::max({bubble[i], bubble[i + 1], bubble[i + 2]}) > alpha) {
                throw std::runtime_error("Corner Peek smoke test found a non-premultiplied pixel");
            }
        }
        if (bubble[3] != 0 || bubble[bubble.size() - 1] != 0 ||
            haloPixels < size * size / 10 || portraitPixels < size * size / 20) {
            throw std::runtime_error("Corner Peek smoke test did not render a portrait over a fading gradient");
        }
        std::cout << "Corner Peek rendered " << portraitPixels << " opaque portrait pixels and " << haloPixels
                  << " partially transparent pixels\n";
        {
            waifu::DesktopPresentation cardPresentation;
            cardPresentation.card.enabled = true;
            const int cardSize = cardPresentation.card.size + 2 * waifu::DesktopOverlay::cardMargin(cardPresentation.card);
            std::vector<std::uint8_t> card(static_cast<std::size_t>(cardSize) * cardSize * 4);
            drawCardFrame(renderer, avatar, portrait, settings, {cardSize, cardSize, card.data()}, cardPresentation);
            std::size_t solid = 0;
            for (std::size_t i = 0; i < card.size(); i += 4) {
                if (card[i + 3] == 255) ++solid;
                if (std::max({card[i], card[i + 1], card[i + 2]}) > card[i + 3])
                    throw std::runtime_error("Card smoke test found a non-premultiplied pixel");
            }
            const auto centre = card.data() + (static_cast<std::size_t>(cardSize / 2) * cardSize + cardSize / 2) * 4;
            if (card[3] != 0 || centre[3] != 255 || solid < static_cast<std::size_t>(cardSize) * cardSize / 2)
                throw std::runtime_error("Card smoke test did not draw an opaque card with clear corners");
            std::cout << "Card rendered " << solid << " opaque pixels\n";
        }
        verifyThoughtBubble(window);
        verifyMicrophoneMeter();
        verifyTranscript();
        verifyDictation();
        verifyDictationWords(window);
#endif
        if (glGetError() != GL_NO_ERROR) throw std::runtime_error("Live smoke test failed with an OpenGL error");
        std::cout << "Live overlay rendered " << modelPixels << " opaque model pixels and " << clearPixels
                  << " transparent pixels\n";
        return;
    }
    drawFrame(window, renderer, avatar, camera, settings);
    // Isolate the avatar for the pixel check even when the configured floor covers the frame.
    settings.floor.enabled = false;
    drawFrame(window, renderer, avatar, camera, settings);
    std::vector<std::uint8_t> first(pixels * 4), second(pixels * 4);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, first.data());
    std::size_t drawnPixels = 0;
    for (std::size_t i = 0; i < first.size(); i += 4) {
        // Compare against the clear color in the lower left corner.
        if (!std::equal(first.begin() + i, first.begin() + i + 4, first.begin())) ++drawnPixels;
    }
    if (!drawnPixels) throw std::runtime_error("Smoke test rendered only the background");
    bool changed = false;
    if (avatar.clipCount()) {
        avatar.pose(0, avatar.clipDuration(0) * 0.37f);
        drawFrame(window, renderer, avatar, camera, settings);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, second.data());
        changed = first != second;
    }
    if (const auto error = glGetError(); error != GL_NO_ERROR) {
        throw std::runtime_error("Smoke test OpenGL error " + std::to_string(error));
    }
    std::cout << "Rendered " << drawnPixels << " model pixels";
    if (avatar.clipCount()) std::cout << ", first clip changed pixels: " << (changed ? "yes" : "no");
    std::cout << "\nMSAA " << renderer.actualSamples() << " / " << settings.aa.msaa
              << " requested, shadow map " << renderer.actualShadowResolution() << " px\n";

    if (avatar.hasSpeechMorphs()) {
        avatar.pose(0, 0.0f);
        drawFrame(window, renderer, avatar, camera, settings);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, first.data());
        avatar.setSpeechViseme(0, 0.10f);
        avatar.pose(0, 0.0f);
        drawFrame(window, renderer, avatar, camera, settings);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, second.data());
        if (first == second) throw std::runtime_error("Speech morph did not change model pixels");
        avatar.setSpeechViseme(14, 1.0f);
        avatar.pose(0, 0.0f);
        std::cout << "Speech morph changed model pixels\n";
    }

    if (const auto happy = companionClips(avatar).faces[1]) {
        avatar.pose(0, 0.0f);
        drawFrame(window, renderer, avatar, camera, settings);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, first.data());
        for (int step = 0; step < 20; ++step) avatar.setEmotion(happy, 0.05f);
        avatar.pose(0, 0.0f);
        drawFrame(window, renderer, avatar, camera, settings);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, second.data());
        if (first == second) throw std::runtime_error("Companion emotion layer did not change model pixels");
        for (int step = 0; step < 20; ++step) avatar.setEmotion(std::nullopt, 0.05f);
        avatar.pose(0, 0.0f);
        std::cout << "Companion facial animation changed model pixels over the idle clip\n";
    }

    // Every workspace, as Studio draws it.
    waifu::TuningPanel panel(window);
    studio::app.uncovered = studio::app.opened = true;
    ui::still = true;
    auto view = waifu::RenderView::Final;
    std::size_t clip = 0;
    float time = 0.0f;
    bool paused = true, looping = true;
    const std::string model = "Smoke test";
    waifu::AnimationRoles roles;
    std::set<std::vector<std::uint8_t>> pictures;
    const auto drawStudio = [&] {
        for (int frame = 0; frame < 4; ++frame) { // Panels settle over a few frames.
            panel.beginFrame();
            panel.setFrame(settings, view, renderer, avatar, clip, nullptr, model, &roles);
            panel.drawInterface(clip, time, paused, looping);
            studio::stage.draw({renderer, avatar, settings, view, studio::app.backdrop, false, true}, width, height);
            panel.render();
        }
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, first.data());
        return pictures.insert(first).second;
    };
    for (std::size_t index = 0; index < studio::workspaceNames.size(); ++index) {
        studio::app.workspace = static_cast<studio::Workspace>(index);
        if (!drawStudio()) throw std::runtime_error("Studio did not draw its " + studio::workspaceNames[index] + " workspace");
    }
    panel.toggle();
    if (!drawStudio()) throw std::runtime_error("Hiding Studio's panels changed nothing");
    if (glGetError() != GL_NO_ERROR) throw std::runtime_error("Studio smoke test failed with an OpenGL error");
    std::cout << "Studio drew all " << studio::workspaceNames.size() << " workspaces\n";
}

void runViewer(const fs::path& initialModel, bool smokeTest, const fs::path& settingsPath, bool settingsOptional,
               const fs::path& presetDirectory, unsigned speechSampleRate,
               const fs::path& voiceDirectory, const fs::path& shaderDirectory, bool startLive,
               const fs::path& systemPromptPath, const fs::path& charactersPath, bool restoreCharacter) {
    // Scripted runs have a clock of their own, so every run draws the same frames.
    const auto clock = [] { return studio::capturing() ? ui::playback.clock : glfwGetTime(); };
    const bool speechEnabled = speechSampleRate != 0;
#ifndef _WIN32
    if (speechEnabled) throw std::runtime_error("Speech stream playback is currently supported on Windows");
    if (startLive) throw std::runtime_error("Live mode is currently supported on Windows");
#endif
    auto settings = waifu::loadRenderSettings(settingsPath, settingsOptional);
    glfwSetErrorCallback([](int, const char* message) { std::cerr << "GLFW: " << message << '\n'; });
    if (!glfwInit()) throw std::runtime_error("Could not initialize GLFW");
    struct GlfwLifetime { ~GlfwLifetime() { glfwTerminate(); } } glfwLifetime;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
    const bool testing = smokeTest || studio::capturing(); // In a hidden window, whatever the monitor.
    glfwWindowHint(GLFW_VISIBLE, startLive || testing ? GLFW_FALSE : GLFW_TRUE);
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, testing ? GLFW_FALSE : GLFW_TRUE);
    const std::unique_ptr<GLFWwindow, decltype(&glfwDestroyWindow)> window(
        glfwCreateWindow(1440, 900, "compAInion Studio", nullptr, nullptr),
        glfwDestroyWindow);
    if (!window) throw std::runtime_error("Could not create an OpenGL 3.3 core window");
    auto* handle = window.get();
    glfwSetWindowSizeLimits(handle, 820, 520, GLFW_DONT_CARE, GLFW_DONT_CARE);
    if (!testing) {
        if (auto* monitor = glfwGetPrimaryMonitor()) {
            int workX{}, workY{}, workWidth{}, workHeight{};
            int width{}, height{}, left{}, top{}, right{}, bottom{};
            glfwGetMonitorWorkarea(monitor, &workX, &workY, &workWidth, &workHeight);
            glfwGetWindowSize(handle, &width, &height);
            glfwGetWindowFrameSize(handle, &left, &top, &right, &bottom);
            const int fittedWidth = std::min(width, workWidth - left - right);
            const int fittedHeight = std::min(height, workHeight - top - bottom);
            if (fittedWidth > 0 && fittedHeight > 0 && (width != fittedWidth || height != fittedHeight)) {
                glfwSetWindowSize(handle, fittedWidth, fittedHeight);
                glfwSetWindowPos(handle, workX + left, workY + top);
            }
        }
    }
#ifdef _WIN32
    // Before the panels, whose ImGui backend hooks the window too and has to let go of it first.
    std::optional<waifu::WindowFrame> windowFrame;
    if (!testing) windowFrame.emplace(handle);
#endif
    glfwMakeContextCurrent(handle);
    if (!gladLoadGL(glfwGetProcAddress)) throw std::runtime_error("Could not load OpenGL");
    bool appliedVsync = !testing && settings.vsync;
    glfwSwapInterval(appliedVsync ? 1 : 0);
    glEnable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 1); // Black from the first moment, like the loading picture.
    glClear(GL_COLOR_BUFFER_BIT);
    glfwSwapBuffers(handle);
    std::cout << "OpenGL " << glGetString(GL_VERSION) << " / " << glGetString(GL_RENDERER) << '\n';
    waifu::Renderer renderer(shaderDirectory);

    Input input;
    glfwSetWindowUserPointer(handle, &input);
    glfwSetDropCallback(handle, [](GLFWwindow* source, int count, const char** paths) {
        try {
            if (count > 0) {
                static_cast<Input*>(glfwGetWindowUserPointer(source))->nextModel = pathFromUtf8(paths[0]);
            }
        } catch (const std::exception& error) {
            std::cerr << "Could not read dropped path: " << error.what() << '\n';
        }
    });

    std::unique_ptr<waifu::Avatar> avatar;
    Camera camera;
    std::string modelName, loadError;
    fs::path modelPath;
    std::size_t clip = 0;
    CompanionClips animation;
    auto& [voiceIdle, voiceThink] = animation.roles;
    std::optional<std::size_t> voiceTarget, pendingVoiceTarget;
    // Animations Cissia picked herself: a resting loop that replaces idle, or a one-off that then returns.
    std::optional<std::size_t> chosenRest, chosenOnce;
    bool switchNow = false;
    // Hold gestures toggle: a gesture chosen mid-speech loops until she finishes talking.
    bool gestureHeld = false;
    double lastSpokeAt = 0.0;
    const auto isGestureClip = [](std::string_view name) {
        constexpr std::string_view words[]{"_Surprise", "_Shy", "_Angry", "_Sad", "_Think"};
        return std::ranges::any_of(words, [&](auto word) { return name.find(word) != std::string_view::npos; });
    };
    // Clips whose name marks a one-off reaction or movement play once; everything else can loop.
    const auto playsOnce = [](std::string_view name) {
        if (name.find("_Start") != std::string_view::npos) return true;
        constexpr std::string_view janeDefault = "JaneDoe_Default_Ani_";
        if (name.starts_with(janeDefault)) {
            name.remove_prefix(janeDefault.size());
            return name.starts_with("Taunt") || (name.starts_with("UI_") && name != "UI_MainPage_01") ||
                   name == "QuestStart" || name == "Run_End" || name == "Walk_End_Interact";
        }
        return name == "JaneDoe_Nocturne_Ani_MainCity_TurnBack";
    };
    // Body animations Cissia may choose from. Facial-only clips are left out: they would snap her body.
    const auto selectable = [](std::string_view name) { return name.find("_Facial_") == std::string_view::npos; };
    const auto publishAnimations = [&] {
        if (voiceDirectory.empty()) return;
        const auto path = voiceDirectory / "animations.txt";
        auto staging = path;
        staging += ".tmp";
        {
            std::ofstream out(staging);
            for (std::size_t i = 0; i < avatar->clipCount(); ++i) {
                const auto name = avatar->clipName(i);
                if (selectable(name) && name.find_first_of("\t\r\n") == std::string_view::npos)
                    out << name << '\t' << (playsOnce(name) ? "once" : "loop") << '\n';
            }
        }
        std::error_code error;
        fs::rename(staging, path, error);
    };
    float time = 0.0f;
    float previewTime = 0.0f;
    bool paused = false;
    bool looping = true;
    const auto installModel = [&](std::unique_ptr<waifu::Avatar> replacement, const fs::path& path) {
        modelName = utf8(path.filename());
        modelPath = fs::absolute(path);
        camera.frame(replacement->bounds());
        avatar = std::move(replacement);
        animation = companionClips(*avatar);
        chosenRest.reset();
        chosenOnce.reset();
        voiceTarget.reset();
        pendingVoiceTarget.reset();
        publishAnimations();
        loadError.clear();
        clip = 0;
        time = 0.0f;
        previewTime = 0.0f;
        paused = false;
        std::cout << modelName << ": " << avatar->triangleCount() << " triangles, "
                  << avatar->clipCount() << " animation clips\n";
    };
    // While the studio starts, the loading picture keeps moving. Set below, once there's something to draw it with.
    std::function<std::unique_ptr<waifu::Avatar>(const fs::path&)> readModel = [](const fs::path& path) { return std::make_unique<waifu::Avatar>(path); };
    const auto loadModel = [&](const fs::path& path) { installModel(readModel(path), path); };
    if (smokeTest) {
        loadModel(initialModel);
        verifyRendering(handle, renderer, *avatar, camera, settings, startLive);
        return;
    }

#ifdef _WIN32
    std::optional<waifu::SpeechStream> speech;
    if (speechEnabled) speech.emplace(speechSampleRate);
    // The phone app's picture of her: only set when the phone bridge is on (tools/remote_bridge.py).
    const auto remoteView = waifu::RemoteView::fromEnvironment();
    // Created only once the toggle is on, so with it off no thread or COM work exists at all.
    std::optional<waifu::AppDucker> ducker;
#endif
    auto configDirectory = fs::absolute(settingsPath).parent_path();
#ifdef _WIN32
    const auto localAppData = environmentPath("LOCALAPPDATA");
    if (!localAppData.empty()) configDirectory = localAppData / "WaifuAI";
#else
    if (const auto config = environmentPath("XDG_CONFIG_HOME"); !config.empty()) {
        configDirectory = config / "WaifuAI";
    } else if (const auto userDirectory = environmentPath("HOME"); !userDirectory.empty()) {
        configDirectory = userDirectory / ".config" / "WaifuAI";
    }
#endif
    waifu::TuningPanel tuning(handle, configDirectory);
#ifdef _WIN32
    if (windowFrame) tuning.setWindowFrame(&*windowFrame);
#endif
    input.tuning = &tuning;
    input.previousKeyCallback = glfwSetKeyCallback(handle, [](GLFWwindow* window, int key, int scan, int action, int mods) {
        auto& current = *static_cast<Input*>(glfwGetWindowUserPointer(window));
        const bool captured = glfwGetWindowAttrib(window, GLFW_FOCUSED) &&
                              current.tuning->captureShortcutKey(key, action, mods);
        if (!captured && current.previousKeyCallback)
            current.previousKeyCallback(window, key, scan, action, mods);
    });
    if (startLive) studio::app.uncovered = studio::app.opened = true; // Nothing was covered.
    const auto showLoading = [&](float progress) {
        if (startLive) return;
        studio::app.loadedAt = -1;
        glfwPollEvents();
        tuning.beginFrame();
        waifu::StudioUi::loader(tuning, false, progress);
        int width{}, height{};
        glfwGetFramebufferSize(handle, &width, &height);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, width, height);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        tuning.render();
        glfwSwapBuffers(handle);
    };
    std::optional<studio::BackgroundLoad> background;
    if (!startLive && !studio::capturing()) {
        background.emplace(handle);
        // Each model fills the logo a bit less than halfway; nobody can tell how far a file really is.
        readModel = [&, plain = readModel, reached = 0.0f](const fs::path& path) mutable {
            std::unique_ptr<waifu::Avatar> model;
            const double began = glfwGetTime();
            const float from = reached;
            background->run([&] { model = plain(path); }, [&] {
                reached = from + 0.48f * static_cast<float>(1 - std::exp(-(glfwGetTime() - began) * 1.8));
                showLoading(reached);
            });
            return model;
        };
    }
    showLoading(0);
    std::optional<waifu::VoiceControls> voice;
    if (!voiceDirectory.empty()) {
        voice.emplace(voiceDirectory, environmentPath("WAIFU_DESKTOP_PERMISSION_FILE"));
    }
    tuning.setSettingsFile(settingsPath, settingsOptional);
    if (tuning.vsync()) settings.vsync = *tuning.vsync();
    tuning.setPresetDirectory(presetDirectory);
    // Without a voice session, use the folder one would use: build/voice-chat beside build/Release.
    tuning.setVoiceDirectory(!voiceDirectory.empty() ? voiceDirectory
                                                     : presetDirectory.parent_path().parent_path() / "voice-chat");
    tuning.setSystemPromptFile(systemPromptPath);
#ifdef _WIN32
    tuning.setDesktopSettingsFile(configDirectory / "desktop.cfg");
#endif
    loadModel(initialModel);
    auto renderView = waifu::RenderView::Final;
    waifu::CharacterLibrary characters(charactersPath);
    std::optional<waifu::CharacterProfile> activeCharacter;
    const auto refreshCharacters = [&] {
        tuning.setCharacters(characters.entries(), activeCharacter ? activeCharacter->entry.id : std::string{});
    };
    const auto setPersonality = [&](const fs::path& path) {
        tuning.setSystemPromptFile(path);
        if (voice) std::cout << "Personality prompt " << utf8(fs::absolute(path.empty() ? systemPromptPath : path))
                             << std::endl;
    };
    const auto clipByName = [&](std::string_view name) -> std::optional<std::size_t> {
        if (name.empty()) return std::nullopt;
        for (std::size_t i = 0; i < avatar->clipCount(); ++i)
            if (avatar->clipName(i) == name) return i;
        return std::nullopt;
    };
    const auto snapshot = [&] {
        waifu::CharacterProfile profile;
        profile.model = modelPath;
        profile.clips.reserve(avatar->clipCount());
        for (std::size_t i = 0; i < avatar->clipCount(); ++i) profile.clips.emplace_back(avatar->clipName(i));
        if (!profile.clips.empty()) {
            profile.clipIndex = clip;
            profile.clip = profile.clips[clip];
        }
        if (voiceIdle) profile.idle = avatar->clipName(*voiceIdle);
        if (voiceThink) profile.thinking = avatar->clipName(*voiceThink);
        profile.time = time;
        profile.paused = paused;
        profile.looping = looping;
        profile.renderView = static_cast<int>(renderView);
        profile.rendering = settings;
        if (voice) profile.voice = static_cast<const waifu::CharacterVoice&>(*voice);
        else if (activeCharacter) profile.voice = activeCharacter->voice;
#ifdef _WIN32
        profile.cornerPeek = tuning.characterDesktop();
#endif
        return profile;
    };
    const auto markCharacterActive = [&](waifu::CharacterProfile profile) {
        const auto personality = characters.personalityPath(profile.entry.id);
        activeCharacter = std::move(profile);
#ifdef _WIN32
        tuning.setCharacterCornerPeek(characters.cornerPeekPath(activeCharacter->entry.id), activeCharacter->cornerPeek);
#endif
        setPersonality(personality);
        refreshCharacters();
        characters.select(activeCharacter->entry.id);
    };
    const auto openCharacter = [&](std::string_view id) {
        auto profile = characters.load(id);
        auto replacement = readModel(profile.model);
        if (voice) {
            voice->applyCharacterVoice(profile.voice.value_or(waifu::CharacterVoice{}));
            (void)voice->takeAnimationRequest();
        }
        installModel(std::move(replacement), profile.model);
        settings = profile.rendering;
        // VSync is shared. A character only provides it before it was ever saved.
        if (tuning.vsync()) settings.vsync = *tuning.vsync();
        renderView = static_cast<waifu::RenderView>(profile.renderView);
        const bool sameClip = profile.clipIndex < avatar->clipCount() &&
                              avatar->clipName(profile.clipIndex) == profile.clip;
        clip = sameClip ? profile.clipIndex : clipByName(profile.clip).value_or(0);
        voiceIdle = clipByName(profile.idle);
        voiceThink = clipByName(profile.thinking);
        time = avatar->clipCount() ? std::min(profile.time, avatar->clipDuration(clip)) : 0.0f;
        paused = profile.paused;
        looping = profile.looping;
        if (voice && voice->animateReplies && voiceIdle && voiceThink)
            voiceTarget = voice->thinking() ? voiceThink : voiceIdle;
#ifdef _WIN32
        if (speech) speech->interrupt();
#endif
        markCharacterActive(std::move(profile));
    };
    // Characters whose headshot is missing or shows an earlier look. Each is drawn once, from a copy of the model
    // that rests in its idle pose, so it never catches her mid-word or blinking.
    std::vector<std::string> headshotsDue;
    const auto findHeadshotsDue = [&] {
        headshotsDue.clear();
        for (const auto& entry : characters.entries()) {
            try {
                const auto profile = characters.load(entry.id);
                if (fs::is_regular_file(profile.model) && !fs::exists(characters.headshotPath(profile)))
                    headshotsDue.push_back(entry.id);
            } catch (const std::exception&) {
                // Opening the character reports what is wrong with it.
            }
        }
    };
    const auto drawNextHeadshot = [&] {
        const auto id = std::move(headshotsDue.back());
        headshotsDue.pop_back();
        try {
            const auto profile = characters.load(id);
            const auto model = readModel(profile.model);
            if (model->clipCount()) {
                std::optional<std::size_t> rest;
                for (std::size_t i = 0; i < model->clipCount(); ++i)
                    if (model->clipName(i) == profile.idle) rest = i;
                if (!rest) rest = companionClips(*model).roles.idle;
                model->pose(rest.value_or(0), 0.0f);
            }
            characters.saveHeadshot(profile, drawHeadshot(renderer, *model, profile.rendering));
        } catch (const std::exception& error) {
            // The interface shows her initial instead, and the next start tries again.
            std::cerr << "Could not draw a headshot: " << error.what() << '\n';
            while (glGetError() != GL_NO_ERROR) {}
        }
        refreshCharacters();
    };
    setPersonality(systemPromptPath);
    try {
        bool opened = false;
        if (restoreCharacter) {
            const auto selected = characters.lastSelected();
            if (!selected.empty()) {
                try {
                    openCharacter(selected);
                    opened = true;
                } catch (const std::exception& error) {
                    tuning.reportStatus(std::string("Could not restore the last character: ") + error.what());
                }
            }
        }
        if (!opened && modelPath.filename() == "Cissia-Animations.glb") {
            const auto existing = characters.entries();
            if (std::ranges::find(existing, "Cissia", &waifu::CharacterEntry::name) == existing.end()) {
                auto profile = snapshot();
                const auto prompt = waifu::readPersonality(systemPromptPath);
                if (prompt) {
                    profile.entry = characters.create(profile, "Cissia", *prompt);
                    markCharacterActive(std::move(profile));
                }
            }
        }
        refreshCharacters();
        findHeadshotsDue();
        while (!startLive && !headshotsDue.empty()) drawNextHeadshot();
    } catch (const std::exception& error) {
        tuning.reportStatus(error.what());
    }
    const auto reloadRendering = [&] {
        if (!activeCharacter) {
            tuning.reload(settings);
            studio::lookSaved(settings);
            return;
        }
        try {
            const bool vsync = settings.vsync;
            settings = characters.load(activeCharacter->entry.id).rendering;
            settings.vsync = vsync;
            studio::lookSaved(settings);
            tuning.reportStatus("Reloaded character rendering settings");
        } catch (const std::exception& error) {
            tuning.reportStatus(error.what());
        }
    };
    // The character's own settings save as they change, like the shared ones do.
    // The rest of the profile keeps its saved values until Save Character.
    const auto keepCharacterSettings = [&] {
        if (!voice || !activeCharacter || ImGui::IsAnyItemActive()) return;
        auto kept = activeCharacter->voice.value_or(waifu::CharacterVoice{});
        const waifu::CharacterVoice& current = *voice;
        if (kept.own() == current.own()) return;
        kept.own() = current.own();
        activeCharacter->voice = kept; // Also after a failed save, so it isn't retried every frame.
        try {
            auto profile = *activeCharacter;
#ifdef _WIN32
            profile.cornerPeek.reset(); // Has its own file, which may be newer than this copy.
#endif
            characters.save(profile);
        } catch (const std::exception& error) {
            tuning.reportStatus(error.what());
        }
    };
    const auto setTitle = [&] {
        std::string title = "compAInion Studio | " + modelName;
        if (!loadError.empty()) {
            title += " | " + loadError;
        } else {
            if (avatar->clipCount()) {
                title += " | ";
                title += avatar->clipName(clip);
            }
            if (paused) title += " (paused)";
            title += " | F1 Panels | Drop GLB to open";
        }
        glfwSetWindowTitle(handle, title.c_str());
    };
    setTitle();
    if (background) {
        readModel = [](const fs::path& path) { return std::make_unique<waifu::Avatar>(path); };
        background.reset();
        glfwSwapInterval(appliedVsync ? 1 : 0);
    }
    studio::app.loadedAt = clock();
    studio::lookSaved(settings);
    bool live = false;
#ifdef _WIN32
    waifu::DesktopOverlay overlay;
    CornerPreview cornerPreview;
    tuning.setCornerPreviewTexture(cornerPreview.texture());
    std::optional<waifu::MicrophoneOverlay> microphoneOverlay;
    if (voice) microphoneOverlay.emplace(voiceDirectory / "mic-level.txt");
    std::optional<waifu::TranscriptOverlay> transcriptOverlay;
    if (voice) transcriptOverlay.emplace(voiceDirectory / "live-transcript.txt");
    std::optional<waifu::QuestionOverlay> questionOverlay;
    if (voice) questionOverlay.emplace();
    Camera liveCamera;
    double nextLiveFrame = 0.0;
    double hiddenFromCaptureAt = -1.0;
    // Live placement (spot, size, angle) is saved next to the voice settings and restored on the next run.
    struct LiveView {
        waifu::DesktopOverlay::Placement placement;
        float yaw = 0.0f, pitch = 0.0f;
        bool operator==(const LiveView&) const = default;
    };
    // The card and the free-standing figure keep separate spots, so each has its own file.
    const auto liveViewFileFor = [&](bool card) {
        return voiceDirectory.empty() ? fs::path{} : voiceDirectory / (card ? "live-card.cfg" : "live-view.cfg");
    };
    std::optional<bool> liveViewLoaded; // Which of the two saved views is loaded.
    std::optional<LiveView> savedLiveView;
    double liveViewChanged = -1.0;
    const auto loadLiveView = [&](bool card) {
        liveViewLoaded = card;
        savedLiveView.reset();
        const auto file = liveViewFileFor(card);
        if (file.empty()) return;
        std::ifstream in(file);
        LiveView view;
        if (in >> view.placement.x >> view.placement.y >> view.placement.scale >> view.yaw >> view.pitch &&
            std::isfinite(view.yaw) && std::isfinite(view.pitch)) {
            view.pitch = std::clamp(view.pitch, -0.6f, 0.9f);
            overlay.restorePlacement(view.placement);
            savedLiveView = view;
        }
    };
    const auto currentLiveView = [&]() -> std::optional<LiveView> {
        if (tuning.desktopPresentation().cornerPeek) return std::nullopt;
        const auto placement = overlay.placement();
        if (!placement) return std::nullopt;
        return LiveView{*placement, liveCamera.yaw, liveCamera.pitch};
    };
    const auto saveLiveView = [&](const LiveView& view) {
        const auto liveViewFile = liveViewFileFor(liveViewLoaded.value_or(false));
        if (liveViewFile.empty()) return;
        auto staging = liveViewFile;
        staging += ".tmp";
        {
            std::ofstream out(staging);
            out << view.placement.x << ' ' << view.placement.y << ' ' << view.placement.scale << ' '
                << view.yaw << ' ' << view.pitch << '\n';
            if (!out) return;
        }
        std::error_code error;
        fs::rename(staging, liveViewFile, error);
        if (!error) savedLiveView = view;
    };
    overlay.showTray(tuning.desktopPresentation());
    // The menu stops this loop, so a recording must not be left running behind it.
    overlay.whileMenuOpen([&] {
        if (voice) voice->updateDictation(true, clock());
    });
    const auto showStudio = [&] {
        overlay.close();
        live = false;
        // Only when minimized: restoring a maximized window would shrink it.
        if (glfwGetWindowAttrib(handle, GLFW_ICONIFIED)) glfwRestoreWindow(handle);
        glfwShowWindow(handle);
        if (!glfwGetWindowAttrib(handle, GLFW_VISIBLE)) glfwShowWindow(handle);
        glfwFocusWindow(handle);
    };
    const auto liveFailed = [&](const std::exception& error) {
        std::cerr << "Live mode: " << error.what() << '\n';
        showStudio();
        tuning.reportLiveError(error.what());
    };
    const auto goLive = [&] {
        try {
            const auto& presentation = tuning.desktopPresentation();
            overlay.open(handle, presentation);
            if (liveViewLoaded != presentation.card.enabled) loadLiveView(presentation.card.enabled);
            if (presentation.cornerPeek || presentation.card.enabled) {
                liveCamera.frameCornerPortrait(avatar->bounds(), presentation);
                if (presentation.card.enabled && savedLiveView) {
                    liveCamera.yaw = savedLiveView->yaw;
                    liveCamera.pitch = savedLiveView->pitch;
                }
            } else {
                liveCamera.frame(avatar->bounds());
                liveCamera.distance *= 0.9f;
                if (savedLiveView) {
                    liveCamera.yaw = savedLiveView->yaw;
                    liveCamera.pitch = savedLiveView->pitch;
                }
            }
            nextLiveFrame = 0.0;
            glfwHideWindow(handle);
            live = true;
        } catch (const std::exception& error) {
            liveFailed(error);
        }
    };
    if (startLive) goLive();
#endif
    std::array<bool, waifu::studioActions.size()> studioShortcutHeld{};
    double previous = clock();
    while (!studio::app.quit) {
        glfwPollEvents();
        if (studio::capturing() && !studio::stepCapture(handle)) break;
        if (glfwWindowShouldClose(handle)) { // The window's own close button asks first.
            glfwSetWindowShouldClose(handle, GLFW_FALSE);
            if (live) break;
            studio::app.dialog = studio::Dialog::Quit;
        }
        // Before Live waits for its next frame, so a press or release is not left behind.
        if (voice) voice->updateDictation(!live && tuning.recordingShortcut(), clock());
#ifdef _WIN32
        switch (overlay.takeAction()) {
        case waifu::DesktopOverlay::Action::OpenStudio: showStudio(); break;
        case waifu::DesktopOverlay::Action::Exit:
            if (live) return;
            studio::app.quit = true;
            break;
        case waifu::DesktopOverlay::Action::CopyDictation:
            if (voice) voice->requestDictationCopy();
            break;
        case waifu::DesktopOverlay::Action::None: break;
        }
        if (!live && tuning.takeLiveRequest() && !studio::capturing()) goLive();
        if (!live && !studio::capturing()) overlay.showTray(tuning.desktopPresentation()); // Its shortcut may have been changed.
        if (microphoneOverlay) {
            try {
                microphoneOverlay->update(
                    voice->microphoneOverlay &&
                        (!voice->muteMicrophone || voice->systemAudioActive() || voice->dictating()),
                    handle);
            } catch (const std::exception& error) {
                std::cerr << "Microphone overlay: " << error.what() << '\n';
                microphoneOverlay.reset();
            }
        }
        if (transcriptOverlay) {
            try {
                transcriptOverlay->update(clock(), voice->showTranscript, voice->microphoneOverlay, handle);
            } catch (const std::exception& error) {
                std::cerr << "Transcript overlay: " << error.what() << '\n';
                transcriptOverlay.reset();
            }
        }
        if (questionOverlay) {
            using Answer = waifu::QuestionOverlay::Answer;
            try {
                const auto& word = voice->dictationQuestion;
                const auto question = word ? "Always write \xE2\x80\x9C" + word->correct + "\xE2\x80\x9D instead of \xE2\x80\x9C" +
                                                 word->heard + "\xE2\x80\x9D?" : std::string();
                // It shares its place with the words on screen while the user dictates.
                const bool hold = voice->dictating() || (transcriptOverlay && transcriptOverlay->showing());
                const auto answer = questionOverlay->update(clock(), question, hold, voice->microphoneOverlay, handle);
                if (answer == Answer::Ignored) voice->dictationQuestion.reset();
                else if (answer != Answer::None) voice->answerDictationQuestion(answer == Answer::Yes);
            } catch (const std::exception& error) {
                std::cerr << "Dictation question: " << error.what() << '\n';
                questionOverlay.reset();
            }
        }
        if (live) {
            // Right-drag on her turns her (same feel as Studio); a double-click puts the camera back.
            const auto view = overlay.takeViewInput();
            liveCamera.yaw -= view.rotateX * 0.007f;
            liveCamera.pitch = std::clamp(liveCamera.pitch + view.rotateY * 0.007f, -0.6f, 0.9f);
            if (view.reset) {
                if (tuning.desktopPresentation().card.enabled) {
                    liveCamera.frameCornerPortrait(avatar->bounds(), tuning.desktopPresentation());
                } else {
                    liveCamera.frame(avatar->bounds());
                    liveCamera.distance *= 0.9f;
                }
            }
            // Save shortly after she stops being moved, turned or resized, not on every mouse step.
            if (const auto current = currentLiveView(); current && current != savedLiveView) {
                const auto now = clock();
                if (liveViewChanged < 0.0) liveViewChanged = now;
                if (now - liveViewChanged > 0.5) {
                    saveLiveView(*current);
                    liveViewChanged = -1.0;
                }
            } else {
                liveViewChanged = -1.0;
            }
            if (voice) tuning.updateVoiceHotkeys(handle, *voice, true, overlay.cornerListening());
            const auto now = clock();
            constexpr double liveFrame = 1.0 / 30.0;
            if (now < nextLiveFrame) {
                glfwWaitEventsTimeout(nextLiveFrame - now);
                continue;
            }
            // Advance a fixed schedule so wake-up overshoot doesn't accumulate; resync after a long stall.
            nextLiveFrame = now - nextLiveFrame > liveFrame ? now + liveFrame : nextLiveFrame + liveFrame;
        }
#endif
        if (input.nextModel) {
            try {
                loadModel(*input.nextModel);
                if (activeCharacter) {
                    activeCharacter.reset();
#ifdef _WIN32
                    tuning.setCharacterCornerPeek();
#endif
                    setPersonality({});
                    refreshCharacters();
                }
            } catch (const std::exception& error) {
                loadError = "Could not open " + utf8(input.nextModel->filename());
                std::cerr << loadError << ": " << error.what() << '\n';
                tuning.reportStatus(loadError);
                while (glGetError() != GL_NO_ERROR) {}
            }
            input.nextModel.reset();
            setTitle();
            previous = clock();
        }
        const auto pressed = [&](waifu::StudioAction action) {
            const auto index = static_cast<std::size_t>(action);
            const auto binding = tuning.desktopPresentation().studio[index];
            const bool down = !live && (studio::capturing() || glfwGetWindowAttrib(handle, GLFW_FOCUSED)) &&
                              waifu::shortcutDown(binding, [handle](int key) {
                                  return studio::scriptedKey(key) || (!studio::capturing() && glfwGetKey(handle, key) == GLFW_PRESS);
                              });
            const bool wasDown = std::exchange(studioShortcutHeld[index], down);
            return down && !wasDown && !tuning.shortcutInputBlocked() && !studio::app.covered;
        };
        const auto previousClip = clip;
        const bool wasPaused = paused;
        bool seeked = false;
        if (voice) voice->sampleStatus(clock());
        keepCharacterSettings();
#ifdef _WIN32
        if (voice) overlay.setDictationAvailable(voice->dictationAvailable);
        // Her own screenshots should show what is behind her, so the capture side asks to hide compAInion's
        // windows for a moment. A hide that is never undone (say the chat crashed) expires after 3 seconds.
        if (voice) {
            if (const auto request = voice->takeCaptureRequest()) {
                overlay.setCaptureHidden(handle, request->hide);
                if (transcriptOverlay) transcriptOverlay->setCaptureHidden(request->hide);
                if (questionOverlay) questionOverlay->setCaptureHidden(request->hide);
                hiddenFromCaptureAt = request->hide ? clock() : -1.0;
                try {
                    voice->acknowledgeCapture(request->id);
                } catch (const std::exception& error) {
                    std::cerr << "Screen capture: " << error.what() << '\n';
                }
            } else if (hiddenFromCaptureAt >= 0.0 && clock() - hiddenFromCaptureAt > 3.0) {
                overlay.setCaptureHidden(handle, false);
                if (transcriptOverlay) transcriptOverlay->setCaptureHidden(false);
                if (questionOverlay) questionOverlay->setCaptureHidden(false);
                hiddenFromCaptureAt = -1.0;
            }
        }
#endif
        using waifu::StudioAction;
        const bool reload = pressed(StudioAction::Reload);
        renderer.updateShaders(reload);
        if (!live) {
            if (pressed(StudioAction::Panels)) tuning.toggle();
            if (pressed(StudioAction::Performance)) tuning.togglePerformanceOverlay();
            if (pressed(StudioAction::Timeline)) tuning.togglePlayback();
            if (reload) reloadRendering();
            tuning.beginFrame();
            tuning.setFrame(settings, renderView, renderer, *avatar, clip, voice ? &*voice : nullptr, modelName,
                            &animation.roles);
            seeked = tuning.drawInterface(clip, time, paused, looping);
            if (tuning.takeCharacterRenderReload()) reloadRendering();
            if (const auto request = tuning.takeCharacterRequest()) {
                try {
                    if (request->action == waifu::CharacterAction::Open) {
                        openCharacter(request->id);
                        studio::lookSaved(settings);
                        seeked = true;
                        setTitle();
                        previous = clock();
                        tuning.reportStatus("Opened " + activeCharacter->entry.name);
                    } else if (request->action == waifu::CharacterAction::Save) {
                        if (!activeCharacter || request->id != activeCharacter->entry.id)
                            throw std::runtime_error("Open the character before saving its settings.");
                        auto profile = snapshot();
                        profile.entry = activeCharacter->entry;
                        characters.save(profile);
                        activeCharacter = std::move(profile);
                        studio::lookSaved(settings);
                        findHeadshotsDue();
                        tuning.reportStatus("Saved " + activeCharacter->entry.name);
                    } else {
                        auto profile = snapshot();
#ifdef _WIN32
                        profile.cornerPeek = tuning.desktopPresentation(); // Starts with the look on screen.
#endif
                        profile.entry = characters.create(profile, request->name, request->personality);
#ifdef _WIN32
                        if (speech) speech->interrupt();
#endif
                        markCharacterActive(std::move(profile));
                        studio::lookSaved(settings);
                        tuning.finishCharacterCreation();
                        findHeadshotsDue();
                        tuning.reportStatus("Saved " + activeCharacter->entry.name);
                    }
                } catch (const std::exception& error) {
                    if (request->action == waifu::CharacterAction::Create) tuning.reportCharacterCreateError(error.what());
                    else tuning.reportStatus(error.what());
                    while (glGetError() != GL_NO_ERROR) {}
                }
            }
            // Takes a moment, so not while she is talking.
            bool talking = false;
#ifdef _WIN32
            talking = speech && speech->playing();
#endif
            if (!headshotsDue.empty() && !talking) {
                drawNextHeadshot();
                previous = clock();
            }
            if (voice) tuning.updateVoiceHotkeys(handle, *voice, false, studio::app.talking ? std::optional(true) : std::nullopt);
            if (settings.vsync != appliedVsync) {
                appliedVsync = settings.vsync;
                glfwSwapInterval(appliedVsync ? 1 : 0);
            }
            const bool keyboard = !ImGui::GetIO().NavVisible;
            if (pressed(StudioAction::Exit)) studio::app.dialog = studio::Dialog::Quit;
            if (pressed(StudioAction::Pause) && keyboard &&
                (avatar->clipCount() || (avatar->hasHairMotion(clip) && settings.hair.preview))) {
                paused = !paused;
            }
            if (pressed(StudioAction::NextClip) && keyboard && avatar->clipCount() > 1) {
                clip = (clip + 1) % avatar->clipCount();
                time = 0.0f;
                seeked = true;
            }
            if (pressed(StudioAction::Frame) && keyboard) studio::app.reframe = true;

            // Drag her round, move her with the right button, scroll to come closer.
            const auto& io = ImGui::GetIO();
            if (!io.WantCaptureMouse && !studio::app.covered) {
                if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0)) studio::stage.orbit(io.MouseDelta.x, io.MouseDelta.y);
                if (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0))
                    studio::stage.pan(io.MouseDelta.x, io.MouseDelta.y);
                if (io.MouseWheel != 0) studio::stage.zoom(io.MouseWheel);
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) studio::app.reframe = true;
            }
        }
        const double now = clock();
        const float elapsed = static_cast<float>(now - previous);
        auto face = animation.faces[0];
#ifdef _WIN32
        if (speech) {
            // Her reply carries on silently while the user dictates.
            if (voice) speech->setVolume(voice->muteVoice || voice->dictationQuiet(now)
                                             ? 0.0f : static_cast<float>(voice->volume) / 100.0f);
            if (voice && voice->takeTalkStarted()) speech->interrupt();
            speech->poll();
            if (voice && voice->duckApps && !ducker) ducker.emplace(voice->settingsFile.parent_path() / "duck-recovery.txt");
            else if (ducker && !(voice && voice->duckApps)) ducker.reset(); // Toggled off: destructor restores volumes.
            // Other apps are not lowered for a reply the user cannot hear.
            if (ducker) ducker->set(speech->playing() && !voice->dictationQuiet(now),
                                    1.0f - static_cast<float>(voice->duckAmount) / 100.0f);
            avatar->setSpeechViseme(speech->viseme(), elapsed);
            const auto emotion = voice && voice->emotions ? static_cast<std::size_t>(std::clamp(speech->emotion(), 0, 6)) : 0;
            if (animation.faces[emotion]) face = animation.faces[emotion];
        }
#endif
        // The blink clip's own keys drive the face when it is selected for preview.
        avatar->setEmotion(face == animation.faces[0] && face == clip ? std::nullopt : face, elapsed);
        if (voice) {
            if (!voice->animationControl) {
                chosenRest.reset();
                chosenOnce.reset();
            } else if (const auto request = voice->takeAnimationRequest()) {
                for (std::size_t i = 0; i < avatar->clipCount(); ++i) {
                    const auto name = avatar->clipName(i);
                    if (name != *request || !selectable(name)) continue;
                    bool speaking = false;
#ifdef _WIN32
                    speaking = (speech && speech->playing()) || voice->replyInProgress();
#endif
                    if (voice->holdGestures && speaking && isGestureClip(name)) {
                        // Hold the gesture on loop until she stops talking or picks another one.
                        chosenRest = i == voiceIdle ? std::nullopt : std::optional{i};
                        chosenOnce.reset();
                        gestureHeld = true;
                        lastSpokeAt = now;
                    } else if (playsOnce(name)) chosenOnce = i;
                    else {
                        gestureHeld = false;
                        chosenRest = i == voiceIdle ? std::nullopt : std::optional{i};
                        chosenOnce.reset();
                    }
                    switchNow = true; // She chose it, so start now instead of waiting for the loop to end.
                }
            }
            if (gestureHeld) {
#ifdef _WIN32
                if (speech && speech->playing()) lastSpokeAt = now;
#endif
                // Short pauses between sentences keep the gesture; a real stop (or the toggle going off) ends it.
                if (!voice->holdGestures || !voice->animationControl || now - lastSpokeAt > 0.8) {
                    gestureHeld = false;
                    chosenRest.reset();
                    switchNow = true;
                }
            }
            // A one-off ends when it reaches its last frame; she then returns to her resting animation.
            if (chosenOnce && clip == *chosenOnce && !seeked && time + elapsed >= avatar->clipDuration(clip)) {
                chosenOnce.reset();
                switchNow = true;
            }
        }
        std::optional<std::size_t> wanted;
        if (voice) {
            // A pose she chose (sitting, sleeping...) holds while she thinks; only her normal idle switches to
            // the thinking pose and back.
            if (chosenOnce) wanted = chosenOnce;
            else if (chosenRest) wanted = chosenRest;
            else if (voice->animateReplies && voiceIdle && voiceThink) wanted = voice->thinking() ? *voiceThink : *voiceIdle;
        }
        if (wanted) {
            const auto target = *wanted;
            if (voiceTarget != target) {
                voiceTarget = target;
                pendingVoiceTarget = target == clip ? std::nullopt : std::optional{target};
            } else if (seeked) {
                pendingVoiceTarget.reset();
            }
        } else {
            voiceTarget.reset();
            pendingVoiceTarget.reset();
        }
        bool looped = false;
        if (avatar->clipCount()) {
            const auto duration = avatar->clipDuration(clip);
            const bool reachesEnd = time >= duration || (!paused && time + elapsed >= duration);
            if (pendingVoiceTarget && !seeked && (reachesEnd || !voice->waitForLoopEnd || switchNow)) {
                // Finish the clip with physics running, so hair keeps swinging into the next one.
                if (voice->waitForLoopEnd && reachesEnd)
                    avatar->advancePose(clip, duration, std::max(duration - time, 0.0f), previewTime, settings.hair);
                const auto target = *pendingVoiceTarget;
                pendingVoiceTarget.reset();
                switchNow = false;
                avatar->beginPoseTransition(voice->replyBlendSeconds(target == voiceThink),
                                            static_cast<float>(voice->transitionMotion) / 100.0f);
                clip = target;
                time = 0.0f;
                paused = false;
                looping = target != voiceThink || !playsOnce(avatar->clipName(target));
            } else if (!paused && duration > 0.0f && !seeked) {
                if (wasPaused && time >= duration) {
                    time = 0.0f;
                    seeked = true;
                } else {
                    time += elapsed;
                    if (time >= duration) {
                        if (looping) {
                            time = std::fmod(time, duration);
                            looped = true;
                        } else {
                            time = duration;
                            paused = true;
                        }
                    }
                }
            }
        }
        if (seeked) {
            previewTime = 0.0f;
            avatar->pose(clip, time);
        } else if (avatar->hasHairMotion(clip) || voiceTarget) {
            if (!settings.hair.preview) previewTime = 0.0f;
            else if (!paused && elapsed <= 0.15f) previewTime += elapsed;
            avatar->advancePose(clip, time, elapsed, previewTime, settings.hair, looped);
        } else if (avatar->clipCount() || speechEnabled) {
            avatar->pose(clip, time);
        }
        if (previousClip != clip || wasPaused != paused) setTitle();
        previous = now;
#ifdef _WIN32
        if (remoteView) remoteView->update(*avatar, settings, renderer.shaderDirectory(), now);
        if (live) {
            try {
                const bool replying = (voice && voice->replyInProgress()) || (speech && speech->playing());
                const auto surface = overlay.surface(elapsed, replying);
                if (surface.pixels) {
                    if (tuning.desktopPresentation().card.enabled) {
                        drawCardFrame(renderer, *avatar, liveCamera, settings, surface, tuning.desktopPresentation());
                    } else if (tuning.desktopPresentation().cornerPeek) {
                        drawCornerPeekFrame(renderer, *avatar, liveCamera, settings, surface,
                                            tuning.desktopPresentation());
                    } else {
                        drawLiveFrame(renderer, *avatar, liveCamera, settings, surface.width, surface.height, surface.pixels);
                    }
                    overlay.present(voice ? voice->thoughtBubbleText() : std::string_view{});
                }
                continue;
            } catch (const std::exception& error) {
                liveFailed(error);
                continue;
            }
        }
        try {
            if (cornerPreview.update(renderer, *avatar, settings, tuning.cornerPreviewRequest(), now)) {
                tuning.setCornerPreviewError({});
            }
        } catch (const std::exception& error) {
            tuning.setCornerPreviewError(error.what());
        }
#endif
        int width{}, height{};
        glfwGetFramebufferSize(handle, &width, &height);
        const bool onDesktop = studio::app.workspace == studio::Workspace::Desktop;
        const auto& onScreen = waifu::StudioUi::studioDesktop(tuning);
        studio::stage.draw({renderer, *avatar, settings, renderView, studio::app.backdrop, onDesktop,
                          !onDesktop || !(onScreen.cornerPeek || onScreen.card.enabled)}, width, height);
        tuning.render();
        studio::takePicture(handle);
        glfwSwapBuffers(handle);
        // A minimized window draws nothing and vsync may stop throttling it; idle briefly instead of spinning.
        // 10 ms keeps speech audio fed and voice controls responsive.
        if (glfwGetWindowAttrib(handle, GLFW_ICONIFIED)) glfwWaitEventsTimeout(0.01);
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
#ifdef _WIN32
        attachParentConsole();
        const auto executable = runningExecutable();
        if (argc == 1) return startVoiceSession(executable);
        if (argc == 2 && std::string_view(argv[1]) == "--startup") return startVoiceSession(executable, true);
#else
        const auto executable = fs::absolute(pathFromUtf8(argv[0]));
#endif
        fs::path model;
        fs::path settings;
        fs::path voiceDirectory;
        fs::path shaderDirectory;
        bool smokeTest = false;
        bool startLive = false;
        bool restoreCharacter = false;
        unsigned speechSampleRate = 0;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg == "--help" || arg == "-h") {
                std::cout << "Usage: compAInion [--viewer-only] [--startup] [--studio|--live] [--smoke-test] [--capture script folder] [--restore-character] [--settings file] [--shader-dir folder] [model.glb|model.gltf]\n"
#ifdef _WIN32
                             "Run with no arguments to start voice chat with the last-used character.\n"
#endif
                             "Studio opens by default. In Live, Ctrl+Shift+F4 returns to Studio.\n"
                             "Left-drag to orbit, right-drag to pan, scroll to zoom, R to reframe.\n"
                             "Space to pause, Tab for the next clip.\n"
                             "For speech audio, use node play_lipsync.mjs <audio-file|--pcm> [viewer arguments].\n"
                             "Drop a model file to open it. F1 toggles Studio panels, F5 reloads settings and shaders.\n";
                return 0;
            }
            if (arg == "--smoke-test") smokeTest = true;
            else if (arg == "--capture") {
                if (i + 2 >= argc) throw std::runtime_error("Expected a script and a folder after --capture");
                if (!studio::startCapture(pathFromUtf8(argv[i + 1]), pathFromUtf8(argv[i + 2]))) throw std::runtime_error("The script is empty");
                i += 2;
            }
            else if (arg == "--live") startLive = true;
            else if (arg == "--restore-character") restoreCharacter = true;
            else if (arg == "--studio") startLive = false;
            else if (arg == "--viewer-only") continue;
            else if (arg == "--speech-stream") speechSampleRate = 16000;
            else if (arg == "--speech-stream-44100") speechSampleRate = 44100;
            else if (arg == "--voice-controls") {
                if (++i >= argc || !voiceDirectory.empty()) throw std::runtime_error("Expected one voice controls directory");
                voiceDirectory = pathFromUtf8(argv[i]);
            }
            else if (arg == "--settings") {
                if (++i >= argc || !settings.empty()) throw std::runtime_error("Expected one settings file after --settings");
                settings = pathFromUtf8(argv[i]);
            }
            else if (arg == "--shader-dir") {
                if (++i >= argc || !shaderDirectory.empty()) throw std::runtime_error("Expected one folder after --shader-dir");
                shaderDirectory = pathFromUtf8(argv[i]);
            }
            else if (arg.starts_with('-') || !model.empty()) throw std::runtime_error("Expected one model path. See --help.");
            else model = pathFromUtf8(arg);
        }
        const auto directory = executable.parent_path();
        ui::assets = directory / "assets";
        restoreCharacter |= (model.empty() && settings.empty()) ||
                            environmentPath("WAIFU_RESTORE_CHARACTER") == fs::path("1");
        if (model.empty()) model = directory / "assets" / "CesiumMan.glb";
        const bool optionalSettings = settings.empty();
        if (optionalSettings) settings = directory / "render.cfg";
        // Watch the shaders of the project folder this executable belongs to, so an installed copy edits its
        // own files. Without one, the renderer falls back to the source folder it was built from.
        for (auto candidate = directory; shaderDirectory.empty() && !candidate.empty(); candidate = candidate.parent_path()) {
            if (fs::is_regular_file(candidate / "tools" / "voice_chat.py") &&
                fs::is_regular_file(candidate / "shaders" / "lighting.frag"))
                shaderDirectory = candidate / "shaders";
            if (candidate == candidate.root_path()) break;
        }
        runViewer(model, smokeTest, settings, optionalSettings, directory / "presets", speechSampleRate,
                  voiceDirectory, shaderDirectory, startLive, systemPromptFile(directory), characterDirectory(directory),
                  restoreCharacter);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "compAInion: " << error.what() << '\n';
#ifdef _WIN32
        // Launched by double-click there is no console to read, so show the error.
        if (!GetConsoleWindow()) {
            const std::string text = error.what();
            const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            std::wstring wide(static_cast<std::size_t>(std::max(length, 0)), L'\0');
            if (length > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
            MessageBoxW(nullptr, wide.c_str(), L"compAInion", MB_OK | MB_ICONERROR);
        }
#endif
        return 1;
    }
}
