#include "background_load.hpp"
#include "ui/app.hpp"
#include "ui/capture.hpp"
#include "ui/first_start.hpp"

#include "avatar.hpp"
#include "files.hpp"
#include "first_start.hpp"
#include "known_models.hpp"
#include "launch.hpp"
#include "render_settings.hpp"
#include "renderer.hpp"
#include "scene.hpp"
#include "self_tests.hpp"
#include "tuning_panel.hpp"
#include "updates.hpp"
#if defined(_WIN32) || defined(__APPLE__)
#include "window_frame.hpp"
#endif
#if defined(_WIN32) || defined(__APPLE__)
#include "approval_prompt.hpp"
#include "desktop_overlay.hpp"
#include "dictation_shortcut.hpp"
#include "speech_stream.hpp"
#include "remote_view.hpp"
#include "app_ducking.hpp"
#endif
#ifdef __APPLE__
#include "mac/system.hpp"
#include "mac/window.hpp"
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "wide_text.hpp"
#endif

#include <glad/gl.h>
#include <GLFW/glfw3.h>
#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_NATIVE_INCLUDE_NONE
#include <GLFW/glfw3native.h>
#elif defined(__APPLE__)
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>
#include <unistd.h>
#endif
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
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

struct Input {
    std::optional<fs::path> nextModel;
    waifu::TuningPanel* tuning = nullptr;
    GLFWkeyfun previousKeyCallback = nullptr;
};

using waifu::Camera;
using waifu::CompanionClips;
using waifu::companionClips;
using waifu::drawFrame;
using waifu::drawHeadshot;
using waifu::drawLiveFrame;
using waifu::environmentPath;
using waifu::characterDirectory;
using waifu::systemPromptFile;
using waifu::pathFromUtf8;
using waifu::utf8;
using waifu::verifyRendering;
#if defined(_WIN32) || defined(__APPLE__)
using waifu::CornerPreview;
using waifu::attachParentConsole;
using waifu::drawCardFrame;
using waifu::drawCornerPeekFrame;
using waifu::runningExecutable;
using waifu::startVoiceSession;
#endif

void runViewer(const fs::path& initialModel, bool smokeTest, const fs::path& settingsPath, bool settingsOptional,
               const fs::path& presetDirectory, unsigned speechSampleRate,
               const fs::path& voiceDirectory, const fs::path& shaderDirectory, bool startLive,
               const fs::path& systemPromptPath, const fs::path& charactersPath, bool restoreCharacter,
               const std::optional<waifu::FirstStartUi::Options>& firstStart = std::nullopt,
               const std::string& opening = {}, const std::function<void(bool, bool)>& afterFirstStart = {}) {
    // Scripted runs have a clock of their own, so every run draws the same frames.
    const auto clock = [] { return studio::capturing() ? ui::playback.clock : glfwGetTime(); };
    const bool speechEnabled = speechSampleRate != 0;
#if !defined(_WIN32) && !defined(__APPLE__)
    if (speechEnabled) throw std::runtime_error("Speech stream playback is currently supported on Windows and macOS");
    if (startLive) throw std::runtime_error("Live mode is currently supported on Windows and macOS");
#endif
    auto settings = waifu::loadRenderSettings(settingsPath, settingsOptional);
    glfwSetErrorCallback([](int, const char* message) { std::cerr << "GLFW: " << message << '\n'; });
    if (!glfwInit()) throw std::runtime_error("Could not initialize GLFW");
    struct GlfwLifetime { ~GlfwLifetime() { glfwTerminate(); } } glfwLifetime;
#ifdef __APPLE__
    waifu::mac::prepareApp(ui::assets / "app-icon.png");
#endif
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
#if defined(_WIN32) || defined(__APPLE__)
    // Before the panels, whose ImGui backend hooks the window too and has to let go of it first.
    std::optional<waifu::WindowFrame> windowFrame;
    if (!testing) windowFrame.emplace(handle);
#ifdef __APPLE__
    if (testing || startLive) waifu::mac::showInDock(false);
    if (testing) {
        glfwSetWindowSizeLimits(handle, GLFW_DONT_CARE, GLFW_DONT_CARE, GLFW_DONT_CARE, GLFW_DONT_CARE);
        waifu::mac::setPixelSize(handle, 1440, 900);
    }
#endif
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
    // Animations she picked herself: a resting loop that replaces idle, or a one-off that then returns.
    std::optional<std::size_t> chosenRest, chosenOnce;
    bool switchNow = false;
    // Hold gestures toggle: a gesture chosen mid-speech loops until she finishes talking.
    bool gestureHeld = false;
    double lastSpokeAt = 0.0;
    const auto isGestureClip = [](std::string_view name) {
        constexpr std::string_view words[]{"_Surprise", "_Shy", "_Angry", "_Sad", "_Think"};
        return std::ranges::any_of(words, [&](auto word) { return name.find(word) != std::string_view::npos; });
    };
    using waifu::known_models::playsOnce;
    // Body animations she may choose from. Facial-only clips are left out: they would snap her body.
    const auto selectable = [](std::string_view name) { return name.find("_Facial_") == std::string_view::npos; };
    const auto publishAnimations = [&] {
        if (voiceDirectory.empty()) return;
        const auto path = voiceDirectory / "animations.txt";
        try {
            waifu::replaceFile(path, "Could not publish the animations", [&](auto& out) {
                for (std::size_t i = 0; i < avatar->clipCount(); ++i) {
                    const auto name = avatar->clipName(i);
                    if (selectable(name) && name.find_first_of("\t\r\n") == std::string_view::npos)
                        out << name << '\t' << (playsOnce(name) ? "once" : "loop") << '\n';
                }
            });
        } catch (const std::exception&) {
            // She can still pick from the last list.
        }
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

#if defined(_WIN32) || defined(__APPLE__)
    std::optional<waifu::SpeechStream> speech;
    if (speechEnabled) speech.emplace(speechSampleRate);
    // The phone app's picture of her: only set when the phone bridge is on (tools/remote_bridge.py).
    const auto remoteView = waifu::RemoteView::fromEnvironment();
    // Created only once the toggle is on, so with it off no thread or COM work exists at all.
    std::optional<waifu::AppDucker> ducker;
#endif
    auto configDirectory = fs::absolute(settingsPath).parent_path();
#if defined(_WIN32) || defined(__APPLE__)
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
#if defined(_WIN32) || defined(__APPLE__)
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
        studio::BackgroundLoad::present(handle);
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
        voice.emplace(voiceDirectory, firstStart ? voiceDirectory / "desktop-permissions.txt" : environmentPath("WAIFU_DESKTOP_PERMISSION_FILE"));
    }
    tuning.setSettingsFile(settingsPath, settingsOptional);
    if (tuning.vsync()) settings.vsync = *tuning.vsync();
    tuning.setPresetDirectory(presetDirectory);
    // Without a voice session, use the folder one would use: build/voice-chat beside build/Release.
    tuning.setVoiceDirectory(!voiceDirectory.empty() ? voiceDirectory
                                                     : presetDirectory.parent_path().parent_path() / "voice-chat");
    tuning.setSystemPromptFile(systemPromptPath);
#if defined(_WIN32) || defined(__APPLE__)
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
#if defined(_WIN32) || defined(__APPLE__)
        profile.cornerPeek = tuning.characterDesktop();
#endif
        return profile;
    };
    const auto markCharacterActive = [&](waifu::CharacterProfile profile) {
        const auto personality = characters.personalityPath(profile.entry.id);
        activeCharacter = std::move(profile);
#if defined(_WIN32) || defined(__APPLE__)
        tuning.setCharacterCornerPeek(characters.cornerPeekPath(activeCharacter->entry.id), activeCharacter->cornerPeek);
#endif
        setPersonality(personality);
        refreshCharacters();
        characters.select(activeCharacter->entry.id);
    };
    const auto openCharacter = [&](std::string_view id, std::unique_ptr<waifu::Avatar> replacement = nullptr) { // With her model, when it was already read.
        auto profile = characters.load(id);
        if (!replacement) replacement = readModel(profile.model);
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
#if defined(_WIN32) || defined(__APPLE__)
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
        std::string made; // By a first start that was put aside.
        if (firstStart)
            if (const auto progress = waifu::FirstStartProgress::load(firstStart->progress)) made = progress->character;
        if (!made.empty() || (restoreCharacter && !firstStart)) {
            const auto selected = firstStart ? made : characters.lastSelected();
            if (!selected.empty()) {
                try {
                    openCharacter(selected);
                    opened = true;
                } catch (const std::exception& error) {
                    tuning.reportStatus(std::string("Could not restore the last character: ") + error.what());
                }
            }
        }
        if (!opened && !firstStart && modelPath.filename() == waifu::default_character::model) {
            const auto existing = characters.entries();
            // Someone whose own character couldn't be opened, such as after an update, keeps their choice.
            const bool others = restoreCharacter && !existing.empty();
            if (!others && std::ranges::find(existing, waifu::default_character::name, &waifu::CharacterEntry::name) == existing.end()) {
                auto profile = snapshot();
                const auto prompt = waifu::readPersonality(systemPromptPath);
                if (prompt) {
                    profile.entry = characters.create(profile, waifu::default_character::name, *prompt);
                    markCharacterActive(std::move(profile));
                }
            }
        }
        refreshCharacters();
        findHeadshotsDue();
        if (firstStart) headshotsDue.clear(); // The next start draws them.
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
#if defined(_WIN32) || defined(__APPLE__)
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
        if (!firstStart) background.reset(); // The first start opens a model later on.
        glfwSwapInterval(appliedVsync ? 1 : 0);
    }
    studio::lookSaved(settings);
    bool live = false;
#if defined(_WIN32) || defined(__APPLE__)
    waifu::DesktopOverlay overlay;
    CornerPreview cornerPreview;
    tuning.setCornerPreviewTexture(cornerPreview.texture());
    std::optional<waifu::MicrophoneOverlay> microphoneOverlay;
    if (voice && !firstStart) microphoneOverlay.emplace(voiceDirectory / "mic-level.txt");
    std::optional<waifu::TranscriptOverlay> transcriptOverlay;
    if (voice && !firstStart) transcriptOverlay.emplace(voiceDirectory / "live-transcript.txt");
    std::optional<waifu::QuestionOverlay> questionOverlay;
    if (voice && !firstStart) questionOverlay.emplace();
    // Asks for approval while she works. Without a voice folder nobody asks.
    std::optional<waifu::ApprovalPrompt> approvalPrompt;
    if (voice && !firstStart) approvalPrompt.emplace(voiceDirectory, ui::assets / "fonts");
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
        try {
            waifu::replaceFile(liveViewFile, "Could not save the Live view", [&](auto& out) {
                out << view.placement.x << ' ' << view.placement.y << ' ' << view.placement.scale << ' '
                    << view.yaw << ' ' << view.pitch << '\n';
            });
            savedLiveView = view;
        } catch (const std::exception&) {
            // The next change tries again.
        }
    };
    if (!firstStart) overlay.showTray(tuning.desktopPresentation());
    // The menu stops this loop, so a recording must not be left running behind it.
    overlay.whileMenuOpen([&] {
        if (voice) voice->updateDictation(true, clock());
    });
    const auto showStudio = [&] {
        overlay.close();
        live = false;
#ifdef __APPLE__
        waifu::mac::showInDock(true);
#endif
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
#ifdef __APPLE__
            waifu::mac::showInDock(false);
#endif
        } catch (const std::exception& error) {
            liveFailed(error);
        }
    };
    if (startLive) goLive();
#endif
    std::array<bool, waifu::studioActions.size()> studioShortcutHeld{};
    double previous = clock();
    if (!opening.empty()) tuning.reportStatus(opening);
    using waifu::FirstStartUi;
    const auto frameInterface = [&] {
        tuning.beginFrame();
        tuning.setFrame(settings, renderView, renderer, *avatar, clip, voice ? &*voice : nullptr, modelName, &animation.roles);
        return tuning.drawInterface(clip, time, paused, looping);
    };
    const auto showFrame = [&] {
        int width{}, height{};
        glfwGetFramebufferSize(handle, &width, &height);
        const bool onDesktop = studio::app.workspace == studio::Workspace::Desktop;
        const auto& onScreen = waifu::StudioUi::studioDesktop(tuning);
        const bool figure = firstStart ? FirstStartUi::figure() : !onDesktop || !(onScreen.cornerPeek || onScreen.card.enabled);
        studio::stage.draw({renderer, *avatar, settings, renderView, studio::app.backdrop, onDesktop, figure,
                            firstStart ? &FirstStartUi::scene() : nullptr}, width, height);
        tuning.render();
        studio::takePicture(handle);
        studio::BackgroundLoad::present(handle);
    };
    // The clip a moment of the first start calls for. Other models rest in their idle pose instead.
    const auto playCue = [&](const FirstStartUi::Cue& cue) {
        const std::string prefix = waifu::default_character::clipPrefix;
        const auto named = clipByName(prefix + (cue.pose == FirstStartUi::Pose::Sleep ? "MC_Sleep_Loop" : cue.pose == FirstStartUi::Pose::Wake ? "Gal_Surprise_Start"
                                                : cue.pose == FirstStartUi::Pose::Listen ? "Gal_Idle" : "MC_Idle_Loop"));
        const std::size_t wanted = named ? *named : voiceIdle.value_or(0);
        if (!avatar->clipCount() || (wanted == clip && !paused && cue.seconds > 0)) return;
        if (cue.seconds > 0) avatar->beginPoseTransition(cue.seconds, 0.55f);
        clip = wanted;
        time = 0;
        paused = false;
        looping = cue.pose != FirstStartUi::Pose::Wake || !named;
    };
    if (firstStart) {
        tuning.setFrame(settings, renderView, renderer, *avatar, clip, voice ? &*voice : nullptr, modelName, &animation.roles);
        FirstStartUi::begin(tuning, *firstStart);
    }
#if defined(_WIN32) || defined(__APPLE__)
    struct StopThreads {
        ~StopThreads() {
            studio::app.updates.stop();
            studio::app.account.stop();
        }
    } stopThreads;
    studio::app.website = waifu::websiteCopy(waifu::projectFolder(runningExecutable()));
    if (!firstStart && !studio::capturing()) studio::app.updates.start(waifu::updatePlace(waifu::projectFolder(runningExecutable())));
    if (!testing && (!firstStart || firstStart->website || firstStart->flow == FirstStartUi::Flow::Account))
        studio::app.account.start((voiceDirectory.empty() ? waifu::projectFolder(runningExecutable()) / "build" / "voice-chat" : voiceDirectory) / "account.key", WAIFU_VERSION);
#endif
    while (!studio::app.quit) {
        glfwPollEvents();
#if defined(_WIN32) || defined(__APPLE__)
        if (const auto page = studio::app.account.takePage()) studio::openWithWindows(waifu::pathFromUtf8(*page).c_str());
        if (studio::app.updates.takeRestart()) studio::app.updating = studio::app.quit = true;
#endif
        if (studio::capturing() && !studio::stepCapture(handle)) break;
        if (glfwWindowShouldClose(handle)) { // The window's own close button asks first.
            glfwSetWindowShouldClose(handle, GLFW_FALSE);
            if (live) break;
            studio::app.dialog = studio::Dialog::Quit;
        }
        // Before Live waits for its next frame, so a press or release is not left behind.
        if (voice) voice->updateDictation(!live && tuning.recordingShortcut(), clock());
#if defined(_WIN32) || defined(__APPLE__)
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
#ifdef __APPLE__
        if (waifu::mac::takeReopened()) showStudio(); // Where Windows would open a second compAInion.
#endif
        if (!live && tuning.takeLiveRequest() && !studio::capturing()) goLive();
        if (!live && !firstStart && !studio::capturing()) overlay.showTray(tuning.desktopPresentation()); // Its shortcut may have been changed.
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
                transcriptOverlay->update(clock(), voice->showTranscript, live, voice->microphoneOverlay, handle);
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
        if (approvalPrompt) {
            waifu::ApprovalScene scene;
            scene.live = live;
            if (const auto area = overlay.onScreen()) scene.her = {area->left, area->top, area->right, area->bottom};
#ifdef __APPLE__
            scene.studio = live ? nullptr : (void*)glfwGetCocoaWindow(handle);
#else
            scene.studio = live ? nullptr : glfwGetWin32Window(handle);
#endif
            const auto color = [](const ui::Color& c) { return waifu::ApprovalColor{c.r, c.g, c.b, c.a}; };
            const auto& t = ui::theme;
            scene.look = {color(t.a), color(t.onA), color(t.bg), color(t.surface), color(t.panel),
                          color(t.fg), color(t.dim), color(t.controlRest), color(t.controlHover)};
            scene.captureHidden = hiddenFromCaptureAt >= 0.0;
            approvalPrompt->update(std::move(scene));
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
        if (firstStart) {
            if (input.nextModel) FirstStartUi::offer(*std::exchange(input.nextModel, std::nullopt));
            if (const auto chosen = FirstStartUi::takeModel()) {
                std::string problem;
                try {
                    std::unique_ptr<waifu::Avatar> model;
                    const auto read = [&] { model = std::make_unique<waifu::Avatar>(*chosen); };
                    if (background) {
                        background->run(read, [&] {
                            glfwPollEvents();
                            frameInterface();
                            showFrame();
                        });
                        glfwSwapInterval(appliedVsync ? 1 : 0);
                    } else read();
                    installModel(std::move(model), *chosen);
                } catch (const std::exception& error) {
                    problem = error.what();
                    while (glGetError() != GL_NO_ERROR) {}
                }
                FirstStartUi::modelOpened(problem);
                previous = clock();
            }
            if (const auto cue = FirstStartUi::takeCue()) playCue(*cue);
            if (const auto ending = FirstStartUi::end(); ending != FirstStartUi::End::None) {
                FirstStartUi::close();
                if (ending == FirstStartUi::End::Quit || studio::capturing() || !afterFirstStart) break;
                // What comes next takes a while to open. This window stays until it has.
                const waifu::OtherWindow other(waifu::runningExecutable());
                auto next = std::async(std::launch::async, [&] { afterFirstStart(ending == FirstStartUi::End::Session, FirstStartUi::endLive()); });
                const double began = clock();
                while (clock() - began < 60 && !other.visible() &&
                       (ending == FirstStartUi::End::Studio || next.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) {
                    glfwPollEvents();
                    frameInterface();
                    showFrame();
                }
                glfwHideWindow(handle);
                next.get(); // A voice session is watched until it ends.
                return;
            }
        }
        if (!studio::app.scriptedDrop.empty()) input.nextModel = std::exchange(studio::app.scriptedDrop, {});
        if (input.nextModel && waifu::isCharacterFile(*input.nextModel))
            waifu::StudioUi::offerCharacter(tuning, *std::exchange(input.nextModel, std::nullopt));
        if (input.nextModel && waifu::StudioUi::takeModel(tuning, *input.nextModel)) input.nextModel.reset();
        if (input.nextModel) {
            try {
                loadModel(*input.nextModel);
                if (activeCharacter) {
                    activeCharacter.reset();
#if defined(_WIN32) || defined(__APPLE__)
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
#if defined(_WIN32) || defined(__APPLE__)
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
            const auto rest = [&](const std::optional<std::size_t>& role) { return role ? avatar->clipName(*role) : std::string_view{}; };
            studio::app.characterChanged = activeCharacter && (activeCharacter->model != modelPath || activeCharacter->idle != rest(voiceIdle) ||
                                                               activeCharacter->thinking != rest(voiceThink));
            seeked = frameInterface();
            if (tuning.takeCharacterRenderReload()) reloadRendering();
            if (const auto added = waifu::StudioUi::takeImported(tuning)) {
                try {
                    openCharacter(*added);
                    studio::lookSaved(settings);
                    seeked = true;
                    setTitle();
                    previous = clock();
                    tuning.reportStatus("Added " + activeCharacter->entry.name);
                } catch (const std::exception& error) {
                    // A model that can't be opened is of no use, so she doesn't stay.
                    if (!activeCharacter || activeCharacter->entry.id != *added) characters.discard(*added);
                    tuning.reportStatus(std::string("Could not add her: ") + error.what());
                    while (glGetError() != GL_NO_ERROR) {}
                }
                findHeadshotsDue();
                refreshCharacters();
            }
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
                    } else if (request->action == waifu::CharacterAction::Export) {
                        waifu::StudioUi::startExport(characters, request->id, request->name, request->file);
                    } else if (request->action == waifu::CharacterAction::Import) {
                        waifu::StudioUi::startImport(characters);
                    } else if (request->action == waifu::CharacterAction::Add) {
                        std::unique_ptr<waifu::Avatar> model;
                        try {
                            model = readModel(request->file);
                        } catch (const std::exception& error) { // Before anything is made.
                            throw std::runtime_error("Could not open " + utf8(request->file.filename()) + ": " + error.what());
                        }
                        waifu::CharacterProfile profile;
                        profile.model = fs::absolute(request->file);
                        for (std::size_t i = 0; i < model->clipCount(); ++i) profile.clips.emplace_back(model->clipName(i));
                        const auto roles = companionClips(*model).roles;
                        if (roles.idle) profile.idle = profile.clips[*roles.idle];
                        if (roles.thinking) profile.thinking = profile.clips[*roles.thinking];
                        if (!profile.clips.empty()) {
                            profile.clipIndex = roles.idle.value_or(0);
                            profile.clip = profile.clips[profile.clipIndex];
                        }
                        profile.rendering = settings; // Starts with the look on screen, like one that is saved as new.
                        profile.voice = request->voice;
#ifdef _WIN32
                        profile.cornerPeek = tuning.desktopPresentation();
#endif
                        const auto added = characters.create(std::move(profile), request->name, request->personality);
                        try {
                            openCharacter(added.id, std::move(model));
                        } catch (...) {
                            if (!activeCharacter || activeCharacter->entry.id != added.id) characters.discard(added.id);
                            throw;
                        }
                        studio::lookSaved(settings);
                        seeked = true;
                        setTitle();
                        previous = clock();
                        tuning.finishCharacterCreation();
                        findHeadshotsDue();
                        tuning.reportStatus("Added " + activeCharacter->entry.name);
                    } else {
                        auto profile = snapshot();
#if defined(_WIN32) || defined(__APPLE__)
                        profile.cornerPeek = tuning.desktopPresentation(); // Starts with the look on screen.
#endif
                        const auto existing = characters.entries();
                        const auto replaced = std::ranges::find(existing, request->id, &waifu::CharacterEntry::id);
                        if (!request->id.empty() && replaced != existing.end()) {
                            profile.entry = *replaced;
                            characters.rename(profile, request->name, request->personality);
                        } else profile.entry = characters.create(profile, request->name, request->personality);
#if defined(_WIN32) || defined(__APPLE__)
                        if (speech) speech->interrupt();
#endif
                        markCharacterActive(std::move(profile));
                        studio::lookSaved(settings);
                        tuning.finishCharacterCreation();
                        if (!firstStart) {
                            findHeadshotsDue();
                            tuning.reportStatus("Saved " + activeCharacter->entry.name);
                        }
                    }
                } catch (const std::exception& error) {
                    if (request->action == waifu::CharacterAction::Create || request->action == waifu::CharacterAction::Add) tuning.reportCharacterCreateError(error.what());
                    else tuning.reportStatus(error.what());
                    studio::app.exportNext = false; // Not with changes that couldn't be saved.
                    while (glGetError() != GL_NO_ERROR) {}
                }
            }
            // Takes a moment, so not while she is talking.
            bool talking = false;
#if defined(_WIN32) || defined(__APPLE__)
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
#if defined(_WIN32) || defined(__APPLE__)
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
#if defined(_WIN32) || defined(__APPLE__)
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
#if defined(_WIN32) || defined(__APPLE__)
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
        if (voice && !firstStart) {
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
#if defined(_WIN32) || defined(__APPLE__)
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
        showFrame();
        // A minimized window draws nothing and vsync may stop throttling it; idle briefly instead of spinning.
        // 10 ms keeps speech audio fed and voice controls responsive.
        if (glfwGetWindowAttrib(handle, GLFW_ICONIFIED)) glfwWaitEventsTimeout(0.01);
    }
}

const char* const withoutVoiceWebsite = "Sign in to your compAInion account in Settings, then start compAInion again to talk to her.";
const char* const withoutVoice = "Add your DeepSeek and Fish Audio keys in Settings, then start compAInion again to talk to her.";

// The shaders of the project folder this executable belongs to, so an installed copy edits its own files. Without
// one, the renderer falls back to the source folder it was built from.
fs::path projectShaders(const fs::path& directory) {
    for (auto candidate = directory; !candidate.empty(); candidate = candidate.parent_path()) {
        if (fs::is_regular_file(candidate / "tools" / "voice_chat.py") &&
            fs::is_regular_file(candidate / "shaders" / "lighting.frag"))
            return candidate / "shaders";
        if (candidate == candidate.root_path()) break;
    }
    return {};
}

#if defined(_WIN32) || defined(__APPLE__)
void runFirstStart(const fs::path& executable, waifu::FirstStartUi::Options options, const fs::path& shaders,
                   const std::function<void(bool, bool)>& after) {
    const auto directory = executable.parent_path();
    ui::assets = directory / "assets";
    options.project = waifu::projectFolder(executable);
    options.sample = fs::absolute(directory / "assets" / "CesiumMan.glb");
    if (const auto hers = options.project / "models" / waifu::default_character::model; fs::is_regular_file(hers)) options.hers = hers;
    fs::path model = options.hers.empty() ? options.sample : options.hers;
    if (options.flow == waifu::FirstStartUi::Flow::Account) {
        // Always hers, or the sample without it.
    } else if (const auto progress = waifu::FirstStartProgress::load(options.progress);
               progress && !progress->model.empty() && fs::is_regular_file(progress->model)) model = progress->model;
    // The look a voice session starts with.
    const auto look = directory / "presets" / waifu::default_character::startingLook;
    const bool known = fs::is_regular_file(look);
    runViewer(model, false, known ? look : directory / "render.cfg", !known, directory / "presets", 0, options.voice,
              shaders.empty() ? projectShaders(directory) : shaders, false, systemPromptFile(directory),
              characterDirectory(directory), false, options, {}, after);
}

// What opening the app does: the first start on a new computer, and otherwise her voice session.
int startCompanion(const fs::path& executable, bool startup) {
    const auto directory = executable.parent_path();
    waifu::FirstStartUi::Options options;
    options.voice = waifu::projectFolder(executable) / "build" / "voice-chat";
    const auto local = environmentPath("LOCALAPPDATA");
    options.progress = (local.empty() ? directory : local / "WaifuAI") / "first-start.cfg";
    options.website = waifu::websiteCopy(waifu::projectFolder(executable));
    const auto need = waifu::firstStartNeed(options.progress, characterDirectory(directory), options.voice, options.website);
    options.signIn = need == waifu::FirstStartNeed::SignIn;
    options.live = startup;
    // Someone in the middle of the first start finishes that first.
    if (need != waifu::FirstStartNeed::Setup && waifu::updateAtStart(executable, startup)) return 0;
    int result = 0;
    bool update = false;
    const auto open = [&](bool session, bool live) {
        if (session) result = startVoiceSession(executable, live, update);
        else waifu::openWithoutVoice(executable, live);
    };
    if (need == waifu::FirstStartNeed::Setup || options.signIn) runFirstStart(executable, options, {}, open);
    else open(need == waifu::FirstStartNeed::No, startup);
    // The session has ended, so nothing of it is left that the installer would have to wait for.
    while (std::exchange(update, false) && !waifu::startInstaller(waifu::updatePlace(waifu::projectFolder(executable)), false)) open(true, false);
    return result;
}

// The first start to look at, whether or not this computer needs it. Everything it saves goes to a folder of its own.
void tryFirstStart(const fs::path& executable, waifu::FirstStartUi::Options options, fs::path voice, const fs::path& shaders) {
    if (voice.empty()) {
        const auto folder = fs::temp_directory_path() / "compAInion first start";
        fs::remove_all(folder);
        fs::create_directories(folder);
#ifdef __APPLE__
        setenv("LOCALAPPDATA", folder.c_str(), 1);
        setenv("WAIFU_CHARACTER_DIRECTORY", (folder / "characters").c_str(), 1);
#else
        _wputenv_s(L"LOCALAPPDATA", folder.c_str());
        _wputenv_s(L"WAIFU_CHARACTER_DIRECTORY", (folder / "characters").c_str());
#endif
        voice = folder / "voice";
    }
    options.trial = true;
    options.voice = fs::absolute(voice);
    options.progress = options.voice / "first-start.cfg";
    runFirstStart(executable, options, shaders, {});
}
#endif

} // namespace

int main(int argc, char** argv) {
    try {
#if defined(_WIN32) || defined(__APPLE__)
        attachParentConsole();
        const auto executable = runningExecutable();
        const bool startup = argc == 2 && std::string_view(argv[1]) == "--startup";
        if (argc == 1 || startup) return startCompanion(executable, startup);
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
        std::string opening;
        std::optional<waifu::FirstStartUi::Options> firstStart;
        unsigned speechSampleRate = 0;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg == "--help" || arg == "-h") {
                std::cout << "Usage: compAInion [--viewer-only] [--startup] [--studio|--live] [--first-start [own|account|website|sign-in]] [--smoke-test] [--capture script folder] [--restore-character] [--settings file] [--shader-dir folder] [model.glb|model.gltf]\n"
#if defined(_WIN32) || defined(__APPLE__)
                             "Run with no arguments to start voice chat with the last-used character.\n"
#endif
                             "--first-start tries the first setup in a folder of its own. Your characters, keys and settings stay as they are.\n"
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
            else if (arg == "--without-voice") opening = waifu::websiteCopy(waifu::projectFolder(executable)) ? withoutVoiceWebsite : withoutVoice;
            else if (arg == "--first-start") {
                firstStart.emplace();
                const std::string_view which = i + 1 < argc ? argv[i + 1] : "";
                if (which == "account") firstStart->flow = waifu::FirstStartUi::Flow::Account;
                firstStart->signIn = which == "sign-in";
                firstStart->website = which == "website" || firstStart->signIn;
                if (firstStart->website || which == "account" || which == "own") ++i;
            }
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
        if (firstStart) {
            tryFirstStart(executable, *firstStart, voiceDirectory, shaderDirectory);
            return 0;
        }
        ui::assets = directory / "assets";
        restoreCharacter |= (model.empty() && settings.empty()) ||
                            environmentPath("WAIFU_RESTORE_CHARACTER") == fs::path("1");
        if (model.empty()) model = directory / "assets" / "CesiumMan.glb";
        const bool optionalSettings = settings.empty();
        if (optionalSettings) settings = directory / "render.cfg";
        if (shaderDirectory.empty()) shaderDirectory = projectShaders(directory);
        runViewer(model, smokeTest, settings, optionalSettings, directory / "presets", speechSampleRate,
                  voiceDirectory, shaderDirectory, startLive, systemPromptFile(directory), characterDirectory(directory),
                  restoreCharacter, std::nullopt, opening);
#if defined(_WIN32) || defined(__APPLE__)
        if (studio::app.updating) waifu::finishForUpdate(executable, studio::capturing());
#endif
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "compAInion: " << error.what() << '\n';
#ifdef __APPLE__
        // Opened from Finder there is no terminal to read, so show the error.
        if (!isatty(STDERR_FILENO) && !studio::capturing() && std::getenv("WAIFU_OPENED_FROM_FINDER")) waifu::mac::showError(error.what());
#endif
#ifdef _WIN32
        // Launched by double-click there is no console to read, so show the error.
        if (!GetConsoleWindow()) {
            MessageBoxW(nullptr, waifu::wide(error.what()).c_str(), L"compAInion", MB_OK | MB_ICONERROR);
        }
#endif
        return 1;
    }
}
