#pragma once

#include "character_profile.hpp"
#include "desktop_overlay.hpp"
#include "dictation_shortcut.hpp"
#include "studio_ui/bui.hpp"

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

// Order matches play_lipsync.mjs. Append new models so saved selections keep their index.
inline constexpr const char* fishModels[]{"S2.1 Pro (Free)", "S2.1 Pro (Paid)", "Drama 3", "S2 Pro", "S1", "S3 Pro"};
inline constexpr const char* fishQualities[]{"High", "Balanced", "Fast"};
bool validFishVoice(std::string_view value);
std::string trimmed(std::string_view text);
#ifdef _WIN32
// Whether "Start with Windows" is registered, and turning it on or off.
bool startupRegistered(bool refresh);
void setStartupRegistered(bool enabled);
#endif

class Avatar;
class Renderer;
class WindowFrame;
struct RenderSettings;
enum class RenderView;

struct VoiceControls : CharacterVoice {
    explicit VoiceControls(const std::filesystem::path& directory, std::filesystem::path permissionFile = {});
    ~VoiceControls(); // Ends a dictation that is still recording.
    void save() const;
    // Takes over the character's own settings. The shared ones keep their current values.
    void applyCharacterVoice(const CharacterVoice& settings);
    void setDesktopPermissions(int mode);
    // Lets emotion tags such as [surprised] or [shy] trigger a body gesture mid-speech. Saved in its own file.
    void setSpeechGestures(bool enabled);
    bool speechGestures = false;
    // Shows the user's words on screen while they talk. Saved in its own file, which the voice process reads too.
    void setShowTranscript(bool enabled);
    bool showTranscript = false;
    // Runs Fluid Speech Pro on the graphics card. The voice process reads its file when it starts.
    void setSpeechOnGpu(bool enabled);
    bool speechOnGpu = false;
    // A gesture picked while she speaks loops until she finishes talking. Saved in its own file.
    void setHoldGestures(bool enabled);
    bool holdGestures = false;
    // Lowers other apps' volume while she speaks, by duckAmount percent. Saved in its own file.
    void setDuckApps(bool enabled);
    void setDuckAmount(int percent);
    bool duckApps = false;
    int duckAmount = 75;
    // MCP servers: off until turned on. The chat process reads mcp-enabled.txt every turn and reports each
    // server's state in mcp-status.txt; per-server switches go in mcp-settings.txt.
    struct McpServer {
        std::string name, state, message;
        int tools = 0;
        bool enabled = true;
        bool autoApprove = false;
    };
    void setMcpEnabled(bool enabled);
    void refreshMcp(double now);
    void setMcpServer(std::size_t index, bool enabled, bool autoApprove);
    [[nodiscard]] std::filesystem::path mcpConfigPath() const;
    // Scheduled tasks she runs by herself. The chat process mirrors them to scheduled-tasks.txt (tab separated:
    // id, enabled, next run, schedule, name); changes go back as one-line files in scheduled-requests/.
    struct ScheduledTask {
        std::string id, nextRun, when, name;
        bool enabled = true;
    };
    void refreshScheduled(double now);
    void requestScheduled(const char* action, const std::string& id);
    std::vector<ScheduledTask> scheduledTasks;
    bool mcpEnabled = false;
    std::vector<McpServer> mcpServers;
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
    int speechModel = 0;
    bool muteMicrophone = false;
    bool muteVoice = false;
    int desktopPermissions = 0;
    // Lets her desktop file tools use absolute paths anywhere on this computer, not just the workspace.
    // Off unless turned on; saved to full-disk-access.txt and read by the tools on every call.
    bool fullDiskAccess = false;
    void setFullDiskAccess(bool enabled);
    // Background input is off by default. When enabled, it uses the saved app list or allows any app.
    bool backgroundControl = false;
    bool backgroundAnyApp = false;
    std::vector<std::string> backgroundApps;
    // Programs that have a visible window right now, for the picker. Refreshed every few seconds.
    std::vector<std::string> runningApps;
    void setBackgroundControl(bool enabled);
    void setBackgroundAnyApp(bool enabled);
    void setBackgroundApps(std::vector<std::string> apps);
    void refreshRunningApps(double now);
    bool microphoneOverlay = true;
    std::array<char, 65> fishVoiceDraft{};
    int talkMode = 0;
    Shortcut talkShortcut{GLFW_KEY_V, legacyVoiceModifiers};
    Shortcut muteShortcut{GLFW_KEY_UNKNOWN, legacyVoiceModifiers};
    // 0 = Hold, 1 = Toggle. Captures Windows computer playback audio instead of the microphone while active.
    int systemAudioMode = 0;
    Shortcut systemAudioShortcut{GLFW_KEY_UNKNOWN, 0};
    [[nodiscard]] bool systemAudioActive() const { return systemAudioActive_; }
    // Dictation types what the user says into the app in front. 0 = Hold, 1 = Toggle. Saved in dictation.cfg.
    int dictationMode = 0;
    Shortcut dictationShortcut{GLFW_KEY_UNKNOWN, 0};
    // Called every frame. blocked: a shortcut is being recorded, so the current one is off.
    void updateDictation(bool blocked, double now);
    [[nodiscard]] bool dictating() const { return dictationTrigger_.recording(); }
    // She is silent while the user dictates and just after.
    [[nodiscard]] bool dictationQuiet(double now) const { return dictating() || now < dictationQuietUntil_; }
    void requestDictationCopy() const;
    bool dictationAvailable = false; // There is a last dictation to copy.
    // Words dictation hears wrongly and how the user spells them. The voice process reads the file for every dictation.
    struct DictationWord {
        std::string heard, correct;
    };
    std::vector<DictationWord> dictationWords;
    // Adds the word, or replaces the one at index. A word that is already listed gets the new spelling.
    void saveDictationWord(DictationWord word, std::optional<std::size_t> index = std::nullopt);
    void removeDictationWord(std::size_t index);
    // Lets the voice process watch the field it just pasted into for corrections. Off unless turned on.
    void setDictationLearning(bool enabled);
    bool dictationLearning = false;
    // A word the user corrected more than once. It is only added when they say yes.
    std::optional<DictationWord> dictationQuestion;
    void answerDictationQuestion(bool add);
    // Lets Cissia check the cursor and look at the screen or a window when asked. Off unless turned on.
    bool screenAccess = false;
    // Lets Cissia read the clipboard (text, images, copied files) when asked. Off unless turned on.
    bool clipboardAccess = false;
    // The clip Cissia asked for since the last call, if animation control is on.
    [[nodiscard]] std::optional<std::string> takeAnimationRequest() { return std::exchange(animationRequest_, std::nullopt); }
    // Her screen capture asks to hide compAInion's windows from the picture: id and whether to hide.
    struct CaptureRequest {
        std::uint64_t id;
        bool hide;
    };
    [[nodiscard]] std::optional<CaptureRequest> takeCaptureRequest() { return std::exchange(captureRequest_, std::nullopt); }
    // Tells the capture side the request was applied, so it can take the picture.
    void acknowledgeCapture(std::uint64_t id) const;
    // Sends a typed message from Studio's viewport prompt box into the active voice chat session.
    void sendMessage(std::string_view text) const;

private:
    void writeDictationWords(std::vector<DictationWord> words);
    std::string dictationQuestionId_;
    void sendDictation(const char* command);
    void endDictation(const char* command, double now);
    DictationTrigger dictationTrigger_;
#ifdef _WIN32
    ReservedHotkey dictationHotkey_;
#endif
    Shortcut previousDictationShortcut_;
    int previousDictationMode_ = 0;
    std::uint64_t dictationId_ = 0;
    std::deque<std::string> dictationCommands_; // Not written to dictation.txt yet.
    double nextDictationWrite_ = 0.0;
    double dictationQuietUntil_ = 0.0;
    std::uint64_t dictationMeter_ = 0; // The last microphone level seen while dictating, and when.
    double dictationHeardAt_ = 0.0;
    bool talkActive_ = false;
    bool systemAudioActive_ = false;
    bool publishedTalk_ = false;
    bool publishedCornerManual_ = false;
    bool publishedSystemAudio_ = false;
    bool talkStarted_ = false;
    std::uint64_t animationRequestId_ = 0;
    std::optional<std::string> animationRequest_;
    std::uint64_t captureRequestId_ = 0;
    std::optional<CaptureRequest> captureRequest_;
    bool talkDown_ = false;
    bool muteDown_ = false;
    bool systemAudioDown_ = false;
    int previousMode_ = 0;
    int previousSystemAudioMode_ = 0;
    Shortcut previousTalkShortcut_;
    Shortcut previousMuteShortcut_;
    Shortcut previousSystemAudioShortcut_;
    double nextStatusSample_ = 0.0;
    double nextMcpRead_ = 0.0;
    double nextAppsRead_ = 0.0;
    double nextScheduledRead_ = 0.0;
    std::string status_ = "Starting";
};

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

#ifdef _WIN32
// How she appears on the desktop, which characters can share: style, sizes, corner and the thought bubble switch.
// Framing, colors and bubble style always belong to the character.
void copyDesktopLook(const CornerPeekSettings& from, CornerPeekSettings& to);
// Calling her, which is always shared: the shortcut, how it activates, and listening while she shows.
void copyPeekControls(const CornerPeekSettings& from, CornerPeekSettings& to);
#endif

enum class SettingsPageId { General, Appearance, Shortcuts, Microphone, Voice, ApiKeys, Behavior, Permissions, Connections,
                            Desktop, About, Count };

// State of the Settings window (studio_ui/settings_panel.cpp).
struct SettingsWindow {
    bool open = false;
    SettingsPageId page = SettingsPageId::General;
    std::array<char, 64> search{};
    std::array<ApiKey, 4> keys;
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
    [[nodiscard]] bool recordingShortcut() const { return editingShortcut_; }
    bool captureShortcutKey(int key, int action, int modifiers);
    [[nodiscard]] StudioRect viewport() const { return viewport_; }
    bool takeFrameRequest() { return std::exchange(frameRequested_, false); }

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
#ifdef _WIN32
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
    friend struct StudioUi; // The Studio interface (studio_ui/studio.cpp) draws from this state.
    friend struct SettingsUi; // So does the Settings window (studio_ui/settings_panel.cpp).
    enum class GpuMemoryQuery { Unavailable, Dedicated, TexturePool };

    std::string gpuMemoryLine();
    void rescaleLayout(float ratio);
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
#ifdef _WIN32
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
    unsigned int promptCardTexture_{};
    int promptCardWidth_{};
    int promptCardHeight_{};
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
    bool promptBoxVisible_ = true;
    bool playbackVisible_ = true;
    std::array<char, 1024> promptDraft_{};
    bool liveRequested_ = false;
    bool frameRequested_ = false;
    bool timelineVisible_ = false;
    StudioRect viewport_{};
    std::string layoutFilename_;
    std::filesystem::path themeFile_;
    bui::ThemeSettings theme_;
    bui::ThemeSettings customTheme_; // Kept while another preset is selected.
    float uiScale_ = 0.0f;
    int selectedSection_ = -1;
    int activeSection_ = -1;
    float sectionOpacity_ = 0.0f;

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
    int workspace_ = 0;
    int tab_ = 0;
    bool resetLayout_ = false;
    char propertySearch_[64]{};
    char clipFilter_[64]{};
    int recordingId_ = -1;
    bool shortcutRowClicked_ = false;
    SettingsWindow settingsWindow_;
    std::filesystem::path voiceDirectory_;
    std::filesystem::path viewOptionsFile_;
    std::array<bool, 3> savedViewOptions_{true, true, true};
    std::optional<bool> vsync_;
    bool desktopDraftActive_ = false;
    std::filesystem::path personalityLoadedFor_;
    std::string lastStatus_;
    double statusTime_ = -100.0;
    std::array<float, 120> frameTimes_{};
    int frameIndex_ = 0;
    bool saveAsOpen_ = false;
    std::optional<std::size_t> clipRequest_;
    bool clipPlayRequest_ = false;
};

} // namespace waifu
