#include "tuning_panel.hpp"
#include "files.hpp"

#include "avatar.hpp"
#include "ui/app.hpp"
#include "ui/capture.hpp"
#if defined(_WIN32) || defined(__APPLE__)
#include "startup_entry.hpp"
#endif
#include "render_settings.hpp"
#include "render_settings_fields.hpp"
#include "renderer.hpp"
#if defined(_WIN32) || defined(__APPLE__)
#include "desktop_overlay.hpp"
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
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
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>

namespace waifu {

// The core-only GL loader omits these optional driver query tokens.
constexpr GLenum dedicatedVideoMemory = 0x9047; // GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX
constexpr GLenum freeVideoMemory = 0x9049;      // GL_GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX
constexpr GLenum freeTextureMemory = 0x87FC;   // GL_TEXTURE_FREE_MEMORY_ATI

TuningPanel::TuningPanel(GLFWwindow* window, const std::filesystem::path& configDirectory) : window_(window) {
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
    if (!configDirectory.empty()) {
        std::error_code error;
        std::filesystem::create_directories(configDirectory, error);
        themeFile_ = configDirectory / "studio-theme.cfg";
        viewOptionsFile_ = configDirectory / "studio-view.cfg";
        studio::loadOptions(configDirectory / "studio-options.cfg");
    }
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Every layer is placed anew each frame.
#ifdef __APPLE__
    // Studio's shortcuts use Ctrl, as on Windows. ImGui would swap it with Cmd here. beforeFrame in ui/kit.cpp lets Cmd do the same.
    io.ConfigMacOSXBehaviors = false;
    ImGui::GetCurrentContext()->ConfigNavWindowingKeyNext = ImGuiMod_Ctrl | ImGuiKey_Tab;
    ImGui::GetCurrentContext()->ConfigNavWindowingKeyPrev = ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Tab;
#endif
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ui::setup();
    ui::applyTheme(ui::themePreset(0));
    loadTheme();
    loadViewOptions();
#if defined(_WIN32) || defined(__APPLE__)
    // Keeps the sign-in entry pointing at this executable, and moves one saved under the old project name.
    // Tests leave it alone.
    startWithWindows_ = startupRegistered(!configDirectory.empty() && !studio::capturing());
#endif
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

void TuningPanel::loadTheme() {
    theme_ = ui::themePreset(0);
    if (themeFile_.empty()) return;
    std::ifstream in(themeFile_);
    std::string header;
    if (!std::getline(in, header) || header != "studio-theme-1") return;
    auto readRgb = [](std::istringstream& line, std::array<float, 3>& out) {
        float r, g, b;
        if (line >> r >> g >> b && std::isfinite(r) && std::isfinite(g) && std::isfinite(b))
            out = {std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f)};
    };
    for (std::string raw; std::getline(in, raw);) {
        std::istringstream line(raw);
        std::string key;
        if (!(line >> key)) continue;
        if (key == "preset") {
            int p = 0;
            if (line >> p) theme_.preset = std::clamp(p, 0, 2);
        } else if (key == "background") readRgb(line, theme_.background);
        else if (key == "surface") readRgb(line, theme_.surface);
        else if (key == "panel") readRgb(line, theme_.panel);
        else if (key == "control") readRgb(line, theme_.control);
        else if (key == "border") readRgb(line, theme_.border);
        else if (key == "accent") readRgb(line, theme_.accent);
        else if (key == "text") readRgb(line, theme_.text);
        else if (key == "textDim") readRgb(line, theme_.textDim);
    }
    customTheme_ = theme_;
    if (theme_.preset == 0 || theme_.preset == 1) theme_ = ui::themePreset(theme_.preset);
    ui::applyTheme(theme_);
}

void TuningPanel::saveTheme() {
    if (theme_.preset == 2) customTheme_ = theme_;
    if (themeFile_.empty()) return;
    try {
        replaceFile(themeFile_, "Could not save voice controls", [&](auto& out) {
            auto writeRgb = [&](const char* name, const std::array<float, 3>& c) {
                out << name << ' ' << c[0] << ' ' << c[1] << ' ' << c[2] << '\n';
            };
            out << "studio-theme-1\n";
            out << "preset " << theme_.preset << '\n';
            writeRgb("background", customTheme_.background);
            writeRgb("surface", customTheme_.surface);
            writeRgb("panel", customTheme_.panel);
            writeRgb("control", customTheme_.control);
            writeRgb("border", customTheme_.border);
            writeRgb("accent", customTheme_.accent);
            writeRgb("text", customTheme_.text);
            writeRgb("textDim", customTheme_.textDim);
        });
    } catch (...) {
        // Theme persistence is best-effort and must not interrupt Studio UI interaction.
    }
}

void TuningPanel::loadViewOptions() {
    std::ifstream in(viewOptionsFile_);
    std::string version;
    bool overlay, prompt, timeline;
    if (in >> version >> overlay >> prompt >> timeline && version == "studio-view-1") {
        performanceOverlayVisible_ = overlay;
        promptBoxVisible_ = prompt;
        playbackVisible_ = timeline;
        if (bool vsync; in >> vsync) vsync_ = vsync;
    }
    savedViewOptions_ = {performanceOverlayVisible_, promptBoxVisible_, playbackVisible_};
}

void TuningPanel::saveViewOptions() {
    const std::array options{performanceOverlayVisible_, promptBoxVisible_, playbackVisible_};
    const bool vsync = frame_.settings->vsync;
    if (viewOptionsFile_.empty() || (options == savedViewOptions_ && vsync_ == vsync)) return;
    savedViewOptions_ = options;
    vsync_ = vsync; // Tried once per change, so a read-only folder doesn't retry every frame.
    try {
        replaceFile(viewOptionsFile_, "Could not save voice controls", [&](auto& out) {
            out << "studio-view-1 " << options[0] << ' ' << options[1] << ' ' << options[2] << ' ' << vsync << '\n';
        });
    } catch (const std::exception& error) {
        status_ = error.what();
    }
}

void TuningPanel::setVoiceDirectory(std::filesystem::path directory) {
    voiceDirectory_ = std::move(directory);
    SettingsUi::loadKeys(*this);
}

std::string TuningPanel::bindingText(Shortcut binding) {
    std::string text = shortcutName(effectiveVoiceShortcut(binding, false));
    if (binding.modifiers == legacyVoiceModifiers && binding.key != GLFW_KEY_UNKNOWN)
        text += " / " + shortcutName(effectiveVoiceShortcut(binding, true)) + " in Live";
    return text;
}

bool TuningPanel::recordShortcut(int id, const char* label, Shortcut& binding, std::span<const Shortcut> conflicts,
                                 bool optional, bool clicked) {
    if (clicked) {
        if (recordingId_ == id) {
            recordingId_ = -1;
            recordingShortcut_ = editingShortcut_ = false;
        } else {
            recordingId_ = id;
            recordingShortcut_ = editingShortcut_ = true;
            recordedShortcut_.reset();
            modifierCandidate_.reset();
        }
    }
    if (recordingId_ != id) return false;
    shortcutEditorDrawn_ = true;
    if (!recordedShortcut_) return false;
    const Shortcut chord = *std::exchange(recordedShortcut_, std::nullopt);
    recordingId_ = -1;
    recordingShortcut_ = editingShortcut_ = false;
    if (std::ranges::any_of(conflicts, [&](Shortcut other) { return sameShortcut(chord, other); })) {
        status_ = "That shortcut is already in use.";
    } else if (frame_.voice && &binding == &frame_.voice->dictationShortcut && !validDictationShortcut(chord)) {
        status_ = chord == pasteShortcut ? studio::forSystem("Ctrl+V is used to paste your words. Choose another shortcut.", "Ctrl+V can't be used for this. Choose another shortcut.")
                                         : "Use a function key, a single Ctrl, Shift or Alt, or a combination with Ctrl or Alt.";
    } else if (!validShortcut(chord, optional)) {
        status_ = "That key can't be used as a shortcut.";
    } else if (binding != chord) {
        binding = chord;
        status_ = std::string(label) + " set to " + shortcutName(chord);
        return true;
    }
    return false;
}

std::vector<Shortcut> TuningPanel::voiceConflicts(int which) const {
    const auto* voice = frame_.voice;
    std::vector<Shortcut> conflicts(desktopPresentation_.studio.begin(), desktopPresentation_.studio.end());
    if (which != 0) {
        conflicts.push_back(effectiveVoiceShortcut(voice->muteShortcut, false));
        conflicts.push_back(effectiveVoiceShortcut(voice->muteShortcut, true));
    }
    if (which != 1) {
        conflicts.push_back(effectiveVoiceShortcut(voice->talkShortcut, false));
        conflicts.push_back(effectiveVoiceShortcut(voice->talkShortcut, true));
    }
    if (which != 2) conflicts.push_back(voice->systemAudioShortcut);
    if (which != 3) conflicts.push_back(voice->dictationShortcut);
#if defined(_WIN32) || defined(__APPLE__)
    conflicts.push_back(desktopPresentation_.peek);
    conflicts.push_back(desktopPresentation_.openStudio);
#endif
    return conflicts;
}

void TuningPanel::beginFrame() {
#if defined(_WIN32) || defined(__APPLE__)
    cornerPreviewRequest_.reset();
#endif
    shortcutEditorDrawn_ = false;
    const auto down = [this](int key) { return glfwGetKey(window_, key) == GLFW_PRESS; };
    if (capturedKey_ != GLFW_KEY_UNKNOWN && !down(capturedKey_) && !heldShortcutModifiers(down))
        capturedKey_ = GLFW_KEY_UNKNOWN;
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
#ifdef __APPLE__
    // The backend says 1 on macOS. Studio counts in pixels, so its scale is how many make a point.
    int points{}, pixels{}, ignored{};
    glfwGetWindowSize(window_, &points, &ignored);
    glfwGetFramebufferSize(window_, &pixels, &ignored);
    const float scale = points > 0 ? static_cast<float>(pixels) / static_cast<float>(points) : 0.0f;
#else
    const float scale = ImGui_ImplGlfw_GetContentScaleForWindow(window_);
#endif
    if (scale > 0.0f && scale != uiScale_) {
        uiScale_ = scale;
        ui::setScale(studio::forcedScale > 0 ? studio::forcedScale : scale);
    }
    ImGui::NewFrame();
}

void TuningPanel::setFrame(RenderSettings& settings, RenderView& view, Renderer& renderer, const Avatar& avatar, std::size_t clip,
                           VoiceControls* voice, const std::string& modelName, AnimationRoles* roles) {
    frame_ = {&settings, &view, &renderer, &avatar, clip, voice, &modelName, roles};
}

bool TuningPanel::drawInterface(std::size_t& clip, float& time, bool& paused, bool& looping) {
    auto& app = studio::app;
    app.clip = &clip;
    app.time = &time;
    app.paused = &paused;
    app.looping = &looping;
    app.seeked = false;
    StudioUi::frame(*this);
    return app.seeked;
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

#if defined(_WIN32) || defined(__APPLE__)
void TuningPanel::setDesktopSettingsFile(std::filesystem::path path) {
    desktopSettingsFile_ = std::move(path);
    desktopDefaults_ = DesktopPresentation::load(desktopSettingsFile_);
    desktopPresentation_ = desktopDefaults_;
    std::ifstream sharing(desktopSettingsFile_.parent_path() / "desktop-look-shared.txt");
    std::string mode;
    shareDesktopLook_ = sharing >> mode && mode == "on";
}

void copyDesktopLook(const CornerPeekSettings& from, CornerPeekSettings& to) {
    to.cornerPeek = from.cornerPeek;
    to.card.enabled = from.card.enabled;
    to.card.peek = from.card.peek;
    to.card.size = from.card.size;
    to.size = from.size;
    to.corner = from.corner;
    to.thoughtBubble.enabled = from.thoughtBubble.enabled;
}

void copyPeekControls(const CornerPeekSettings& from, CornerPeekSettings& to) {
    to.peek = from.peek;
    to.activation = from.activation;
    to.listenWithPeek = from.listenWithPeek;
}

CornerPeekSettings TuningPanel::characterDesktop() const {
    CornerPeekSettings result = desktopPresentation_;
    if (shareDesktopLook_ && characterDesktop_) copyDesktopLook(*characterDesktop_, result);
    return result;
}

void TuningPanel::setCharacterCornerPeek(std::filesystem::path path, std::optional<CornerPeekSettings> settings) {
    characterCornerPeekFile_ = std::move(path);
    characterDesktop_ = settings;
    // The Corner Peek shortcut, how it activates, and listening while open belong to the whole app. Earlier
    // versions saved them per preset, so the first run adopts the active preset's values once as the global ones.
    const auto marker = desktopSettingsFile_.parent_path() / "peek-shortcut-global.txt";
    if (settings && !desktopSettingsFile_.empty() && !std::filesystem::exists(marker)) {
        copyPeekControls(*settings, desktopDefaults_);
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
        copyPeekControls(desktopDefaults_, desktopPresentation_);
        if (shareDesktopLook_) copyDesktopLook(desktopDefaults_, desktopPresentation_);
    }
}

// Sharing starts from the look of the open character. The others keep theirs on disk for when it is turned off.
void TuningPanel::setShareDesktopLook(bool share) {
    if (share) {
        auto defaults = desktopDefaults_;
        copyDesktopLook(desktopPresentation_, defaults);
        defaults.save(desktopSettingsFile_);
        desktopDefaults_ = defaults;
    }
    replaceFile(desktopSettingsFile_.parent_path() / "desktop-look-shared.txt", "Could not save voice controls",
                      [&](auto& out) { out << (share ? "on" : "off") << '\n'; });
    shareDesktopLook_ = share;
    if (!share && characterDesktop_) copyDesktopLook(*characterDesktop_, desktopPresentation_);
    if (desktopDraftActive_) copyDesktopLook(desktopPresentation_, desktopDraft_);
}

void TuningPanel::saveDesktopDraft(bool startLive, bool saveCornerSettings) {
    try {
        if (desktopDraft_.card.enabled) desktopDraft_.cornerPeek = false; // One portrait style at a time.
        auto defaults = desktopDraft_;
        CornerPeekSettings corner = desktopDraft_;
        if (shareDesktopLook_ && characterDesktop_) copyDesktopLook(*characterDesktop_, corner);
        if (!characterCornerPeekFile_.empty()) {
            static_cast<CornerPeekSettings&>(defaults) = desktopDefaults_;
            copyPeekControls(desktopDraft_, defaults);
            if (shareDesktopLook_) copyDesktopLook(desktopDraft_, defaults);
        }
        if (defaults != desktopDefaults_) {
            defaults.save(desktopSettingsFile_);
            desktopDefaults_ = defaults;
            desktopPresentation_.studio = defaults.studio;
            desktopPresentation_.openStudio = defaults.openStudio;
        }
        if (!characterCornerPeekFile_.empty() &&
            (saveCornerSettings || corner != characterDesktop_)) {
            corner.save(characterCornerPeekFile_);
            characterDesktop_ = corner;
        }
        desktopPresentation_ = desktopDraft_;
        liveRequested_ = startLive;
    } catch (const std::exception& error) {
        desktopSettingsError_ = error.what();
    }
}

#endif

void TuningPanel::setCharacters(std::vector<CharacterEntry> entries, std::string active) {
    characters_ = std::move(entries);
    activeCharacter_ = std::move(active);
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

void TuningPanel::updateVoiceHotkeys(GLFWwindow* window, VoiceControls& voice, bool live,
                                    std::optional<bool> cornerListening) {
    try {
        voice.updateHotkeys(window, !live && shortcutInputBlocked(), live, cornerListening);
    } catch (const std::exception& error) {
        status_ = error.what();
    }
}

std::string TuningPanel::gpuMemoryLine() {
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
    char line[96];
    if (gpuMemoryQuery_ == GpuMemoryQuery::Dedicated && totalMemoryKiB_ > 0 &&
        freeMemoryKiB_ >= 0 && freeMemoryKiB_ <= totalMemoryKiB_) {
        std::snprintf(line, sizeof(line), "%.2f / %.2f GiB used", (totalMemoryKiB_ - freeMemoryKiB_) / kiBPerGiB,
                      totalMemoryKiB_ / kiBPerGiB);
    } else if (gpuMemoryQuery_ == GpuMemoryQuery::Dedicated && freeMemoryKiB_ >= 0) {
        std::snprintf(line, sizeof(line), "%.2f GiB free", freeMemoryKiB_ / kiBPerGiB);
    } else if (gpuMemoryQuery_ == GpuMemoryQuery::TexturePool && freeMemoryKiB_ >= 0) {
        std::snprintf(line, sizeof(line), "Texture pool %.2f GiB free", freeMemoryKiB_ / kiBPerGiB);
    } else {
        return "Unavailable";
    }
    return line;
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

void TuningPanel::setSettingsFile(std::filesystem::path path, bool optional) {
    settingsFile_ = std::move(path);
    settingsOptional_ = optional;
}

void TuningPanel::setPresetDirectory(std::filesystem::path directory) {
    presetDirectory_ = std::move(directory);
}

void TuningPanel::reload(RenderSettings& settings) {
    try {
        const bool vsync = settings.vsync; // Not a rendering setting to the user, so it stays as it is.
        settings = loadRenderSettings(settingsFile_, settingsOptional_);
        settings.vsync = vsync;
        status_ = "Reloaded rendering settings";
    } catch (const std::exception& error) {
        status_ = error.what();
    }
}

} // namespace waifu
