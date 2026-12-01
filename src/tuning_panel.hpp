#pragma once

#include "character_profile.hpp"
#include "desktop_overlay.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

struct GLFWwindow;

namespace waifu {

class Avatar;
class Renderer;
struct RenderSettings;
enum class RenderView;

struct VoiceControls : CharacterVoice {
    explicit VoiceControls(const std::filesystem::path& directory, std::filesystem::path permissionFile = {});
    void save() const;
    void applyCharacterVoice(const CharacterVoice& settings);
    void setDesktopPermissions(int mode);
    // Lets emotion tags such as [surprised] or [shy] trigger a body gesture mid-speech. Saved in its own file.
    void setSpeechGestures(bool enabled);
    bool speechGestures = false;
    // A gesture picked while she speaks loops until she finishes talking. Saved in its own file.
    void setHoldGestures(bool enabled);
    bool holdGestures = false;
    // Lowers other apps' volume while she speaks, by duckAmount percent. Saved in its own file.
    void setDuckApps(bool enabled);
    void setDuckAmount(int percent);
    bool duckApps = false;
    int duckAmount = 75;
    void updateHotkeys(GLFWwindow* window, bool typing, bool live, std::optional<bool> cornerListening = std::nullopt);
    void sampleStatus(double now);
    [[nodiscard]] const std::string& status() const { return status_; }
    [[nodiscard]] bool thinking() const;
    [[nodiscard]] bool replyInProgress() const;
    [[nodiscard]] std::string_view thoughtBubbleText() const;
    // True once after push-to-talk turns on, so speech playback can stop for the user.
    [[nodiscard]] bool takeTalkStarted() { return std::exchange(talkStarted_, false); }
    [[nodiscard]] float replyBlendSeconds(bool intoThinking) const;

    std::filesystem::path settingsFile;
    std::filesystem::path desktopPermissionFile;
    std::vector<std::pair<int, std::string>> microphones;
    int microphone = -1;
    bool muteMicrophone = false;
    bool muteVoice = false;
    int desktopPermissions = 0;
    // Lets her desktop file tools use absolute paths anywhere on this computer, not just the workspace.
    // Off unless turned on; saved to full-disk-access.txt and read by the tools on every call.
    bool fullDiskAccess = false;
    void setFullDiskAccess(bool enabled);
    bool microphoneOverlay = true;
    std::array<char, 65> fishVoiceDraft{};
    int talkMode = 0;
    Shortcut talkShortcut{GLFW_KEY_V, legacyVoiceModifiers};
    Shortcut muteShortcut{GLFW_KEY_UNKNOWN, legacyVoiceModifiers};
    // Lets Cissia check the cursor and look at the screen or a window when asked. Off unless turned on.
    bool screenAccess = false;
    // Lets Cissia read the clipboard (text, images, copied files) when asked. Off unless turned on.
    bool clipboardAccess = false;
    // The clip Cissia asked for since the last call, if animation control is on.
    [[nodiscard]] std::optional<std::string> takeAnimationRequest() { return std::exchange(animationRequest_, std::nullopt); }
    // Her screen capture asks to hide WaifuAI's windows from the picture: id and whether to hide.
    struct CaptureRequest {
        std::uint64_t id;
        bool hide;
    };
    [[nodiscard]] std::optional<CaptureRequest> takeCaptureRequest() { return std::exchange(captureRequest_, std::nullopt); }
    // Tells the capture side the request was applied, so it can take the picture.
    void acknowledgeCapture(std::uint64_t id) const;

private:
    bool talkActive_ = false;
    bool publishedTalk_ = false;
    bool publishedCornerManual_ = false;
    bool talkStarted_ = false;
    std::uint64_t animationRequestId_ = 0;
    std::optional<std::string> animationRequest_;
    std::uint64_t captureRequestId_ = 0;
    std::optional<CaptureRequest> captureRequest_;
    bool talkDown_ = false;
    bool muteDown_ = false;
    int previousMode_ = 0;
    Shortcut previousTalkShortcut_;
    Shortcut previousMuteShortcut_;
    double nextStatusSample_ = 0.0;
    std::string status_ = "Starting";
};

struct AnimationRoles {
    std::optional<std::size_t> idle;
    std::optional<std::size_t> thinking;
};

struct StudioRect {
    int x, y, width, height;

    [[nodiscard]] bool contains(double px, double py) const {
        return px >= x && px < x + width && py >= y && py < y + height;
    }
};

class TuningPanel {
public:
    explicit TuningPanel(GLFWwindow* window, const std::filesystem::path& layoutFile = {});
    ~TuningPanel();
    TuningPanel(const TuningPanel&) = delete;
    TuningPanel& operator=(const TuningPanel&) = delete;

    void beginFrame(bool hasClips);
    void draw(RenderSettings& settings, RenderView& view, Renderer& renderer, const Avatar& avatar,
              std::size_t clip, VoiceControls* voice, const std::string& modelName, AnimationRoles* roles = nullptr);
    void drawPerformanceOverlay();
    void updateVoiceHotkeys(GLFWwindow* window, VoiceControls& voice, bool live,
                            std::optional<bool> cornerListening = std::nullopt);
    bool drawPlayback(const Avatar& avatar, std::size_t& clip, float& time, bool& paused, bool& looping);
    void render();
    [[nodiscard]] bool wantsMouse() const;
    [[nodiscard]] bool wantsKeyboard() const;
    [[nodiscard]] bool shortcutInputBlocked() const;
    bool captureShortcutKey(int key, int action, int modifiers);
    [[nodiscard]] StudioRect viewport() const { return viewport_; }
    bool takeFrameRequest() { return std::exchange(frameRequested_, false); }

    void setSettingsFile(std::filesystem::path path, bool optional);
    void setPresetDirectory(std::filesystem::path directory);
    void setCharacters(std::vector<CharacterEntry> entries, std::string active);
    [[nodiscard]] std::optional<CharacterRequest> takeCharacterRequest() { return std::exchange(characterRequest_, std::nullopt); }
    [[nodiscard]] bool takeCharacterRenderReload() { return std::exchange(characterRenderReload_, false); }
    void setSystemPromptFile(std::filesystem::path path) { systemPromptFile_ = std::move(path); }
#ifdef _WIN32
    void setDesktopSettingsFile(std::filesystem::path path);
    void setCharacterCornerPeek(std::filesystem::path path = {},
                                std::optional<CornerPeekSettings> settings = std::nullopt);
    struct CornerPreviewRequest {
        DesktopPresentation presentation;
        int size;
        int headroom{};
    };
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
    void drawDockspace(float top, bool resetLayout);
    enum class GpuMemoryQuery { Unavailable, Dedicated, TexturePool };

    void drawGpuMemory();
    void drawCharacters();
    void drawSystemPromptEditor();
    void loadSystemPromptDraft();
    void saveSystemPromptDraft();
    bool drawShortcutEditor(const char* label, Shortcut& binding, std::span<const Shortcut> conflicts = {},
                            bool optional = false);
    bool drawVoiceShortcut(const char* label, VoiceControls& voice, bool talk);
#ifdef _WIN32
    void drawDesktopSettings(const VoiceControls* voice);
    void drawCornerPreview(float maxHeight);
    void drawShortcutSettings(VoiceControls* voice);
    void saveDesktopDraft(bool startLive, bool saveCornerSettings);

    std::filesystem::path desktopSettingsFile_;
    std::filesystem::path characterCornerPeekFile_;
    DesktopPresentation desktopDefaults_;
    DesktopPresentation desktopDraft_;
    std::string desktopSettingsError_;
    std::optional<CornerPreviewRequest> cornerPreviewRequest_;
    unsigned int cornerPreviewTexture_{};
    std::string cornerPreviewError_;
    bool cornerPreviewCloseup_{};
    bool cornerPreviewLight_{};
    // Dragging the thought bubble in the Corner Peek preview: where the drag started, in screen and overlay pixels.
    bool draggingThought_{};
    float thoughtGrabMouseX_{}, thoughtGrabMouseY_{};
    int thoughtGrabOffsetX_{}, thoughtGrabOffsetY_{};
#endif
    DesktopPresentation desktopPresentation_;
    GLFWwindow* window_;
    Shortcut shortcutDraft_;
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
    bool playbackVisible_ = true;
    bool liveRequested_ = false;
    bool frameRequested_ = false;
    bool timelineVisible_ = false;
    StudioRect viewport_{};
    std::string layoutFilename_;
    float uiScale_ = 0.0f;
    int selectedSection_ = -1;
    int activeSection_ = -1;
    float sectionOpacity_ = 0.0f;
};

} // namespace waifu
