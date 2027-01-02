#pragma once

#include "character_profile.hpp"
#include "desktop_overlay.hpp"
#include "ui/theme.hpp"
#include "voice_controls.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct GLFWwindow;

namespace waifu {

class Avatar;
class Renderer;
class WindowFrame;
struct RenderSettings;
enum class RenderView;

// An API key kept in <voice folder>/<file>, which voice chat reads when it starts.
struct ApiKey {
    std::string saved;
    std::array<char, 257> draft{};
    bool fromEnvironment = false; // Set by an environment variable, which wins over the file.
    bool editing = false;
    bool reveal = false;
    bool focus = false; // Put the cursor in the field once.
    bool changed = false; // Since this session started, so a restart is needed.
};

#if defined(_WIN32) || defined(__APPLE__)
// How she appears on the desktop, which characters can share: style, sizes, corner and the thought bubble switch.
// Framing, colors and bubble style always belong to the character.
void copyDesktopLook(const CornerPeekSettings& from, CornerPeekSettings& to);
// Calling her, which is always shared: the shortcut, how it activates, and listening while she shows.
void copyPeekControls(const CornerPeekSettings& from, CornerPeekSettings& to);
#endif

enum class SettingsPageId { General, Account, Appearance, Shortcuts, Microphone, Voice, ApiKeys, Behavior, Permissions, Connections,
                            Desktop, About, Count };

// State of the Settings window (ui/settings.cpp).
struct SettingsWindow {
    bool open = false;
    SettingsPageId page = SettingsPageId::General;
    std::array<char, 64> search{};
    std::array<ApiKey, 4> keys;
    std::string accountCode; // The last one shown.
    // Edits here are applied and saved once the control is released, not on every step of a drag.
    DesktopPresentation desktop;
    bool desktopEdited = false;
    bool voiceEdited = false;
    bool duckEdited = false;
    bool voiceIdTyped = false; // Typed here and maybe not applied.
    bool themeEdited = false;
    bool scrollToTop = false;
    bool menuWasOpen = false;
    bool emptySearchFocused = false;
    std::string confirm; // The destructive button waiting for a second click.
    double confirmTime = 0.0;
    std::string toast;
    double toastTime = -100.0;
    float level = 0.0f;
    std::uint64_t levelSample = 0;
    double levelAt = -100.0;
    double nextLevelRead = 0.0;
    // The dictation word being typed, and which one it replaces.
    std::array<char, 128> wordHeard{};
    std::array<char, 128> wordCorrect{};
    std::optional<std::size_t> wordEdited;
    // What voice chat started with, to show when a change needs a restart.
    std::optional<int> speechModelAtStart;
    bool speechOnGpuAtStart = false;
    bool phoneAccessAtStart = false;
    bool phoneAccess = false;
    bool phonePaired = false;
};

struct AnimationRoles {
    std::optional<std::size_t> idle;
    std::optional<std::size_t> thinking;
};

class TuningPanel {
public:
    // Studio's own options are kept in configDirectory. Without one nothing is saved.
    explicit TuningPanel(GLFWwindow* window, const std::filesystem::path& configDirectory = {});
    ~TuningPanel();
    TuningPanel(const TuningPanel&) = delete;
    TuningPanel& operator=(const TuningPanel&) = delete;

    void beginFrame();
    // What the next drawInterface() shows and edits.
    void setFrame(RenderSettings& settings, RenderView& view, Renderer& renderer, const Avatar& avatar,
                  std::size_t clip, VoiceControls* voice, const std::string& modelName, AnimationRoles* roles = nullptr);
    void updateVoiceHotkeys(GLFWwindow* window, VoiceControls& voice, bool live,
                            std::optional<bool> cornerListening = std::nullopt);
    // Builds the whole interface. Returns true when it moved the playback position.
    bool drawInterface(std::size_t& clip, float& time, bool& paused, bool& looping);
    void render();
    [[nodiscard]] bool shortcutInputBlocked() const;
    [[nodiscard]] bool recordingShortcut() const { return editingShortcut_; }
    bool captureShortcutKey(int key, int action, int modifiers);

    void setSettingsFile(std::filesystem::path path, bool optional);
    // The saved VSync choice, which isn't part of a character. Empty until it was saved once.
    [[nodiscard]] std::optional<bool> vsync() const { return vsync_; }
    // Where the API keys and other voice chat files live. Works without a voice session too.
    void setVoiceDirectory(std::filesystem::path directory);
    void setPresetDirectory(std::filesystem::path directory);
    void setCharacters(std::vector<CharacterEntry> entries, std::string active);
    [[nodiscard]] std::optional<CharacterRequest> takeCharacterRequest() { return std::exchange(characterRequest_, std::nullopt); }
    [[nodiscard]] bool takeCharacterRenderReload() { return std::exchange(characterRenderReload_, false); }
    void setSystemPromptFile(std::filesystem::path path) { systemPromptFile_ = std::move(path); }
#if defined(_WIN32) || defined(__APPLE__)
    void setDesktopSettingsFile(std::filesystem::path path);
    // The open character's desktop settings, with their own look even while a shared one is used.
    [[nodiscard]] CornerPeekSettings characterDesktop() const;
    void setCharacterCornerPeek(std::filesystem::path path = {},
                                std::optional<CornerPeekSettings> settings = std::nullopt);
    struct CornerPreviewRequest {
        DesktopPresentation presentation;
        int size;
        int headroom{};
    };
    // Studio draws the window's title bar when it has a frame.
    void setWindowFrame(WindowFrame* frame) { windowFrame_ = frame; }
    void setCornerPreviewTexture(unsigned int texture) { cornerPreviewTexture_ = texture; }
    [[nodiscard]] const auto& cornerPreviewRequest() const { return cornerPreviewRequest_; }
    void setCornerPreviewError(std::string error) { cornerPreviewError_ = std::move(error); }
#endif
    [[nodiscard]] const DesktopPresentation& desktopPresentation() const { return desktopPresentation_; }
    bool takeLiveRequest() { return std::exchange(liveRequested_, false); }
    void reportStatus(std::string status) { status_ = std::move(status); }
    void reportLiveError(std::string error) { reportStatus(std::move(error)); }
    void finishCharacterCreation() { characterCreated_ = true; }
    void reportCharacterCreateError(std::string error) { characterCreateError_ = std::move(error); }
    void reload(RenderSettings& settings);
    void toggle() { visible_ = !visible_; }
    void togglePerformanceOverlay() { performanceOverlayVisible_ = !performanceOverlayVisible_; }
    void togglePlayback() { playbackVisible_ = !playbackVisible_; }

private:
    friend struct StudioUi; // The Studio interface (ui/) draws from this state.
    friend struct SettingsUi; // So does the Settings window.
    friend struct FirstStartUi; // And the first start.
    friend struct FirstStartSteps;
    enum class GpuMemoryQuery { Unavailable, Dedicated, TexturePool };

    std::string gpuMemoryLine();
    void loadTheme();
    void saveTheme();
    // Which optional parts of Studio are shown, kept between launches.
    void loadViewOptions();
    void saveViewOptions();
    // Shared by the shortcut rows in Properties and Settings: starts, cancels and applies a recording.
    bool recordShortcut(int id, const char* label, Shortcut& binding, std::span<const Shortcut> conflicts, bool optional,
                        bool clicked);
    static std::string bindingText(Shortcut binding);
    // Bindings that voice shortcut `which` can't use: 0 mute voice, 1 push to talk, 2 computer audio,
    // 3 dictation.
    [[nodiscard]] std::vector<Shortcut> voiceConflicts(int which) const;
    void loadSystemPromptDraft();
    void saveSystemPromptDraft();
#if defined(_WIN32) || defined(__APPLE__)
    void saveDesktopDraft(bool startLive, bool saveCornerSettings);

    WindowFrame* windowFrame_ = nullptr;
    std::filesystem::path desktopSettingsFile_;
    void setShareDesktopLook(bool share);
    std::filesystem::path characterCornerPeekFile_;
    std::optional<CornerPeekSettings> characterDesktop_; // As stored with the open character.
    bool shareDesktopLook_ = false;
    DesktopPresentation desktopDefaults_;
    DesktopPresentation desktopDraft_;
    std::string desktopSettingsError_;
    bool startWithWindows_ = false;
    std::optional<CornerPreviewRequest> cornerPreviewRequest_;
    unsigned int cornerPreviewTexture_{};
    std::string cornerPreviewError_;
    // Dragging the thought bubble in the Corner Peek preview: where the drag started, in screen and overlay pixels.
    bool draggingThought_{};
    float thoughtGrabMouseX_{}, thoughtGrabMouseY_{};
    int thoughtGrabOffsetX_{}, thoughtGrabOffsetY_{};
#endif
    DesktopPresentation desktopPresentation_;
    GLFWwindow* window_;
    std::optional<Shortcut> recordedShortcut_;
    std::optional<Shortcut> modifierCandidate_;
    int capturedKey_ = GLFW_KEY_UNKNOWN;
    bool recordingShortcut_ = false;
    bool shortcutEditorDrawn_ = false;
    bool editingShortcut_ = false;

    std::filesystem::path settingsFile_;
    std::filesystem::path presetDirectory_;
    std::filesystem::path systemPromptFile_;
    std::optional<std::string> systemPromptOriginal_;
    std::array<char, personalityByteLimit + 1> systemPromptDraft_{};
    std::array<char, 81> characterNameDraft_{};
    std::array<char, personalityByteLimit + 1> characterPromptDraft_{};
    std::vector<CharacterEntry> characters_;
    std::string activeCharacter_;
    std::optional<CharacterRequest> characterRequest_;
    std::string characterCreateError_;
    bool characterCreated_ = false;
    bool characterRenderReload_ = false;
    std::string systemPromptError_;
    bool systemPromptLoaded_ = false;
    std::string status_;
    std::string gpuRenderer_;
    GpuMemoryQuery gpuMemoryQuery_ = GpuMemoryQuery::Unavailable;
    int totalMemoryKiB_ = 0;
    int freeMemoryKiB_ = -1;
    double nextMemorySample_ = 0.0;
    bool settingsOptional_ = true;
    bool visible_ = true;
    bool performanceOverlayVisible_ = true;
    bool promptBoxVisible_ = true;
    bool playbackVisible_ = true;
    std::array<char, 1024> promptDraft_{};
    bool liveRequested_ = false;
    std::filesystem::path themeFile_;
    ui::ThemeSettings theme_;
    ui::ThemeSettings customTheme_; // Kept while another preset is selected.
    float uiScale_ = 0.0f;

    // Studio interface state.
    struct UiFrame {
        RenderSettings* settings = nullptr;
        RenderView* view = nullptr;
        Renderer* renderer = nullptr;
        const Avatar* avatar = nullptr;
        std::size_t clip = 0;
        VoiceControls* voice = nullptr;
        const std::string* modelName = nullptr;
        AnimationRoles* roles = nullptr;
    } frame_;
    int recordingId_ = -1;
    SettingsWindow settingsWindow_;
    std::filesystem::path voiceDirectory_;
    std::filesystem::path viewOptionsFile_;
    std::array<bool, 3> savedViewOptions_{true, true, true};
    std::optional<bool> vsync_;
    bool desktopDraftActive_ = false;
    std::filesystem::path personalityLoadedFor_;
};

} // namespace waifu
