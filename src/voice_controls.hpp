#pragma once

#include "character_profile.hpp"
#include "dictation_shortcut.hpp"
#include "shortcut.hpp"
#if defined(_WIN32) || defined(__APPLE__)
#include "desktop_overlay.hpp"
#endif

#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct GLFWwindow;

namespace waifu {

// Order matches play_lipsync.mjs. Append new models so saved selections keep their index.
inline constexpr const char* fishModels[]{"S2.1 Pro (Free)", "S2.1 Pro (Paid)", "Drama 3", "S2 Pro", "S1", "S3 Pro", "S3 Pro (Free)"};
inline constexpr const char* fishQualities[]{"High", "Balanced", "Fast"};
bool validFishVoice(std::string_view value);
// Everything Studio and Live tell the voice processes, and hear back, through small files in the voice folder.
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
    // Lets her check the cursor and look at the screen or a window when asked. Off unless turned on.
    bool screenAccess = false;
    // Lets her read the clipboard (text, images, copied files) when asked. Off unless turned on.
    bool clipboardAccess = false;
    // The clip she asked for since the last call, if animation control is on.
    [[nodiscard]] std::optional<std::string> takeAnimationRequest() { return std::exchange(animationRequest_, std::nullopt); }
    // Her screen capture asks to hide compAInion's windows from the picture: id and whether to hide.
    struct CaptureRequest {
        std::uint64_t id;
        bool hide;
    };
    [[nodiscard]] std::optional<CaptureRequest> takeCaptureRequest() { return std::exchange(captureRequest_, std::nullopt); }
    // Records what the computer plays instead of the microphone, as its shortcut does.
    void recordComputerAudio(bool on) const;
    // Tells the capture side the request was applied, so it can take the picture.
    void acknowledgeCapture(std::uint64_t id) const;
    // Sends a message typed in Studio into the active voice chat session.
    void sendMessage(std::string_view text) const;
    // Interrupts her reply, as pressing the talk key does.
    void stopReply();

private:
    void writeDictationWords(std::vector<DictationWord> words);
    std::string dictationQuestionId_;
    void sendDictation(const char* command);
    void endDictation(const char* command, double now);
    DictationTrigger dictationTrigger_;
#if defined(_WIN32) || defined(__APPLE__)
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
    double stoppingUntil_ = 0.0;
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

} // namespace waifu
