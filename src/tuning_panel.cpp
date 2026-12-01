#include "tuning_panel.hpp"

#include "avatar.hpp"
#include "new_menu/menu.hpp"
#include "render_settings.hpp"
#include "render_settings_fields.hpp"
#include "renderer.hpp"
#ifdef _WIN32
#include "desktop_overlay.hpp"
#endif

#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace waifu {
namespace {

using menu::px;

constexpr auto studioNavigation = "Navigation";
constexpr auto studioInspector = "Inspector";
constexpr auto studioTimeline = "Timeline";
const ImGuiID studioDockspace = ImHashStr("WaifuAI Studio workspace");
constexpr auto studioDockFlags = ImGuiDockNodeFlags_PassthruCentralNode |
                                 ImGuiDockNodeFlags_NoDockingOverCentralNode;

// Order matches play_lipsync.mjs. Append new models so saved selections keep their index.
constexpr const char* fishModels[]{"S2.1 Pro (Free)", "S2.1 Pro (Paid)", "Drama 3", "S2 Pro", "S1", "S3 Pro"};
constexpr const char* fishQualities[]{"High", "Balanced", "Fast"};

bool validFishVoice(std::string_view value) {
    return value.size() == 32 && std::ranges::all_of(value, [](unsigned char ch) {
        return std::isxdigit(ch) != 0;
    });
}

void writeVoiceControl(const std::filesystem::path& path, const auto& write) {
    auto temporary = path;
    temporary += ".tmp";
    std::ofstream out(temporary);
    write(out);
    out.close();
    if (!out) throw std::runtime_error("Could not save voice controls");
    std::filesystem::rename(temporary, path);
}

// The core-only GL loader omits these optional driver query tokens.
constexpr GLenum dedicatedVideoMemory = 0x9047; // GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX
constexpr GLenum freeVideoMemory = 0x9049;      // GL_GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX
constexpr GLenum freeTextureMemory = 0x87FC;   // GL_TEXTURE_FREE_MEMORY_ATI

void drawFrameRate() {
    const float fps = ImGui::GetIO().Framerate;
    if (fps > 0.0f) ImGui::Text("%.1f FPS   %.2f ms/frame", fps, 1000.0f / fps);
    else ImGui::TextUnformatted("Measuring frame rate");
}

std::string labelFor(std::string_view key) {
    const auto name = key.substr(key.find('.') + 1);
    if (name == "msaa") return "MSAA";
    if (name == "fxaa") return "FXAA";
    std::string label(name);
    std::ranges::replace(label, '_', ' ');
    label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
    return label;
}

// Draws the render settings whose section passes `wanted`. Sections become collapsible headers, or plain
// groups when there is only one, and the first one starts open.
void sliders(RenderSettings& settings, const auto& wanted, bool headers) {
    bool show = false;
    bool first = true;
    const auto section = [&](const char* name) {
        const std::string_view title(name);
        show = false;
        if (title == "Diagnostics" || !wanted(title)) return;
        if (!headers) {
            menu::heading(name);
            show = true;
        } else {
            show = menu::header(name, first);
        }
        first = false;
    };
    const auto control = [&](const char* key, auto&& draw) {
        if (show) {
            ImGui::PushID(key);
            draw(labelFor(key).c_str());
            ImGui::PopID();
        }
    };
    const auto number = [&](const char* key, auto& value, auto minimum, auto maximum) {
        control(key, [&](const char* label) {
            constexpr auto clamp = ImGuiSliderFlags_AlwaysClamp;
            if constexpr (std::is_same_v<std::remove_reference_t<decltype(value)>, int>) {
                menu::sliderInt(label, &value, minimum, maximum, "%d", clamp);
            } else {
                const float speed = (maximum - minimum) / 250.0f;
                menu::dragFloat(label, &value, speed, minimum, maximum, maximum <= 0.1f ? "%.5f" : "%.3f", clamp);
            }
        });
    };
    const auto flag = [&](const char* key, bool& value) {
        control(key, [&](const char* label) { menu::checkbox(label, &value); });
    };
    const auto vector = [&](const char* key, glm::vec3& value, bool direction = false) {
        control(key, [&](const char* label) {
            if (direction) {
                auto edited = value;
                if (menu::direction(label, glm::value_ptr(edited), 0.01f, -10.0f, 10.0f) && glm::dot(edited, edited) > 1e-8f) {
                    value = edited;
                }
            } else {
                menu::colorEdit(label, glm::value_ptr(value));
            }
        });
    };
    const auto choices = [&](const char* key, int& value, const auto& values) {
        control(key, [&](const char* label) {
            const auto display = [](int option) { return option == 0 ? std::string("Off") : std::to_string(option); };
            if (menu::beginCombo(label, display(value).c_str())) {
                for (int candidate : values) {
                    const bool selected = value == candidate;
                    if (menu::selectable(display(candidate).c_str(), selected)) value = candidate;
                    if (selected) ImGui::SetItemDefaultFocus();
                }
                menu::endCombo();
            }
        });
    };
    visitRenderSettings(settings, section, number, flag, vector, choices);
}

// Short help shown on hover, for options whose name doesn't say enough.
void hint(const char* text) {
    ImGui::SetItemTooltip("%s", text);
}

} // namespace

VoiceControls::VoiceControls(const std::filesystem::path& directory, std::filesystem::path permissionFile)
    : settingsFile(directory / "controls.cfg"), desktopPermissionFile(std::move(permissionFile)),
      microphones{{-1, "Windows default"}} {
    std::ifstream settings(settingsFile);
    settings >> microphone >> volume >> replyDelayMs >> bufferReply >> muteMicrophone >> muteVoice;
    settings >> talkMode >> talkShortcut.key >> muteShortcut.key;
    settings >> replyTransitionPreset;
    settings >> transitionMotion;
    settings >> microphoneOverlay;
    settings >> fishModel >> fishQuality;
    std::string voiceId;
    if (settings >> voiceId) {
        std::string reference;
        if (settings >> reference) {
            std::istringstream speedField(voiceId);
            double speed;
            if (speedField >> speed && speedField.eof() && std::isfinite(speed)) fishSpeed = speed;
            voiceId = std::move(reference);
            int wait;
            if (settings >> wait && (wait == 0 || wait == 1)) {
                waitForLoopEnd = wait == 1;
                int emotional, animating;
                if (settings >> emotional && (emotional == 0 || emotional == 1)) {
                    emotions = emotional == 1;
                    if (settings >> animating && (animating == 0 || animating == 1)) {
                        animationControl = animating == 1;
                        int seeing;
                        if (settings >> seeing && (seeing == 0 || seeing == 1)) {
                            screenAccess = seeing == 1;
                            int copying;
                            if (settings >> copying && (copying == 0 || copying == 1)) clipboardAccess = copying == 1;
                        }
                    }
                }
            }
        }
        if (validFishVoice(voiceId)) fishVoiceReference = std::move(voiceId);
    }
    int talkModifiers, muteModifiers;
    if (settings >> talkModifiers >> muteModifiers) {
        talkShortcut.modifiers = talkModifiers;
        muteShortcut.modifiers = muteModifiers;
    }
    std::ranges::copy(fishVoiceReference, fishVoiceDraft.begin());
    fishModel = std::clamp(fishModel, 0, IM_ARRAYSIZE(fishModels) - 1);
    fishQuality = std::clamp(fishQuality, 0, IM_ARRAYSIZE(fishQualities) - 1);
    replyTransitionPreset = std::clamp(replyTransitionPreset, 0, 1);
    transitionMotion = std::clamp(transitionMotion, 0, 100);
    talkMode = std::clamp(talkMode, 0, 2);
    if (!validShortcut(talkShortcut, false, true)) talkShortcut = {GLFW_KEY_V, legacyVoiceModifiers};
    if (!validShortcut(muteShortcut, true, true) ||
        sameShortcut(effectiveVoiceShortcut(talkShortcut, false), effectiveVoiceShortcut(muteShortcut, false)) ||
        sameShortcut(effectiveVoiceShortcut(talkShortcut, true), effectiveVoiceShortcut(muteShortcut, true)))
        muteShortcut = {};
    volume = std::clamp(volume, 0, 100);
    replyDelayMs = std::clamp(replyDelayMs, 0, 3000);
    std::ifstream devices(directory / "microphones.txt");
    int index;
    std::string name;
    while (devices >> index && devices.get() == '\t' && std::getline(devices, name)) {
        if (index >= 0 && !name.empty()) microphones.emplace_back(index, name);
    }
    if (std::none_of(microphones.begin(), microphones.end(), [&](const auto& entry) {
            return entry.first == microphone;
        })) microphone = -1;
    if (!desktopPermissionFile.empty()) {
        std::ifstream permissions(desktopPermissionFile);
        std::string mode;
        if (std::getline(permissions, mode) && mode == "automatic") desktopPermissions = 1;
    }
    std::ifstream fullAccess(directory / "full-disk-access.txt");
    std::string fullAccessMode;
    fullDiskAccess = fullAccess >> fullAccessMode && fullAccessMode == "on";
    // A request left over from an earlier session must not replay on startup.
    std::ifstream request(directory / "animation-request.txt");
    request >> animationRequestId_;
    std::ifstream capture(directory / "capture-request.txt");
    capture >> captureRequestId_;
    std::ifstream gestures(directory / "speech-gestures.txt");
    std::string gestureMode;
    speechGestures = gestures >> gestureMode && gestureMode == "on";
    std::ifstream holding(directory / "hold-gestures.txt");
    std::string holdMode;
    holdGestures = holding >> holdMode && holdMode == "on";
    std::ifstream ducking(directory / "duck-apps.txt");
    std::string duckMode;
    int amount = 75;
    duckApps = ducking >> duckMode && duckMode == "on";
    if (ducking >> amount) duckAmount = std::clamp(amount, 0, 100);
}

void VoiceControls::setHoldGestures(bool enabled) {
    writeVoiceControl(settingsFile.parent_path() / "hold-gestures.txt", [&](auto& out) {
        out << (enabled ? "on" : "off") << '\n';
    });
    holdGestures = enabled;
}

void VoiceControls::setDuckApps(bool enabled) {
    writeVoiceControl(settingsFile.parent_path() / "duck-apps.txt", [&](auto& out) {
        out << (enabled ? "on" : "off") << ' ' << duckAmount << '\n';
    });
    duckApps = enabled;
}

void VoiceControls::setDuckAmount(int percent) {
    percent = std::clamp(percent, 0, 100);
    writeVoiceControl(settingsFile.parent_path() / "duck-apps.txt", [&](auto& out) {
        out << (duckApps ? "on" : "off") << ' ' << percent << '\n';
    });
    duckAmount = percent;
}

void VoiceControls::setSpeechGestures(bool enabled) {
    writeVoiceControl(settingsFile.parent_path() / "speech-gestures.txt", [&](auto& out) {
        out << (enabled ? "on" : "off") << '\n';
    });
    speechGestures = enabled;
}

void VoiceControls::setDesktopPermissions(int mode) {
    writeVoiceControl(desktopPermissionFile, [&](auto& out) {
        out << (mode == 1 ? "automatic" : "ask") << '\n';
    });
    desktopPermissions = mode;
}

void VoiceControls::setFullDiskAccess(bool enabled) {
    writeVoiceControl(settingsFile.parent_path() / "full-disk-access.txt", [&](auto& out) {
        out << (enabled ? "on" : "off") << '\n';
    });
    fullDiskAccess = enabled;
}

void VoiceControls::save() const {
    writeVoiceControl(settingsFile, [&](auto& out) {
        out << microphone << ' ' << volume << ' ' << replyDelayMs << ' ' << bufferReply << ' '
            << muteMicrophone << ' ' << muteVoice << ' ' << talkMode << ' ' << talkShortcut.key << ' ' << muteShortcut.key
            << ' ' << replyTransitionPreset << ' ' << transitionMotion << ' ' << microphoneOverlay
            << ' ' << fishModel << ' ' << fishQuality << ' ' << fishSpeed << ' ' << fishVoiceReference
            << ' ' << waitForLoopEnd << ' ' << emotions << ' ' << animationControl << ' ' << screenAccess << ' ' << clipboardAccess
            << ' ' << talkShortcut.modifiers << ' ' << muteShortcut.modifiers << '\n';
    });
}

void VoiceControls::applyCharacterVoice(const CharacterVoice& settings) {
    auto previous = static_cast<const CharacterVoice&>(*this);
    static_cast<CharacterVoice&>(*this) = settings;
    fishModel = std::clamp(fishModel, 0, IM_ARRAYSIZE(fishModels) - 1);
    fishQuality = std::clamp(fishQuality, 0, IM_ARRAYSIZE(fishQualities) - 1);
    try {
        save();
    } catch (...) {
        static_cast<CharacterVoice&>(*this) = std::move(previous);
        throw;
    }
    fishVoiceDraft.fill('\0');
    std::ranges::copy(fishVoiceReference, fishVoiceDraft.begin());
}

void VoiceControls::sampleStatus(double now) {
    if (now < nextStatusSample_) return;
    nextStatusSample_ = now + 0.04;
    std::ifstream file(settingsFile.parent_path() / "status.txt");
    std::string state;
    if (std::getline(file, state) && !state.empty()) status_ = std::move(state);
    // Cissia asks for an animation by writing "<id> <clip name>". Each id is handled once.
    std::ifstream request(settingsFile.parent_path() / "animation-request.txt");
    std::uint64_t id{};
    std::string clipName;
    if (request >> id && request.get() == ' ' && std::getline(request, clipName) &&
        !clipName.empty() && id != animationRequestId_) {
        animationRequestId_ = id;
        if (animationControl) animationRequest_ = std::move(clipName);
    }
    // Her screen capture writes "<id> hide" before a screenshot and "<id> show" after it.
    std::ifstream capture(settingsFile.parent_path() / "capture-request.txt");
    std::uint64_t captureId{};
    std::string mode;
    if (capture >> captureId >> mode && captureId != captureRequestId_ && (mode == "hide" || mode == "show")) {
        captureRequestId_ = captureId;
        captureRequest_ = CaptureRequest{captureId, mode == "hide"};
    }
}

void VoiceControls::acknowledgeCapture(std::uint64_t id) const {
    writeVoiceControl(settingsFile.parent_path() / "capture-ack.txt", [&](auto& out) { out << id << '\n'; });
}

bool VoiceControls::thinking() const {
    return status_ == "Waiting for DeepSeek" || status_.starts_with("Working: ") ||
           status_ == "Generating audio" || status_ == "Waiting to speak";
}

bool VoiceControls::replyInProgress() const {
    return thinking() || status_ == "Transcribing speech" || status_ == "Reading agent report" ||
           status_ == "Looking at your screen" || status_ == "Looking at your clipboard" ||
           status_ == "Speaking";
}

std::string_view VoiceControls::thoughtBubbleText() const {
    if (status_ == "Transcribing speech") return "Understanding what you said...";
    if (status_ == "Waiting for DeepSeek") return "Thinking through a reply...";
    if (status_ == "Reading agent report") return "Reading the agent's report...";
    if (status_ == "Looking at your screen") return "Looking at your screen...";
    if (status_ == "Looking at your clipboard") return "Checking the clipboard...";
    if (status_ == "Generating audio" || status_ == "Waiting to speak") return "Preparing to speak...";
    if (status_ == "Working: delegate coding task") return "Asking a coding agent...";
    if (status_ == "Working: read file") return "Reading a file...";
    if (status_ == "Working: run command") return "Running a command...";
    if (status_.starts_with("Working: ")) return "Working on your request...";
    return {};
}

float VoiceControls::replyBlendSeconds(bool intoThinking) const {
    if (replyTransitionPreset == 1) return intoThinking ? 1.0f : 0.85f;
    return intoThinking ? 0.65f : 0.55f;
}

void VoiceControls::updateHotkeys(GLFWwindow* window, bool typing, bool live, std::optional<bool> cornerListening) {
    const bool focused = glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_TRUE;
    const auto keyDown = [&](Shortcut binding) {
        if (typing) return false;
        binding = effectiveVoiceShortcut(binding, live);
#ifdef _WIN32
        if (live) return DesktopOverlay::globalShortcutDown(binding);
#endif
        return !live && focused && shortcutDown(binding, [window](int key) {
            return glfwGetKey(window, key) == GLFW_PRESS;
        });
    };
    const bool talkDown = talkMode != 0 && keyDown(talkShortcut);
    const bool muteDown = keyDown(muteShortcut);
    const bool talkChanged = previousMode_ != talkMode || previousTalkShortcut_ != talkShortcut;
    const bool toggleMute = muteDown && !muteDown_ && muteShortcut == previousMuteShortcut_;
    if (talkChanged || muteMicrophone || talkMode == 0) talkActive_ = false;
    else if (talkMode == 1) talkActive_ = talkDown;
    else if (talkDown && !talkDown_) talkActive_ = !talkActive_;
    const bool cornerManual = talkMode == 0 && cornerListening.has_value();
    const bool recording = !muteMicrophone && (talkActive_ || cornerListening.value_or(false));
    if (recording != publishedTalk_ || cornerManual != publishedCornerManual_) {
        writeVoiceControl(settingsFile.parent_path() / "talk.txt", [&](auto& out) {
            out << recording;
            if (cornerManual) out << " 1";
            out << '\n';
        });
        if (recording && !publishedTalk_) talkStarted_ = true;
        publishedTalk_ = recording;
        publishedCornerManual_ = cornerManual;
    }
    talkDown_ = talkDown;
    muteDown_ = muteDown;
    previousMode_ = talkMode;
    previousTalkShortcut_ = talkShortcut;
    previousMuteShortcut_ = muteShortcut;
    if (toggleMute) {
        muteVoice = !muteVoice;
        save();
    }
}

TuningPanel::TuningPanel(GLFWwindow* window, const std::filesystem::path& layoutFile) : window_(window) {
    if (const auto* renderer = glGetString(GL_RENDERER)) {
        gpuRenderer_ = reinterpret_cast<const char*>(renderer);
    }
    if (glfwExtensionSupported("GL_NVX_gpu_memory_info")) {
        gpuMemoryQuery_ = GpuMemoryQuery::Dedicated;
        glGetIntegerv(dedicatedVideoMemory, &totalMemoryKiB_);
    } else if (glfwExtensionSupported("GL_ATI_meminfo")) {
        gpuMemoryQuery_ = GpuMemoryQuery::TexturePool;
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    if (!layoutFile.empty()) {
        std::error_code error;
        std::filesystem::create_directories(layoutFile.parent_path(), error);
        const auto filename = layoutFile.u8string();
        layoutFilename_.assign(filename.begin(), filename.end());
    }
    auto& io = ImGui::GetIO();
    io.IniFilename = layoutFilename_.empty() ? nullptr : layoutFilename_.c_str();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_DockingEnable;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    menu::initialize();
    if (!ImGui_ImplGlfw_InitForOpenGL(window, true)) {
        ImGui::DestroyContext();
        throw std::runtime_error("Could not initialize the ImGui window backend");
    }
    if (!ImGui_ImplOpenGL3_Init("#version 330 core")) {
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        throw std::runtime_error("Could not initialize the ImGui OpenGL backend");
    }
}

TuningPanel::~TuningPanel() {
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
}

namespace {

void sameLineIfFits(float nextWidth, float spacing = -1.0f) {
    const float gap = spacing < 0.0f ? ImGui::GetStyle().ItemSpacing.x : spacing;
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + gap + nextWidth <= right) ImGui::SameLine(0.0f, gap);
}

void scaleDockSplits(ImGuiDockNode* node, float ratio) {
    if (!node) return;
    node->SizeRef.x *= ratio;
    node->SizeRef.y *= ratio;
    for (auto* child : node->ChildNodes) scaleDockSplits(child, ratio);
}

} // namespace

void TuningPanel::beginFrame(bool hasClips) {
#ifdef _WIN32
    cornerPreviewRequest_.reset();
#endif
    shortcutEditorDrawn_ = false;
    const auto down = [this](int key) { return glfwGetKey(window_, key) == GLFW_PRESS; };
    if (capturedKey_ != GLFW_KEY_UNKNOWN && !down(capturedKey_) && !heldShortcutModifiers(down))
        capturedKey_ = GLFW_KEY_UNKNOWN;
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    const float scale = ImGui_ImplGlfw_GetContentScaleForWindow(window_);
    if (scale > 0.0f && scale != uiScale_) {
        if (uiScale_ > 0.0f) {
            const float ratio = scale / uiScale_;
            scaleDockSplits(ImGui::DockBuilderGetNode(studioDockspace), ratio);
            ImGui::ScaleWindowsInViewport(static_cast<ImGuiViewportP*>(ImGui::GetMainViewport()), ratio);
        }
        uiScale_ = scale;
        menu::setScale(scale);
    }
    ImGui::NewFrame();

    const auto size = ImGui::GetIO().DisplaySize;
    viewport_ = {0, 0, static_cast<int>(size.x), static_cast<int>(size.y)};
    timelineVisible_ = visible_ && playbackVisible_ && hasClips;
}

void TuningPanel::drawDockspace(float top, bool resetLayout) {
    const auto display = ImGui::GetIO().DisplaySize;
    const ImVec2 size{display.x, std::max(1.0f, display.y - top)};
    if (resetLayout || !ImGui::DockBuilderGetNode(studioDockspace)) {
        ImGui::DockBuilderRemoveNode(studioDockspace);
        ImGui::DockBuilderAddNode(studioDockspace, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(studioDockspace, size);
        auto center = studioDockspace;
        const auto timeline = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down,
            std::min(px(130) / size.y, 0.36f), nullptr, &center);
        ImGuiID navigation, inspector;
        if (size.x < px(600)) {
            auto sidebar = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.48f, nullptr, &center);
            navigation = ImGui::DockBuilderSplitNode(sidebar, ImGuiDir_Up, 0.40f, nullptr, &inspector);
        } else {
            const float sidebar = std::clamp(size.x * 0.13f, px(145), px(210));
            const float properties = std::clamp(size.x * 0.27f, px(250), px(420));
            navigation = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, sidebar / size.x, nullptr, &center);
            inspector = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, properties / (size.x - sidebar),
                                                    nullptr, &center);
        }
        ImGui::DockBuilderDockWindow(studioNavigation, navigation);
        ImGui::DockBuilderDockWindow(studioInspector, inspector);
        ImGui::DockBuilderDockWindow(studioTimeline, timeline);
        ImGui::DockBuilderFinish(studioDockspace);
        ImGui::MarkIniSettingsDirty();
    }

    ImGui::SetNextWindowPos({0, top});
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    constexpr auto hostFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
    ImGui::Begin("##StudioWorkspace", nullptr, hostFlags);
    ImGui::PopStyleVar(2);
    ImGui::DockSpace(studioDockspace, size, studioDockFlags);
    ImGui::End();

    // The central node leaves a hole for both the OpenGL preview and camera input.
    const auto* center = ImGui::DockBuilderGetCentralNode(studioDockspace);
    if (center) {
        const auto x = static_cast<int>(center->Pos.x);
        const auto y = static_cast<int>(center->Pos.y);
        viewport_ = {x, y, static_cast<int>(center->Pos.x + center->Size.x) - x,
                          static_cast<int>(center->Pos.y + center->Size.y) - y};
    }
}

bool TuningPanel::shortcutInputBlocked() const {
    return editingShortcut_ || capturedKey_ != GLFW_KEY_UNKNOWN || ImGui::GetIO().WantTextInput;
}

bool TuningPanel::captureShortcutKey(int key, int action, int modifiers) {
    if (!recordingShortcut_) return capturedKey_ != GLFW_KEY_UNKNOWN && action != GLFW_RELEASE;
    if ((modifiers & GLFW_MOD_SUPER) || key == GLFW_KEY_LEFT_SUPER || key == GLFW_KEY_RIGHT_SUPER) return true;
    const auto modifier = modifierForKey(key);
    Shortcut chord{key, modifiers & shortcutModifiers & ~modifier};
    if (action == GLFW_PRESS && validShortcut(chord)) {
        capturedKey_ = key;
        if (modifier) modifierCandidate_ = chord;
        else recordedShortcut_ = chord;
    } else if (action == GLFW_RELEASE && modifierCandidate_ && modifierCandidate_->key == key) {
        recordedShortcut_ = modifierCandidate_;
    }
    if (recordedShortcut_) {
        recordingShortcut_ = false;
        modifierCandidate_.reset();
    }
    return action != GLFW_RELEASE;
}

bool TuningPanel::drawShortcutEditor(const char* label, Shortcut& binding, std::span<const Shortcut> conflicts,
                                     bool optional) {
    ImGui::PushID(label);
    ImGui::TextUnformatted(label);
    auto current = shortcutName(effectiveVoiceShortcut(binding, false));
    if (binding.modifiers == legacyVoiceModifiers && binding.key != GLFW_KEY_UNKNOWN)
        current += " / " + shortcutName(effectiveVoiceShortcut(binding, true)) + " in Live";
    if (menu::button((current + "###EditShortcut").c_str())) {
        shortcutDraft_ = effectiveVoiceShortcut(binding, false);
        ImGui::OpenPopup("##ShortcutEditor");
        editingShortcut_ = true;
    }

    bool changed = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
    const float width = std::min(ImGui::GetIO().DisplaySize.x - px(24), px(390));
    ImGui::SetNextWindowSizeConstraints({width, 0.0f}, {width, ImGui::GetIO().DisplaySize.y - px(24)});
    if (ImGui::BeginPopupModal("##ShortcutEditor", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        shortcutEditorDrawn_ = true;
        menu::titleBar(label);
        if (recordedShortcut_) shortcutDraft_ = *std::exchange(recordedShortcut_, std::nullopt);
        if (menu::button(recordingShortcut_ ? "Stop recording" : "Record shortcut")) {
            recordingShortcut_ = !recordingShortcut_;
            modifierCandidate_.reset();
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(recordingShortcut_ ? "Press a key or chord" : shortcutName(shortcutDraft_).c_str());
        if (recordingShortcut_) ImGui::TextWrapped("Tap and release a modifier to use it by itself.");
        const auto modifierBox = [&](const char* name, int flag) {
            bool on = (shortcutDraft_.modifiers & flag) != 0;
            ImGui::BeginDisabled(recordingShortcut_ || shortcutDraft_.key == GLFW_KEY_UNKNOWN ||
                                 (modifierForKey(shortcutDraft_.key) & flag));
            if (menu::checkbox(name, &on, true)) shortcutDraft_.modifiers ^= flag;
            ImGui::EndDisabled();
        };
        modifierBox("Ctrl", GLFW_MOD_CONTROL);
        ImGui::SameLine();
        modifierBox("Shift", GLFW_MOD_SHIFT);
        ImGui::SameLine();
        modifierBox("Alt", GLFW_MOD_ALT);
        if (optional && menu::button("Clear shortcut")) {
            shortcutDraft_ = {};
            recordingShortcut_ = false;
            modifierCandidate_.reset();
        }
        const bool duplicate = std::ranges::any_of(conflicts, [&](Shortcut other) {
            return sameShortcut(shortcutDraft_, other);
        });
        if (duplicate) ImGui::TextWrapped("That shortcut is already in use.");
        ImGui::BeginDisabled(recordingShortcut_ || duplicate || !validShortcut(shortcutDraft_, optional));
        const bool apply = menu::button("Apply");
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (menu::button("Cancel") || apply) {
            if (apply && binding != shortcutDraft_) {
                binding = shortcutDraft_;
                changed = true;
            }
            editingShortcut_ = recordingShortcut_ = false;
            modifierCandidate_.reset();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

bool TuningPanel::drawVoiceShortcut(const char* label, VoiceControls& voice, bool talk) {
    const Shortcut other = talk ? voice.muteShortcut : voice.talkShortcut;
    std::vector<Shortcut> conflicts(desktopPresentation_.studio.begin(), desktopPresentation_.studio.end());
    conflicts.push_back(effectiveVoiceShortcut(other, false));
    conflicts.push_back(effectiveVoiceShortcut(other, true));
#ifdef _WIN32
    conflicts.push_back(desktopPresentation_.peek);
    conflicts.push_back(desktopPresentation_.openStudio);
#endif
    return drawShortcutEditor(label, talk ? voice.talkShortcut : voice.muteShortcut, conflicts, !talk);
}

#ifdef _WIN32
void TuningPanel::setDesktopSettingsFile(std::filesystem::path path) {
    desktopSettingsFile_ = std::move(path);
    desktopDefaults_ = DesktopPresentation::load(desktopSettingsFile_);
    desktopPresentation_ = desktopDefaults_;
}

void TuningPanel::setCharacterCornerPeek(std::filesystem::path path, std::optional<CornerPeekSettings> settings) {
    characterCornerPeekFile_ = std::move(path);
    // The Corner Peek shortcut, how it activates, and listening while open belong to the whole app. Earlier
    // versions saved them per preset, so the first run adopts the active preset's values once as the global ones.
    const auto marker = desktopSettingsFile_.parent_path() / "peek-shortcut-global.txt";
    if (settings && !desktopSettingsFile_.empty() && !std::filesystem::exists(marker)) {
        desktopDefaults_.peek = settings->peek;
        desktopDefaults_.activation = settings->activation;
        desktopDefaults_.listenWithPeek = settings->listenWithPeek;
        try {
            desktopDefaults_.save(desktopSettingsFile_);
            std::ofstream(marker) << "Corner Peek shortcut settings are global.\n";
        } catch (...) {
            // Try again next launch; the values still apply for this session.
        }
    }
    desktopPresentation_ = desktopDefaults_;
    if (settings) {
        static_cast<CornerPeekSettings&>(desktopPresentation_) = *settings;
        desktopPresentation_.peek = desktopDefaults_.peek;
        desktopPresentation_.activation = desktopDefaults_.activation;
        desktopPresentation_.listenWithPeek = desktopDefaults_.listenWithPeek;
    }
}

void TuningPanel::drawCornerPreview(float maxHeight) {
    menu::heading("Corner Peek preview");
    if (menu::button(cornerPreviewCloseup_ ? "Show screen" : "Show close-up")) {
        cornerPreviewCloseup_ = !cornerPreviewCloseup_;
    }
    sameLineIfFits(ImGui::CalcTextSize("Light backdrop").x + px(25));
    menu::checkbox("Light backdrop", &cornerPreviewLight_, true);

    const auto layout = DesktopOverlay::previewLayout(window_, desktopDraft_);
    const int canvasWidth = cornerPreviewCloseup_ ? layout.size : layout.workWidth;
    const int spriteHeight = layout.size + layout.headroom;
    const int canvasHeight = cornerPreviewCloseup_ ? spriteHeight : layout.workHeight;
    const float scale = std::min(ImGui::GetContentRegionAvail().x / canvasWidth, maxHeight / canvasHeight);
    if (scale <= 0.0f) return;
    const ImVec2 size{canvasWidth * scale, canvasHeight * scale};
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const ImVec2 end{start.x + size.x, start.y + size.y};
    // An invisible button so the thought bubble can be dragged with the left mouse button.
    ImGui::InvisibleButton("Corner preview canvas", size);
    const bool canvasHovered = ImGui::IsItemHovered();
    const bool canvasActive = ImGui::IsItemActive();
    const bool canvasActivated = ImGui::IsItemActivated();
    if (!ImGui::IsItemVisible() || !cornerPreviewTexture_) {
        draggingThought_ = false;
        return;
    }

    const float left = start.x + (cornerPreviewCloseup_ ? 0.0f : layout.x * scale);
    const float top = start.y + (cornerPreviewCloseup_ ? 0.0f : (layout.y - layout.headroom) * scale);
    auto& thought = desktopDraft_.thoughtBubble;
    const auto bounds = DesktopOverlay::thoughtBubbleBounds(layout.size, spriteHeight, layout.size, thought);
    const auto mouse = ImGui::GetIO().MousePos;
    const float slop = px(3);
    const bool overBubble = cornerPreviewError_.empty() && bounds &&
        mouse.x >= left + bounds->left * scale - slop && mouse.x <= left + (bounds->left + bounds->width) * scale + slop &&
        mouse.y >= top + bounds->top * scale - slop && mouse.y <= top + (bounds->top + bounds->height) * scale + slop;
    if (canvasActivated && overBubble) {
        draggingThought_ = true;
        thoughtGrabMouseX_ = mouse.x;
        thoughtGrabMouseY_ = mouse.y;
        thoughtGrabOffsetX_ = thought.offsetX;
        thoughtGrabOffsetY_ = thought.offsetY;
    }
    if (draggingThought_ && canvasActive && thought.enabled) {
        // Screen y grows downward; a positive offset raises the bubble.
        thought.offsetX = thoughtGrabOffsetX_ + static_cast<int>(std::lround((mouse.x - thoughtGrabMouseX_) / scale));
        thought.offsetY = thoughtGrabOffsetY_ - static_cast<int>(std::lround((mouse.y - thoughtGrabMouseY_) / scale));
        DesktopOverlay::clampThoughtOffset(thought, layout.size);
    } else {
        draggingThought_ = false;
    }
    if (draggingThought_ || (canvasHovered && overBubble)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        if (!draggingThought_) ImGui::SetTooltip("Drag to move the thought bubble");
    }
    cornerPreviewRequest_.emplace(CornerPreviewRequest{desktopDraft_, layout.size, layout.headroom});

    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 base = cornerPreviewLight_ ? IM_COL32(213, 216, 221, 255) : IM_COL32(34, 37, 43, 255);
    const ImU32 tile = cornerPreviewLight_ ? IM_COL32(190, 195, 202, 255) : IM_COL32(47, 51, 59, 255);
    draw->PushClipRect(start, end, true);
    draw->AddRectFilled(start, end, base);
    const float tileSize = px(24);
    int row = 0;
    for (float y = start.y; y < end.y; y += tileSize, ++row) {
        for (float x = start.x + (row % 2) * tileSize; x < end.x; x += tileSize * 2.0f) {
            draw->AddRectFilled({x, y}, {x + tileSize, y + tileSize}, tile);
        }
    }
    if (cornerPreviewError_.empty()) {
        const float bubble = layout.size * scale;
        // The texture uses the same premultiplied BGRA pixels as the Windows layered window.
        draw->AddCallback([](const ImDrawList*, const ImDrawCmd*) {
            glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        }, nullptr);
        draw->AddImage(static_cast<ImTextureID>(cornerPreviewTexture_), {left, top}, {left + bubble, top + spriteHeight * scale},
                       {0, 1}, {1, 0});
        draw->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
        if (bounds && (draggingThought_ || (canvasHovered && overBubble))) {
            draw->AddRect({left + bounds->left * scale - slop, top + bounds->top * scale - slop},
                          {left + (bounds->left + bounds->width) * scale + slop,
                           top + (bounds->top + bounds->height) * scale + slop},
                          ImGui::GetColorU32(ImGuiCol_DragDropTarget), px(4), 0, px(1.5f));
        }
    }
    draw->PopClipRect();
    draw->AddRect(start, end, ImGui::GetColorU32(ImGuiCol_Border));
    if (!cornerPreviewError_.empty()) ImGui::TextWrapped("%s", cornerPreviewError_.c_str());
}

void TuningPanel::drawDesktopSettings(const VoiceControls* voice) {
    if (menu::button("Desktop settings")) {
        desktopDraft_ = desktopPresentation_;
        desktopSettingsError_.clear();
        ImGui::OpenPopup("Desktop settings");
    }

    const auto screen = ImGui::GetIO().DisplaySize;
    const bool wide = screen.x >= px(700);
    const float maxWidth = px(desktopDraft_.cornerPeek ? (wide ? 890.0f : 580.0f) : 450.0f);
    const float width = std::max(px(100), std::min(screen.x - px(24), maxWidth));
    const float height = std::max(px(100), std::min(screen.y - px(24), px(desktopDraft_.cornerPeek ? 680.0f : 210.0f)));
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({width, height});
    if (!ImGui::BeginPopupModal("Desktop settings", nullptr,
                                ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings))
        return;
    menu::titleBar("Desktop settings");
    const auto character = std::ranges::find(characters_, activeCharacter_, &CharacterEntry::id);
    if (character != characters_.end()) ImGui::TextWrapped("Saves to %s", character->name.c_str());
    else ImGui::TextUnformatted("Default desktop settings");
    constexpr const char* modes[] = {"Always visible", "Corner Peek"};
    int mode = desktopDraft_.cornerPeek ? 1 : 0;
    if (menu::combo("Mode", &mode, modes, IM_ARRAYSIZE(modes))) desktopDraft_.cornerPeek = mode == 1;
    if (desktopDraft_.cornerPeek) {
        const auto drawOptions = [&] {
            constexpr const char* corners[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
            menu::combo("Screen corner", &desktopDraft_.corner, corners, IM_ARRAYSIZE(corners));
            constexpr const char* activationModes[] = {"Toggle shortcut", "Hold shortcut", "Hold and hover"};
            constexpr PeekActivation activations[] = {
                PeekActivation::ToggleShortcut, PeekActivation::HoldShortcut, PeekActivation::HoldAndHover
            };
            const auto selected = std::ranges::find(activations, desktopDraft_.activation);
            int activation = static_cast<int>(selected - std::begin(activations));
            if (menu::combo("Activation", &activation, activationModes, IM_ARRAYSIZE(activationModes)))
                desktopDraft_.activation = activations[activation];
            const std::array conflicts{desktopDraft_.openStudio,
                                       voice ? effectiveVoiceShortcut(voice->talkShortcut, true) : Shortcut{},
                                       voice ? effectiveVoiceShortcut(voice->muteShortcut, true) : Shortcut{}};
            drawShortcutEditor("Corner Peek shortcut", desktopDraft_.peek, conflicts);
            const auto shortcut = shortcutName(desktopDraft_.peek);
            switch (desktopDraft_.activation) {
            case PeekActivation::HoldAndHover:
                ImGui::TextWrapped("In Live, hold %s and move the pointer into the chosen corner.", shortcut.c_str());
                break;
            case PeekActivation::HoldShortcut:
                ImGui::TextWrapped("In Live, hold %s to show the portrait. Release to hide it.", shortcut.c_str());
                break;
            case PeekActivation::ToggleShortcut:
                ImGui::TextWrapped("In Live, press %s to show or hide the portrait.", shortcut.c_str());
                break;
            }
            menu::checkbox("Listen while Corner Peek is open", &desktopDraft_.listenWithPeek);
            hint("Opening the portrait starts recording. Closing it sends what you said. Microphone mute still applies.");
            auto& thought = desktopDraft_.thoughtBubble;
            menu::checkbox("Show thought bubble", &thought.enabled);
            hint("Shows short progress messages while she thinks or prepares to speak.");
            const bool showThoughtStyle = thought.enabled && menu::button("Edit thought bubble style");
            constexpr auto clamp = ImGuiSliderFlags_AlwaysClamp;
            menu::sliderInt("Overlay size", &desktopDraft_.size, 260, 640, "%d px", clamp);
            menu::heading("Portrait");
            menu::sliderFloat("Zoom and crop", &desktopDraft_.portraitZoom, 0.60f, 1.65f, "%.2fx", clamp);
            menu::sliderFloat("Portrait height", &desktopDraft_.portraitHeight, -0.32f, 0.32f, "%+.2f", clamp);
            hint("Moves the character up or down inside the overlay.");
            menu::sliderFloat("Bottom fade", &desktopDraft_.portraitBottomFade, 0.0f, 0.50f, "%.2f", clamp);
            menu::heading("Gradient");
            menu::sliderFloat("Gradient size", &desktopDraft_.gradientSize, 0.25f, 1.65f, "%.2fx", clamp);
            menu::colorEdit("Gradient center", desktopDraft_.centerColor.data());
            menu::colorEdit("Gradient edge", desktopDraft_.edgeColor.data());
            menu::sliderFloat("Background opacity", &desktopDraft_.opacity, 0.0f, 1.0f, "%.2f", clamp);
            menu::sliderFloat("Gradient softness", &desktopDraft_.feather, 0.2f, 1.0f, "%.2f", clamp);
            menu::sliderFloat("Edge falloff", &desktopDraft_.gradientAlphaFalloff, 0.25f, 4.0f, "%.2f", clamp);
            hint("Shapes how the fading rim spreads: below one reaches further inward, above one hugs the edge.");
            menu::sliderFloat("Color falloff", &desktopDraft_.gradientColorFalloff, 0.25f, 4.0f, "%.2f", clamp);
            hint("Shapes the blend from center to edge: below one reaches the edge color sooner, above one keeps the center color longer.");
            if (thought.enabled) {
                menu::heading("Thought bubble style");
                if (showThoughtStyle) ImGui::SetScrollHereY(0.0f);
                constexpr const char* appearances[] = {"Microphone overlay", "Custom"};
                int appearance = thought.microphoneStyle ? 0 : 1;
                if (menu::combo("Appearance", &appearance, appearances, IM_ARRAYSIZE(appearances)))
                    thought.microphoneStyle = appearance == 0;
                constexpr const char* typefaces[] = {"Segoe UI", "Georgia", "Consolas", "Inter (Hex)"};
                static_assert(ThoughtBubbleSettings::interTypeface == IM_ARRAYSIZE(typefaces) - 1);
                menu::combo("Typeface", &thought.typeface, typefaces, IM_ARRAYSIZE(typefaces));
                menu::sliderInt("Bubble width", &thought.widthPercent, 45, 100, "%d%%", clamp);
                menu::sliderInt("Text size", &thought.textSize, 12, 32, "%d px", clamp);
                menu::sliderInt("Padding", &thought.padding, 4, 24, "%d px", clamp);
                if (!thought.microphoneStyle)
                    menu::sliderInt("Corner rounding", &thought.rounding, 0, 40, "%d px", clamp);
                menu::sliderInt("Space above portrait", &thought.gap, 0, 45, "%d px", clamp);
                bool moved = menu::sliderInt("Horizontal offset", &thought.offsetX, -ThoughtBubbleSettings::maxOffsetX,
                                             ThoughtBubbleSettings::maxOffsetX, "%+d px", clamp);
                moved |= menu::sliderInt("Vertical offset", &thought.offsetY, -ThoughtBubbleSettings::maxLower,
                                         ThoughtBubbleSettings::maxRaise, "%+d px", clamp);
                hint("Drag the bubble in the preview to place it. Raising it adds room above the portrait. "
                     "Lowering it places it over her.");
                ImGui::BeginDisabled(thought.offsetX == 0 && thought.offsetY == 0);
                if (menu::button("Reset position")) thought.offsetX = thought.offsetY = 0;
                ImGui::EndDisabled();
                if (moved)
                    DesktopOverlay::clampThoughtOffset(thought, DesktopOverlay::previewLayout(window_, desktopDraft_).size);
                menu::checkbox(thought.microphoneStyle ? "Show activity dots" : "Show thought dots", &thought.tail);
                menu::sliderFloat("Bubble opacity", &thought.opacity, 0.15f, 1.0f, "%.2f", clamp);
                hint("Changes the background and border opacity.");
                menu::colorEdit("Bubble text", thought.text.data());
                if (!thought.microphoneStyle) {
                    menu::colorEdit("Bubble background", thought.background.data());
                    menu::sliderInt("Border width", &thought.borderWidth, 0, 5, "%d px", clamp);
                    if (thought.borderWidth) menu::colorEdit("Bubble border", thought.border.data());
                }
            }
        };
        // On narrow windows the controls scroll below a fixed preview.
        if (!wide) drawCornerPreview(std::clamp(ImGui::GetContentRegionAvail().y * 0.36f, px(48), px(185)));
        const float bodyHeight = std::max(px(24), ImGui::GetContentRegionAvail().y - px(55));
        if (ImGui::BeginChild("Corner options", {wide ? std::min(px(325), width * 0.40f) : 0.0f, bodyHeight}))
            drawOptions();
        ImGui::EndChild();
        if (wide) {
            ImGui::SameLine(0.0f, px(16));
            if (ImGui::BeginChild("Corner preview", {0.0f, bodyHeight}))
                drawCornerPreview(std::max(px(30), bodyHeight - px(95)));
            ImGui::EndChild();
        }
    }
    if (!desktopSettingsError_.empty()) ImGui::TextWrapped("%s", desktopSettingsError_.c_str());
    const bool start = menu::button("Save and go live");
    ImGui::SameLine();
    const bool save = menu::button("Save");
    ImGui::SameLine();
    if (menu::button("Cancel")) ImGui::CloseCurrentPopup();
    if (start || save) saveDesktopDraft(start, true);
    ImGui::EndPopup();
}

void TuningPanel::saveDesktopDraft(bool startLive, bool saveCornerSettings) {
    try {
        auto defaults = desktopDraft_;
        const CornerPeekSettings& corner = desktopDraft_;
        if (!characterCornerPeekFile_.empty()) {
            static_cast<CornerPeekSettings&>(defaults) = desktopDefaults_;
            // Global across presets: the shortcut, its activation mode, and listening while open.
            defaults.peek = desktopDraft_.peek;
            defaults.activation = desktopDraft_.activation;
            defaults.listenWithPeek = desktopDraft_.listenWithPeek;
        }
        if (defaults != desktopDefaults_) {
            defaults.save(desktopSettingsFile_);
            desktopDefaults_ = defaults;
            desktopPresentation_.studio = defaults.studio;
            desktopPresentation_.openStudio = defaults.openStudio;
        }
        if (!characterCornerPeekFile_.empty() &&
            (saveCornerSettings || corner != static_cast<const CornerPeekSettings&>(desktopPresentation_))) {
            corner.save(characterCornerPeekFile_);
        }
        desktopPresentation_ = desktopDraft_;
        liveRequested_ = startLive;
        ImGui::CloseCurrentPopup();
    } catch (const std::exception& error) {
        desktopSettingsError_ = error.what();
    }
}

void TuningPanel::drawShortcutSettings(VoiceControls* voice) {
    if (menu::button("Shortcuts")) {
        desktopDraft_ = desktopPresentation_;
        desktopSettingsError_.clear();
        ImGui::OpenPopup("Shortcuts");
    }

    const auto screen = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({std::min(screen.x - px(24), px(440)), std::min(screen.y - px(24), px(630))},
                             ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Shortcuts", nullptr, ImGuiWindowFlags_NoTitleBar)) return;
    menu::titleBar("Shortcuts");
    if (ImGui::BeginChild("Shortcut list", {0.0f, -px(72)})) {
        if (voice) ImGui::TextWrapped("Push-to-talk and mute shortcuts are under Microphone and Voice.");
        menu::heading("Desktop");
        const auto talkLive = voice ? effectiveVoiceShortcut(voice->talkShortcut, true) : Shortcut{};
        const auto muteLive = voice ? effectiveVoiceShortcut(voice->muteShortcut, true) : Shortcut{};
        const std::array peekConflicts{desktopDraft_.openStudio, talkLive, muteLive};
        drawShortcutEditor("Corner Peek shortcut", desktopDraft_.peek, peekConflicts);
        const std::array openConflicts{desktopDraft_.peek, talkLive, muteLive};
        drawShortcutEditor("Return to Studio", desktopDraft_.openStudio, openConflicts);
        menu::heading("Studio");
        for (std::size_t i = 0; i < studioActions.size(); ++i) {
            auto conflicts = desktopDraft_.studio;
            conflicts[i] = {};
            std::vector<Shortcut> allConflicts(conflicts.begin(), conflicts.end());
            if (voice) {
                allConflicts.push_back(effectiveVoiceShortcut(voice->talkShortcut, false));
                allConflicts.push_back(effectiveVoiceShortcut(voice->muteShortcut, false));
            }
            drawShortcutEditor(studioActions[i], desktopDraft_.studio[i], allConflicts);
        }
    }
    ImGui::EndChild();
    if (!desktopSettingsError_.empty()) ImGui::TextWrapped("%s", desktopSettingsError_.c_str());
    if (menu::button("Save")) saveDesktopDraft(false, false);
    ImGui::SameLine();
    if (menu::button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
#endif

void TuningPanel::draw(RenderSettings& settings, RenderView& view, Renderer& renderer, const Avatar& avatar,
                       std::size_t clip, VoiceControls* voice, const std::string& modelName, AnimationRoles* roles) {
    if (!visible_ || viewport_.width <= 0 || viewport_.height <= 0) {
        if (ImGui::DockBuilderGetNode(studioDockspace))
            ImGui::DockSpace(studioDockspace, {}, studioDockFlags | ImGuiDockNodeFlags_KeepAliveOnly);
        return;
    }
    enum Section { Companion, Voice, Microphone, Animation, Rendering, Diagnostics };
    if (selectedSection_ < 0 || (!voice && (selectedSection_ == Voice || selectedSection_ == Microphone))) {
        selectedSection_ = activeSection_ = voice ? Companion : Rendering;
    }

    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({ImGui::GetIO().DisplaySize.x, 0});
    constexpr auto toolbarFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoNavFocus;
    bool resetLayout = false;
    float toolbarBottom = px(50);
    if (ImGui::Begin("##StudioToolbar", nullptr, toolbarFlags)) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("WaifuAI Studio");
        sameLineIfFits(menu::buttonWidth("Frame model"), px(20));
        if (menu::button("Frame model")) frameRequested_ = true;
        hint(shortcutName(desktopPresentation_.studio[static_cast<std::size_t>(StudioAction::Frame)]).c_str());
#ifdef _WIN32
        sameLineIfFits(menu::buttonWidth("Go Live"));
        if (menu::button("Go Live")) liveRequested_ = true;
        hint((shortcutName(desktopPresentation_.openStudio) + " returns to Studio.").c_str());
        sameLineIfFits(menu::buttonWidth("Desktop settings"));
        drawDesktopSettings(voice);
        sameLineIfFits(menu::buttonWidth("Shortcuts"));
        drawShortcutSettings(voice);
#endif
        sameLineIfFits(menu::buttonWidth("Reset layout"));
        resetLayout = menu::button("Reset layout");
        if (voice) {
            const auto status = "Voice: " + voice->status();
            sameLineIfFits(ImGui::CalcTextSize(status.c_str()).x, px(16));
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", status.c_str());
            ImGui::PopStyleColor();
        }
        toolbarBottom = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y +
                        ImGui::GetStyle().WindowPadding.y;
    }
    ImGui::End();
    drawDockspace(toolbarBottom, resetLayout);

    if (ImGui::Begin(studioNavigation, nullptr, ImGuiWindowFlags_NoCollapse)) {
        if (ImGui::BeginChild("Navigation", {0, 0})) {
            menu::heading("Scene");
            ImGui::TextWrapped("%s", modelName.c_str());
            drawCharacters();
            ImGui::Spacing();
            const auto select = [&](const char* label, Section section) {
                if (menu::section(label, selectedSection_ == section, ImGui::GetContentRegionAvail().x))
                    selectedSection_ = section;
            };
            menu::heading("Studio");
            select("Rendering", Rendering);
            select("Animation", Animation);
            select("Diagnostics", Diagnostics);
            ImGui::Spacing();
            menu::heading("Companion");
            select("Personality", Companion);
            if (voice) {
                select("Voice", Voice);
                select("Microphone", Microphone);
            }
            if (!status_.empty()) {
                ImGui::Spacing();
                ImGui::TextWrapped("%s", status_.c_str());
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();

    sectionOpacity_ = menu::fade(sectionOpacity_, activeSection_ == selectedSection_ ? 1.0f : 0.0f, 6.0f);
    if (sectionOpacity_ <= 0.0f) activeSection_ = selectedSection_;
    bool changed = false;
    if (ImGui::Begin(studioInspector, nullptr, ImGuiWindowFlags_NoCollapse)) {
        constexpr const char* titles[]{"Personality", "Voice", "Microphone", "Animation", "Rendering", "Diagnostics"};
        menu::heading(titles[activeSection_]);
        if (!renderer.shaderError().empty() && activeSection_ != Diagnostics) {
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.35f, 1.0f), "Shader reload failed");
            hint("Open Diagnostics for the shader error.");
        }
        ImGui::PushID(activeSection_);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, sectionOpacity_);
        const auto contentFlags = activeSection_ != selectedSection_ ? ImGuiWindowFlags_NoInputs : 0;
        if (ImGui::BeginChild("Settings", {0, 0}, ImGuiChildFlags_AlwaysUseWindowPadding, contentFlags)) {
            if (activeSection_ == Companion) {
                if (!systemPromptFile_.empty()) drawSystemPromptEditor();
                else ImGui::TextWrapped("Save this model as a character to edit its personality.");
            }
            if (voice && activeSection_ == Companion) {
                menu::heading("Companion capabilities");
                changed |= menu::checkbox("Emotions", &voice->emotions);
                hint("Her voice carries emotion, and her face shows it while she talks.");
                changed |= menu::checkbox("Let her change animations", &voice->animationControl);
                hint("She can sit, sleep, react and so on by picking her own body animation.");
                if (bool gestures = voice->speechGestures; menu::checkbox("Gestures mid-speech", &gestures)) {
                    try {
                        voice->setSpeechGestures(gestures);
                    } catch (const std::exception& error) {
                        status_ = error.what();
                    }
                }
                hint("Needs Emotions and Let her change animations. A surprised or shy tag in her reply plays "
                     "a matching gesture when her voice reaches that phrase.");
                if (bool holding = voice->holdGestures; menu::checkbox("Hold gestures until she finishes talking", &holding)) {
                    try {
                        voice->setHoldGestures(holding);
                    } catch (const std::exception& error) {
                        status_ = error.what();
                    }
                }
                hint("A gesture she picks while speaking loops until she stops talking or picks another, "
                     "then she returns to idle. Off: gestures play once and she goes back to idle.");
                if (bool ducking = voice->duckApps; menu::checkbox("Lower other apps while she speaks", &ducking)) {
                    try {
                        voice->setDuckApps(ducking);
                    } catch (const std::exception& error) {
                        status_ = error.what();
                    }
                }
                hint("Other apps get quieter while she gives her answer, then return to their own volume.");
                if (voice->duckApps) {
                    int amount = voice->duckAmount;
                    if (menu::sliderInt("Lower by", &amount, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp) &&
                        amount != voice->duckAmount) {
                        try {
                            voice->setDuckAmount(amount);
                        } catch (const std::exception& error) {
                            status_ = error.what();
                        }
                    }
                    hint("100% mutes other apps while she talks; lower values leave them partly audible.");
                }
                changed |= menu::checkbox("Let her see my screen", &voice->screenAccess);
                hint("When you ask, she can check where your cursor is and look at your screen or one window. "
                     "Screenshots are sent to DeepSeek to be described, and are not kept.");
                changed |= menu::checkbox("Let her read my clipboard", &voice->clipboardAccess);
                hint("When you ask, she can read what you copied: text, an image, or files from Explorer. "
                     "Copied images are sent to DeepSeek to be described, and are not kept.");
                if (!voice->desktopPermissionFile.empty()) {
                    menu::heading("Desktop actions");
                    constexpr const char* permissionModes[]{"Ask each time", "Approve automatically"};
                    int mode = voice->desktopPermissions;
                    if (menu::combo("Permissions", &mode, permissionModes, IM_ARRAYSIZE(permissionModes))) {
                        try {
                            voice->setDesktopPermissions(mode);
                        } catch (const std::exception& error) {
                            status_ = error.what();
                        }
                    }
                    hint("Whether she asks before editing files, running commands or starting coding agents. "
                         "Remembered for future sessions.");
                    if (bool fullAccess = voice->fullDiskAccess;
                        menu::checkbox("Let her use my whole computer", &fullAccess)) {
                        try {
                            voice->setFullDiskAccess(fullAccess);
                        } catch (const std::exception& error) {
                            status_ = error.what();
                        }
                    }
                    hint("Her file tools can open, read and edit files anywhere on this computer, not just the "
                         "workspace. Coding agents stay in the workspace. Approvals follow Permissions above. "
                         "Takes effect immediately and is remembered.");
                }
            }
            if (voice && activeSection_ == Voice) {
                menu::heading("Fish Audio");
                changed |= menu::combo("TTS model", &voice->fishModel, fishModels, IM_ARRAYSIZE(fishModels));
                hint("Paid models use Fish Audio Developer API credits. S2.1 Pro (Free) costs nothing.");
                changed |= menu::combo("Voice quality", &voice->fishQuality, fishQualities, IM_ARRAYSIZE(fishQualities));
                hint("High prioritizes synthesis quality. Balanced and Fast reduce latency.");
                changed |= menu::inputDouble("Speech speed", &voice->fishSpeed, 0.05, 0.1, "%.2f");
                hint("Normal speed is 1.0. Fish Audio accepts 0.5 to 2.0.");
                menu::textField("Voice ID", "32-character Fish Audio voice ID", voice->fishVoiceDraft.data(),
                                         voice->fishVoiceDraft.size(), ImGuiInputTextFlags_CharsHexadecimal);
                const std::string_view draft(voice->fishVoiceDraft.data());
                ImGui::BeginDisabled(!validFishVoice(draft) || draft == voice->fishVoiceReference);
                if (menu::button("Apply voice ID")) {
                    voice->fishVoiceReference = draft;
                    changed = true;
                }
                ImGui::EndDisabled();
                sameLineIfFits(menu::buttonWidth("Use Cissia's voice"));
                if (menu::button("Use Cissia's voice")) {
                    voice->fishVoiceReference = cissiaFishVoice;
                    voice->fishVoiceDraft.fill('\0');
                    std::ranges::copy(std::string_view(cissiaFishVoice), voice->fishVoiceDraft.begin());
                    changed = true;
                }
                menu::heading("Playback");
                changed |= menu::sliderInt("Volume", &voice->volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
                changed |= menu::checkbox("Mute voice", &voice->muteVoice);
                changed |= drawVoiceShortcut("Mute voice shortcut", *voice, false);
                changed |= menu::sliderInt("Reply delay", &voice->replyDelayMs, 0, 3000, "%d ms",
                                            ImGuiSliderFlags_AlwaysClamp);
                hint("With full buffering, wait this long after audio is ready. Otherwise, prebuffer this much audio.");
                changed |= menu::checkbox("Buffer full reply", &voice->bufferReply);
                hint("Wait for all audio before speaking to prevent gaps between network chunks.");
            }
            if (voice && activeSection_ == Microphone) {
                menu::heading("Input");
                const auto selected = std::find_if(voice->microphones.begin(), voice->microphones.end(),
                    [&](const auto& entry) { return entry.first == voice->microphone; });
                if (menu::beginCombo("Microphone", selected != voice->microphones.end() ? selected->second.c_str() : "Windows default")) {
                    for (const auto& [index, name] : voice->microphones) {
                        ImGui::PushID(index);
                        if (menu::selectable(name.c_str(), index == voice->microphone)) {
                            voice->microphone = index;
                            changed = true;
                        }
                        ImGui::PopID();
                    }
                    menu::endCombo();
                }
                changed |= menu::checkbox("Mute microphone", &voice->muteMicrophone);
#ifdef _WIN32
                changed |= menu::checkbox("Show microphone overlay", &voice->microphoneOverlay);
                hint("A small level meter on the desktop while she listens.");
#endif
                menu::heading("Talking");
                constexpr const char* talkModes[]{"Always listening", "Hold to talk", "Toggle to talk"};
                changed |= menu::combo("Mic mode", &voice->talkMode, talkModes, IM_ARRAYSIZE(talkModes));
                hint("Hold or toggle to talk also lets you interrupt her mid-sentence.");
                changed |= drawVoiceShortcut("Push-to-talk shortcut", *voice, true);
            }
            if (activeSection_ == Animation) {
                if (voice) {
                    menu::heading("While she talks");
                    menu::checkbox("Animate voice replies", &voice->animateReplies);
                    hint("Switch to a thinking pose while she prepares an answer, then back.");
                    ImGui::BeginDisabled(!voice->animateReplies);
                    changed |= menu::checkbox("Wait for loop end", &voice->waitForLoopEnd);
                    hint("Finish the current animation loop before blending to thinking or idle.");
                    constexpr const char* transitionPresets[]{"Smooth", "Softer"};
                    changed |= menu::combo("Reply transition", &voice->replyTransitionPreset,
                                            transitionPresets, IM_ARRAYSIZE(transitionPresets));
                    changed |= menu::sliderInt("Transition motion", &voice->transitionMotion, 0, 100, "%d%%",
                                                ImGuiSliderFlags_AlwaysClamp);
                    hint("Small head and upper-body corrections during the blend.");
                    ImGui::EndDisabled();
                }
                menu::checkbox("Show playback bar", &playbackVisible_);
                hint("The animation picker and timeline at the bottom of the window.");
                if (roles && avatar.clipCount()) {
                    menu::heading("Animation roles");
                    const auto chooseClip = [&](const char* label, std::optional<std::size_t>& role) {
                        if (!menu::beginCombo(label, role ? avatar.clipName(*role).data() : "None")) return;
                        if (menu::selectable("None", !role)) role.reset();
                        for (std::size_t i = 0; i < avatar.clipCount(); ++i) {
                            const auto name = avatar.clipName(i);
                            if (name.find("_Facial_") != std::string_view::npos) continue;
                            ImGui::PushID(static_cast<int>(i));
                            if (menu::selectable(name.data(), role == i)) role = i;
                            if (role == i) ImGui::SetItemDefaultFocus();
                            ImGui::PopID();
                        }
                        menu::endCombo();
                    };
                    chooseClip("Idle clip", roles->idle);
                    chooseClip("Thinking clip", roles->thinking);
                }
                if (avatar.hasHairMotion(clip)) {
                    sliders(settings, [](std::string_view title) { return title == "Hair motion"; }, false);
                }
            }
            if (activeSection_ == Rendering) {
                if (menu::button("Save")) {
                    try {
                        if (activeCharacter_.empty()) {
                            saveRenderSettings(settingsFile_, settings);
                            status_ = "Saved rendering settings";
                        } else {
                            characterRequest_ = CharacterRequest{CharacterAction::Save, activeCharacter_, {}, {}};
                        }
                    } catch (const std::exception& error) {
                        status_ = error.what();
                    }
                }
                hint("Save the rendering settings to disk.");
                sameLineIfFits(menu::buttonWidth("Reload"));
                if (menu::button("Reload")) {
                    if (activeCharacter_.empty()) reload(settings);
                    else characterRenderReload_ = true;
                }
                hint("Discard unsaved rendering changes.");
                const float resetWidth = menu::buttonWidth("Reset defaults");
                const float rightEdge = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
                if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + resetWidth <= rightEdge)
                    ImGui::SameLine();
                if (menu::button("Reset defaults")) {
                    settings = RenderSettings{};
                    view = RenderView::Final;
                    status_ = "Restored defaults";
                }
                if (!presetDirectory_.empty() && menu::beginCombo("Preset", "Select a preset")) {
                    const auto apply = [&](const char* label, const char* file) {
                        if (!menu::selectable(label)) return;
                        try {
                            auto preset = loadRenderSettings(presetDirectory_ / file);
                            preset.vsync = settings.vsync;
                            settings = preset;
                            view = RenderView::Final;
                            status_ = std::string("Applied ") + label;
                        } catch (const std::exception& error) {
                            status_ = error.what();
                        }
                    };
                    apply("Cissia Web Toon (01:58:26)", "cissia-render.cfg");
                    apply("Cissia Studio Toon (02:10:36)", "cissia-studio-render.cfg");
                    menu::endCombo();
                }
                constexpr const char* views[]{"Final", "Ambient occlusion", "View normals", "Scene depth", "Shadow depth"};
                int current = static_cast<int>(view);
                if (menu::combo("Preview", &current, views, IM_ARRAYSIZE(views))) view = static_cast<RenderView>(current);
                hint("Show an intermediate render pass instead of the final image.");
                ImGui::Spacing();
                sliders(settings, [](std::string_view title) { return title != "Hair motion"; }, true);
            }
            if (activeSection_ == Diagnostics) {
                menu::heading("Performance");
                menu::checkbox("Performance overlay", &performanceOverlayVisible_);
                menu::checkbox("VSync", &settings.vsync);
                drawFrameRate();
                drawGpuMemory();
                if (!gpuRenderer_.empty()) ImGui::TextWrapped("GPU: %s", gpuRenderer_.c_str());
                const auto scale = ImGui::GetIO().DisplayFramebufferScale;
                ImGui::Text("Viewport %d x %d", static_cast<int>(viewport_.width * scale.x),
                            static_cast<int>(viewport_.height * scale.y));
                ImGui::Text("%zu triangles", avatar.triangleCount());
                ImGui::Text("MSAA %d / %d requested", renderer.actualSamples(), settings.aa.msaa);
                ImGui::Text("Shadow map %d px", renderer.actualShadowResolution());
                menu::heading("Shaders");
                if (menu::button("Reload shaders")) renderer.updateShaders(true);
                ImGui::TextUnformatted(renderer.shaderStatus().c_str());
                const auto shaderPath = renderer.shaderDirectory().u8string();
                ImGui::TextWrapped("%s", reinterpret_cast<const char*>(shaderPath.c_str()));
                if (!renderer.shaderError().empty()) ImGui::TextWrapped("%s", renderer.shaderError().c_str());
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopID();
        if (voice && changed) {
            try {
                voice->save();
            } catch (const std::exception& error) {
                status_ = error.what();
            }
        }
    }
    ImGui::End();
}

void TuningPanel::setCharacters(std::vector<CharacterEntry> entries, std::string active) {
    characters_ = std::move(entries);
    activeCharacter_ = std::move(active);
}

void TuningPanel::drawCharacters() {
    const auto active = std::ranges::find(characters_, activeCharacter_, &CharacterEntry::id);
    const char* preview = active == characters_.end() ? "Unsaved" : active->name.c_str();
    if (menu::beginCombo("Character", preview)) {
        if (characters_.empty()) ImGui::TextUnformatted("Save a character to switch to it here.");
        for (const auto& entry : characters_) {
            ImGui::PushID(entry.id.c_str());
            const bool selected = entry.id == activeCharacter_;
            if (menu::selectable(entry.name.c_str(), selected) && !selected)
                characterRequest_ = CharacterRequest{CharacterAction::Open, entry.id, {}, {}};
            if (selected) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        menu::endCombo();
    }
    if (active != characters_.end() && menu::button("Save character"))
        characterRequest_ = CharacterRequest{CharacterAction::Save, active->id, {}, {}};
    if (menu::button("Save as...")) {
        characterNameDraft_.fill('\0');
        characterPromptDraft_.fill('\0');
        characterCreateError_.clear();
        ImGui::OpenPopup("Save as character");
    }

    const auto screen = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({std::min(screen.x - px(24), px(540)), 0.0f}, ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Save as character", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) return;
    if (std::exchange(characterCreated_, false)) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    menu::titleBar("Save as character");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    menu::textField("Name", "Character name", characterNameDraft_.data(), characterNameDraft_.size(), 0);
    ImGui::TextUnformatted("Personality prompt");
    menu::textEditor("##CharacterPersonality", characterPromptDraft_.data(), characterPromptDraft_.size(),
                     {ImGui::GetContentRegionAvail().x, std::clamp(screen.y - px(225), px(74), px(230))},
                     ImGuiInputTextFlags_WordWrap);
    if (!characterCreateError_.empty()) ImGui::TextWrapped("%s", characterCreateError_.c_str());
    if (menu::button("Save")) {
        characterRequest_ = CharacterRequest{CharacterAction::Create, {}, characterNameDraft_.data(),
                                             characterPromptDraft_.data()};
    }
    ImGui::SameLine();
    if (menu::button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void TuningPanel::loadSystemPromptDraft() {
    systemPromptLoaded_ = false;
    systemPromptError_.clear();
    try {
        systemPromptOriginal_ = readPersonality(systemPromptFile_);
        std::string_view text;
        if (systemPromptOriginal_) text = *systemPromptOriginal_;
        systemPromptDraft_.fill('\0');
        if (text.find('\0') != std::string_view::npos) {
            systemPromptError_ = "The current file contains invalid text. Enter a replacement prompt.";
        } else {
            std::copy(text.begin(), text.end(), systemPromptDraft_.begin());
        }
        systemPromptLoaded_ = true;
    } catch (const std::exception& error) {
        systemPromptError_ = error.what();
    }
}

void TuningPanel::saveSystemPromptDraft() {
    const std::string_view text(systemPromptDraft_.data());
    if (readPersonality(systemPromptFile_) != systemPromptOriginal_) {
        throw std::runtime_error("The prompt changed on disk. Reload it before saving.");
    }
    writePersonality(systemPromptFile_, text);
}

void TuningPanel::drawSystemPromptEditor() {
    if (menu::button("Edit personality prompt")) {
        loadSystemPromptDraft();
        ImGui::OpenPopup("Personality prompt");
    }
    const auto available = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(std::max(1.0f, available.x - px(24)),
                                                           std::max(1.0f, available.y - px(24))));
    if (!ImGui::BeginPopupModal("Personality prompt", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) return;
    menu::titleBar("Personality prompt");
    const auto path = systemPromptFile_.u8string();
    ImGui::TextWrapped("%s", reinterpret_cast<const char*>(path.c_str()));
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const auto width = std::clamp(available.x - px(72), px(160), px(680));
    const auto height = std::clamp(available.y - px(170), px(84), px(300));
    menu::textEditor("##SystemPrompt", systemPromptDraft_.data(), systemPromptDraft_.size(),
                              ImVec2(width, height), ImGuiInputTextFlags_AllowTabInput | ImGuiInputTextFlags_WordWrap);
    if (!systemPromptError_.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextUnformatted(systemPromptError_.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::BeginDisabled(!systemPromptLoaded_);
    if (menu::button("Save prompt")) {
        try {
            saveSystemPromptDraft();
            status_ = "Personality saved. It takes effect on the next chat turn.";
            ImGui::CloseCurrentPopup();
        } catch (const std::exception& error) {
            systemPromptError_ = error.what();
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (menu::button("Reload from disk")) loadSystemPromptDraft();
    ImGui::SameLine();
    if (menu::button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void TuningPanel::updateVoiceHotkeys(GLFWwindow* window, VoiceControls& voice, bool live,
                                    std::optional<bool> cornerListening) {
    try {
        voice.updateHotkeys(window, !live && shortcutInputBlocked(), live, cornerListening);
    } catch (const std::exception& error) {
        status_ = error.what();
    }
}

void TuningPanel::drawPerformanceOverlay() {
    if (!performanceOverlayVisible_ || viewport_.width <= 0 || viewport_.height <= 0) return;
    ImGui::SetNextWindowPos({viewport_.x + px(12), viewport_.y + px(12)},
                            ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.88f);
    constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                           ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                           ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoInputs |
                           ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin("##PerformanceOverlay", nullptr, flags)) {
        drawFrameRate();
        drawGpuMemory();
    }
    ImGui::End();
}

bool TuningPanel::drawPlayback(const Avatar& avatar, std::size_t& clip, float& time, bool& paused, bool& looping) {
    if (!timelineVisible_) return false;

    bool seeked = false;
    if (ImGui::Begin(studioTimeline, nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollWithMouse)) {
        if (menu::button(paused ? "Play###PlayPause" : "Pause###PlayPause", {px(62), 0})) paused = !paused;
        sameLineIfFits(menu::buttonWidth("Stop"));
        if (menu::button("Stop")) {
            time = 0.0f;
            paused = true;
            seeked = true;
        }
        sameLineIfFits(ImGui::CalcTextSize("Loop").x + px(25));
        menu::checkbox("Loop", &looping, true);
        const float clipWidth = std::clamp(ImGui::GetWindowWidth() * 0.35f, px(170), px(420));
        sameLineIfFits(clipWidth, px(20));
        if (menu::beginCombo("##Animation", avatar.clipName(clip).data(), clipWidth)) {
            for (std::size_t index = 0; index < avatar.clipCount(); ++index) {
                ImGui::PushID(static_cast<int>(index));
                const bool selected = index == clip;
                if (menu::selectable(avatar.clipName(index).data(), selected) && !selected) {
                    clip = index;
                    time = 0.0f;
                    seeked = true;
                }
                if (selected) ImGui::SetItemDefaultFocus();
                ImGui::PopID();
            }
            menu::endCombo();
        }

        const float duration = avatar.clipDuration(clip);
        char format[48];
        std::snprintf(format, sizeof(format), "%%.2f / %.2f s", duration);
        ImGui::BeginDisabled(duration <= 0.0f);
        const bool changed = menu::sliderFloat("##Timeline", &time, 0.0f, duration, format,
                                                ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat);
        const float wheel = ImGui::IsItemHovered() ? ImGui::GetIO().MouseWheel : 0.0f;
        if (duration > 0.0f && (changed || ImGui::IsItemActivated() || wheel != 0.0f)) {
            time = std::clamp(time + wheel / 30.0f, 0.0f, duration);
            paused = true;
            seeked = true;
        }
        ImGui::EndDisabled();
    }
    ImGui::End();
    return seeked;
}

void TuningPanel::drawGpuMemory() {
    const double now = ImGui::GetTime();
    if (now >= nextMemorySample_) {
        nextMemorySample_ = now + 1.0;
        if (gpuMemoryQuery_ == GpuMemoryQuery::Dedicated) {
            glGetIntegerv(freeVideoMemory, &freeMemoryKiB_);
        } else if (gpuMemoryQuery_ == GpuMemoryQuery::TexturePool) {
            std::array<GLint, 4> textureMemory{-1};
            glGetIntegerv(freeTextureMemory, textureMemory.data());
            freeMemoryKiB_ = textureMemory[0];
        }
    }
    constexpr double kiBPerGiB = 1024.0 * 1024.0;
    if (gpuMemoryQuery_ == GpuMemoryQuery::Dedicated && totalMemoryKiB_ > 0 &&
        freeMemoryKiB_ >= 0 && freeMemoryKiB_ <= totalMemoryKiB_) {
        ImGui::Text("GPU VRAM  %.2f / %.2f GiB", (totalMemoryKiB_ - freeMemoryKiB_) / kiBPerGiB,
                    totalMemoryKiB_ / kiBPerGiB);
    } else if (gpuMemoryQuery_ == GpuMemoryQuery::Dedicated && freeMemoryKiB_ >= 0) {
        ImGui::Text("GPU VRAM  %.2f GiB free", freeMemoryKiB_ / kiBPerGiB);
    } else if (gpuMemoryQuery_ == GpuMemoryQuery::TexturePool && freeMemoryKiB_ >= 0) {
        ImGui::Text("Texture pool  %.2f GiB free", freeMemoryKiB_ / kiBPerGiB);
    } else {
        ImGui::TextDisabled("GPU memory unavailable");
    }
}

void TuningPanel::render() {
    if (!shortcutEditorDrawn_) {
        editingShortcut_ = recordingShortcut_ = false;
        modifierCandidate_.reset();
        recordedShortcut_.reset();
    }
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

bool TuningPanel::wantsMouse() const { return ImGui::GetIO().WantCaptureMouse; }
bool TuningPanel::wantsKeyboard() const { return ImGui::GetIO().WantCaptureKeyboard; }

void TuningPanel::setSettingsFile(std::filesystem::path path, bool optional) {
    settingsFile_ = std::move(path);
    settingsOptional_ = optional;
}

void TuningPanel::setPresetDirectory(std::filesystem::path directory) {
    presetDirectory_ = std::move(directory);
}

void TuningPanel::reload(RenderSettings& settings) {
    try {
        settings = loadRenderSettings(settingsFile_, settingsOptional_);
        status_ = "Reloaded rendering settings";
    } catch (const std::exception& error) {
        status_ = error.what();
    }
}

} // namespace waifu
