#include "voice_controls.hpp"
#include "files.hpp"
#include "ui/capture.hpp"
#ifdef __APPLE__
#include "mac/window.hpp"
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

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace waifu {
namespace {

void writeVoiceControl(const std::filesystem::path& path, const auto& write) {
    replaceFile(path, "Could not save voice controls", write);
}

// A setting of its own file, which holds "on" or "off".
bool switchedOn(const std::filesystem::path& path) {
    std::ifstream in(path);
    std::string text;
    return in >> text && text == "on";
}

void writeSwitch(const std::filesystem::path& path, bool on) {
    writeVoiceControl(path, [&](auto& out) { out << (on ? "on" : "off") << '\n'; });
}

std::vector<std::string> splitTabs(std::string_view line) {
    if (line.ends_with('\r')) line.remove_suffix(1);
    std::vector<std::string> fields;
    for (;;) {
        const auto tab = line.find('\t');
        fields.emplace_back(line.substr(0, tab));
        if (tab == std::string_view::npos) return fields;
        line.remove_prefix(tab + 1);
    }
}

// The voice process reads the dictation files every 20 ms, and Windows cannot replace a file while it is open.
bool replaceDictationFile(const std::filesystem::path& path, std::string_view line) {
    auto temporary = path;
    temporary += ".tmp";
    std::ofstream out(temporary);
    out << line << '\n';
    out.close();
    if (!out) return false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        std::error_code error;
        std::filesystem::rename(temporary, path, error);
        if (!error) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

// One "heard<tab>correct" pair a line.
std::vector<VoiceControls::DictationWord> readDictationWords(const std::filesystem::path& path) {
    std::vector<VoiceControls::DictationWord> words;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        const auto tab = line.find('\t');
        if (tab == std::string::npos || line.find('\t', tab + 1) != std::string::npos) continue;
        VoiceControls::DictationWord word{trimmed(line.substr(0, tab)), trimmed(line.substr(tab + 1))};
        if (!word.heard.empty() && !word.correct.empty()) words.push_back(std::move(word));
    }
    return words;
}

void replaceDictationWords(const std::filesystem::path& path, const std::vector<VoiceControls::DictationWord>& words) {
    std::string lines;
    for (const auto& [heard, correct] : words) lines += (lines.empty() ? "" : "\n") + heard + '\t' + correct;
    if (!replaceDictationFile(path, lines)) throw std::runtime_error("Could not save the dictation words");
}

// Compares like the voice process does for unaccented letters.
bool sameWord(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

// What the voice processes report in status.txt while she works on a reply, and what her thought bubble says then.
// tools/play_lipsync.mjs, voice_chat.py, speech_to_text.py and desktop_agent.py send these exact texts.
struct ReplyStatus {
    std::string_view text, bubble;
    bool thinking; // She takes her thinking pose.
};
constexpr std::string_view workingStatus = "Working: "; // Followed by the tool's name.
constexpr ReplyStatus replyStatuses[]{
    {"Transcribing speech", "Understanding what you said...", false},
    {"Waiting for DeepSeek", "Thinking through a reply...", true},
    {"Reading agent report", "Reading the agent's report...", false},
    {"Looking at your screen", "Looking at your screen...", false},
    {"Finding it on your screen", "Finding it on your screen...", false},
    {"Looking at your clipboard", "Checking the clipboard...", false},
    {"Waiting for approval", "Waiting for your OK...", false},
    {"Generating audio", "Preparing to speak...", true},
    {"Waiting to speak", "Preparing to speak...", true},
    {"Speaking", {}, false},
    {"Working: delegate coding task", "Asking a coding agent...", true},
    {"Working: read file", "Reading a file...", true},
    {"Working: run command", "Running a command...", true},
};

const ReplyStatus* replyStatus(std::string_view status) {
    static constexpr ReplyStatus otherWork{workingStatus, "Working on your request...", true};
    const auto known = std::ranges::find(replyStatuses, status, &ReplyStatus::text);
    if (known != std::end(replyStatuses)) return known;
    return status.starts_with(workingStatus) ? &otherWork : nullptr;
}

} // namespace

bool validFishVoice(std::string_view value) {
    return value.size() == 32 && std::ranges::all_of(value, [](unsigned char ch) {
        return std::isxdigit(ch) != 0;
    });
}

VoiceControls::VoiceControls(const std::filesystem::path& directory, std::filesystem::path permissionFile)
    : settingsFile(directory / "controls.cfg"), desktopPermissionFile(std::move(permissionFile)),
#ifdef __APPLE__
      microphones{{-1, "Mac default"}} {
#else
      microphones{{-1, "Windows default"}} {
#endif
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
            // Files from before one of these end there, and the rest keep their defaults.
            for (bool* option : {&waitForLoopEnd, &emotions, &animationControl, &screenAccess, &clipboardAccess}) {
                int on;
                if (!(settings >> on) || (on != 0 && on != 1)) break;
                *option = on == 1;
            }
        }
        if (validFishVoice(voiceId)) fishVoiceReference = std::move(voiceId);
    }
    int talkModifiers, muteModifiers;
    if (settings >> talkModifiers >> muteModifiers) {
        talkShortcut.modifiers = talkModifiers;
        muteShortcut.modifiers = muteModifiers;
    }
    int recognizer;
    if (settings >> recognizer && recognizer == 1) speechModel = 1;
    std::ranges::copy(fishVoiceReference, fishVoiceDraft.begin());
    fishModel = std::clamp(fishModel, 0, static_cast<int>(std::size(fishModels)) - 1);
    fishQuality = std::clamp(fishQuality, 0, static_cast<int>(std::size(fishQualities)) - 1);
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
    fullDiskAccess = switchedOn(directory / "full-disk-access.txt");
    backgroundControl = switchedOn(directory / "background-control.txt");
    std::ifstream backgroundScope(directory / "background-any-app.txt");
    std::string scopeText;
    backgroundAnyApp = std::getline(backgroundScope, scopeText) && scopeText == "on" &&
                       !backgroundScope.eof() && backgroundScope.peek() == std::char_traits<char>::eof();
    std::ifstream backgroundList(directory / "background-apps.txt");
    for (std::string line; std::getline(backgroundList, line);) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
        const auto first = line.find_first_not_of(" \t");
        if (first != std::string::npos && line[first] != '#') backgroundApps.push_back(line.substr(first));
    }
    // A request left over from an earlier session must not replay on startup.
    std::ifstream request(directory / "animation-request.txt");
    request >> animationRequestId_;
    std::ifstream capture(directory / "capture-request.txt");
    capture >> captureRequestId_;
    speechGestures = switchedOn(directory / "speech-gestures.txt");
    showTranscript = switchedOn(directory / "show-transcript.txt");
    dictationLearning = switchedOn(directory / "dictation-learning.txt");
    dictationWords = readDictationWords(directory / "dictation-words.txt");
    std::ifstream question(directory / "dictation-question.txt");
    question >> dictationQuestionId_; // Left over from an earlier session.
    speechOnGpu = switchedOn(directory / "speech-gpu.txt");
    std::ifstream thinkingPose(directory / "thinking-pose.txt");
    std::string thinkingMode;
    if (thinkingPose >> thinkingMode) animateReplies = thinkingMode != "off";
    holdGestures = switchedOn(directory / "hold-gestures.txt");
    std::ifstream ducking(directory / "duck-apps.txt");
    std::string duckMode;
    int amount = 75;
    duckApps = ducking >> duckMode && duckMode == "on";
    if (ducking >> amount) duckAmount = std::clamp(amount, 0, 100);
    mcpEnabled = switchedOn(directory / "mcp-enabled.txt");
    std::ifstream systemAudio(directory / "system-audio.cfg");
    if (systemAudio >> systemAudioMode >> systemAudioShortcut.key >> systemAudioShortcut.modifiers) {
        systemAudioMode = std::clamp(systemAudioMode, 0, 1);
        if (!validShortcut(systemAudioShortcut, true, false) ||
            sameShortcut(effectiveVoiceShortcut(talkShortcut, false), systemAudioShortcut) ||
            sameShortcut(effectiveVoiceShortcut(talkShortcut, true), systemAudioShortcut) ||
            sameShortcut(effectiveVoiceShortcut(muteShortcut, false), systemAudioShortcut) ||
            sameShortcut(effectiveVoiceShortcut(muteShortcut, true), systemAudioShortcut))
            systemAudioShortcut = {};
    }
    std::ifstream dictation(directory / "dictation.cfg");
    int mode;
    Shortcut saved;
    if (dictation >> mode >> saved.key >> saved.modifiers && (mode == 0 || mode == 1)) {
        dictationMode = mode;
        const auto taken = [&](Shortcut other) { return sameShortcut(other, saved); };
        if (validDictationShortcut(saved) && !taken(systemAudioShortcut) &&
            !taken(effectiveVoiceShortcut(talkShortcut, false)) && !taken(effectiveVoiceShortcut(talkShortcut, true)) &&
            !taken(effectiveVoiceShortcut(muteShortcut, false)) && !taken(effectiveVoiceShortcut(muteShortcut, true)))
            dictationShortcut = saved;
    }
    // Left over from an earlier session, this would offer a dictation that is gone.
    std::error_code ignored;
    std::filesystem::remove(directory / "dictation-available.txt", ignored);
}

VoiceControls::~VoiceControls() {
    try {
        if (dictating()) sendDictation("cancel");
        const auto file = settingsFile.parent_path() / "dictation.txt";
        for (const auto& command : dictationCommands_) {
            replaceDictationFile(file, command);
            if (command.ends_with("cancel")) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    } catch (...) {
    }
}

void VoiceControls::sendDictation(const char* command) {
    dictationCommands_.push_back(std::to_string(dictationId_) + ' ' + command);
}

void VoiceControls::endDictation(const char* command, double now) {
    sendDictation(command);
    dictationQuietUntil_ = now + 0.3;
}

void VoiceControls::requestDictationCopy() const {
    // From the clock, so it differs from a request left by an earlier run.
    const auto id = std::chrono::system_clock::now().time_since_epoch().count();
    if (!replaceDictationFile(settingsFile.parent_path() / "dictation-copy.txt", std::to_string(id)))
        std::cerr << "Could not ask for the last dictation\n";
}

void VoiceControls::updateDictation([[maybe_unused]] bool blocked, [[maybe_unused]] double now) {
#if defined(_WIN32) || defined(__APPLE__)
    const Shortcut shortcut = blocked ? Shortcut{} : dictationShortcut;
    const bool off = shortcut.key == GLFW_KEY_UNKNOWN;
    dictationHotkey_.update(shortcut);
    if (off || shortcut != previousDictationShortcut_ || dictationMode != previousDictationMode_) {
        if (dictating()) endDictation("cancel", now);
        dictationTrigger_ = {}; // A new one waits for the key to be released.
        previousDictationShortcut_ = shortcut;
        previousDictationMode_ = dictationMode;
    }
    const auto readMeter = [&] {
        std::ifstream meter(settingsFile.parent_path() / "mic-level.txt");
        std::uint64_t sample{};
        float level{};
        if (!(meter >> sample >> level) || sample == dictationMeter_) return;
        dictationMeter_ = sample;
        if (level >= 0.0f) dictationHeardAt_ = now;
    };
    if (!off) {
        const bool modifierOnly = modifierForKey(shortcut.key) != 0;
        const bool wasStopping = dictationTrigger_.stopping();
        const auto event = dictationTrigger_.update(
            DesktopOverlay::globalShortcutDown(shortcut), modifierOnly && DesktopOverlay::otherKeyDown(shortcut),
            modifierOnly, dictationMode == 1, now);
        // While Alt is still down, or letting go of it moves the other app to its menu bar and the paste is lost.
        const bool loneAlt = shortcut.modifiers == 0 && modifierForKey(shortcut.key) == GLFW_MOD_ALT;
        if (loneAlt && (event == DictationEvent::Start || (!wasStopping && dictationTrigger_.stopping())))
            DesktopOverlay::maskAltRelease();
        if (event == DictationEvent::Start) {
            // Ids come from the clock: the voice process ignores one an earlier run left in the file.
            const auto clock = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            dictationId_ = std::max(dictationId_ + 1, static_cast<std::uint64_t>(clock));
            sendDictation("recording");
            readMeter(); // Only levels published from here on count.
            dictationHeardAt_ = now;
        } else if (event == DictationEvent::Stop) {
            endDictation("stop", now);
        } else if (event == DictationEvent::Cancel) {
            endDictation("cancel", now);
        }
    }
    // The voice process publishes the microphone level all through a recording. Without it nothing is being
    // recorded (not running, still loading, or no microphone), so stop rather than keep her muted.
    if (dictating()) {
        readMeter();
        if (now - dictationHeardAt_ > 4.0) {
            endDictation("cancel", now);
            dictationTrigger_ = {};
        }
    }
    // One command a frame. A cancel stays long enough to be read: the next recording would otherwise end the
    // cancelled one as if it had been stopped, and paste it.
    if (!dictationCommands_.empty() && now >= nextDictationWrite_ &&
        replaceDictationFile(settingsFile.parent_path() / "dictation.txt", dictationCommands_.front())) {
        if (dictationCommands_.front().ends_with("cancel")) nextDictationWrite_ = now + 0.05;
        dictationCommands_.pop_front();
    }
#endif
}

void VoiceControls::setMcpEnabled(bool enabled) {
    writeSwitch(settingsFile.parent_path() / "mcp-enabled.txt", enabled);
    mcpEnabled = enabled;
}

std::filesystem::path VoiceControls::mcpConfigPath() const {
    if (const char* override = std::getenv("WAIFU_MCP_CONFIG"); override && *override) return override;
    if (const char* local = std::getenv("LOCALAPPDATA"); local && *local) return std::filesystem::path(local) / "WaifuAI" / "mcp.json";
#ifdef __APPLE__
    if (const char* home = std::getenv("HOME"); home && *home) return std::filesystem::path(home) / "Library" / "Application Support" / "WaifuAI" / "mcp.json";
#endif
    return settingsFile.parent_path() / "mcp.json";
}

// The chat process writes one tab-separated row per configured server: name, state, tools, enabled, auto, message.
void VoiceControls::refreshMcp(double now) {
    if (now < nextMcpRead_) return;
    nextMcpRead_ = now + 1.0;
    std::ifstream in(settingsFile.parent_path() / "mcp-status.txt");
    std::vector<McpServer> rows;
    for (std::string line; std::getline(in, line);) {
        const auto fields = splitTabs(line);
        if (fields.size() < 5) continue;
        McpServer row;
        row.name = fields[0];
        row.state = fields[1];
        row.tools = std::atoi(fields[2].c_str());
        row.enabled = fields[3] != "0";
        row.autoApprove = fields[4] == "1";
        if (fields.size() > 5) row.message = fields[5];
        rows.push_back(std::move(row));
    }
    mcpServers = std::move(rows);
}

void VoiceControls::refreshScheduled(double now) {
    if (now < nextScheduledRead_) return;
    nextScheduledRead_ = now + 2.0;
    std::ifstream in(settingsFile.parent_path() / "scheduled-tasks.txt");
    std::vector<ScheduledTask> rows;
    for (std::string line; std::getline(in, line);) {
        const auto fields = splitTabs(line);
        if (fields.size() < 5 || fields[0].empty()) continue;
        rows.push_back({fields[0], fields[2], fields[3], fields[4], fields[1] != "0"});
    }
    scheduledTasks = std::move(rows);
}

void VoiceControls::requestScheduled(const char* action, const std::string& id) {
    // The id comes from a file; only plain id characters may end up in a request.
    if (id.empty() || !std::ranges::all_of(id, [](unsigned char c) { return std::isalnum(c) != 0; })) return;
    const auto directory = settingsFile.parent_path() / "scheduled-requests";
    std::filesystem::create_directories(directory);
    const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
    writeVoiceControl(directory / (std::to_string(stamp) + ".txt"), [&](auto& out) {
        out << action << ' ' << id << "\n";
    });
    // Show the change at once; the chat process confirms it in the next mirror.
    for (auto it = scheduledTasks.begin(); it != scheduledTasks.end(); ++it) {
        if (it->id != id) continue;
        if (std::string_view(action) == "delete") scheduledTasks.erase(it);
        else it->enabled = std::string_view(action) == "resume";
        break;
    }
    nextScheduledRead_ += 3.0; // Keep the mirror from overwriting this until the chat process has acted.
}

void VoiceControls::setMcpServer(std::size_t index, bool enabled, bool autoApprove) {
    if (index >= mcpServers.size()) return;
    mcpServers[index].enabled = enabled;
    mcpServers[index].autoApprove = autoApprove;
    writeVoiceControl(settingsFile.parent_path() / "mcp-settings.txt", [&](auto& out) {
        for (const auto& server : mcpServers) {
            if (server.name.empty() || server.name[0] == '!') continue;
            out << server.name << '\t' << (server.enabled ? 1 : 0) << '\t' << (server.autoApprove ? 1 : 0) << '\n';
        }
    });
}

void VoiceControls::setHoldGestures(bool enabled) {
    writeSwitch(settingsFile.parent_path() / "hold-gestures.txt", enabled);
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
    writeSwitch(settingsFile.parent_path() / "speech-gestures.txt", enabled);
    speechGestures = enabled;
}

void VoiceControls::setShowTranscript(bool enabled) {
    writeSwitch(settingsFile.parent_path() / "show-transcript.txt", enabled);
    showTranscript = enabled;
}

void VoiceControls::setDictationLearning(bool enabled) {
    writeSwitch(settingsFile.parent_path() / "dictation-learning.txt", enabled);
    dictationLearning = enabled;
    if (!enabled) dictationQuestion.reset();
}

void VoiceControls::writeDictationWords(std::vector<DictationWord> words) {
    replaceDictationWords(settingsFile.parent_path() / "dictation-words.txt", words);
    dictationWords = std::move(words);
}

void VoiceControls::saveDictationWord(DictationWord word, std::optional<std::size_t> index) {
    for (auto* text : {&word.heard, &word.correct}) {
        std::ranges::replace_if(*text, [](unsigned char ch) { return ch < 0x20; }, ' ');
        *text = trimmed(*text);
    }
    if (word.heard.empty() || word.correct.empty()) return;
    auto words = dictationWords;
    if (index && *index < words.size()) words.erase(words.begin() + static_cast<std::ptrdiff_t>(*index));
    else index = words.size();
    const auto same = std::ranges::find_if(words, [&](const auto& other) { return sameWord(other.heard, word.heard); });
    if (same != words.end()) *same = std::move(word);
    else words.insert(words.begin() + static_cast<std::ptrdiff_t>(*index), std::move(word));
    writeDictationWords(std::move(words));
}

void VoiceControls::removeDictationWord(std::size_t index) {
    if (index >= dictationWords.size()) return;
    auto words = dictationWords;
    words.erase(words.begin() + static_cast<std::ptrdiff_t>(index));
    writeDictationWords(std::move(words));
}

void VoiceControls::answerDictationQuestion(bool add) {
    if (!dictationQuestion) return;
    auto word = *std::exchange(dictationQuestion, std::nullopt);
    if (add) {
        saveDictationWord(std::move(word));
        return;
    }
    const auto path = settingsFile.parent_path() / "dictation-declined.txt";
    auto declined = readDictationWords(path);
    declined.push_back(std::move(word));
    if (declined.size() > 200) declined.erase(declined.begin());
    replaceDictationWords(path, declined);
}

void VoiceControls::setSpeechOnGpu(bool enabled) {
    writeSwitch(settingsFile.parent_path() / "speech-gpu.txt", enabled);
    speechOnGpu = enabled;
}

void VoiceControls::setDesktopPermissions(int mode) {
    writeVoiceControl(desktopPermissionFile, [&](auto& out) {
        out << (mode == 1 ? "automatic" : "ask") << '\n';
    });
    desktopPermissions = mode;
}

void VoiceControls::setFullDiskAccess(bool enabled) {
    writeSwitch(settingsFile.parent_path() / "full-disk-access.txt", enabled);
    fullDiskAccess = enabled;
}

void VoiceControls::setBackgroundControl(bool enabled) {
    writeSwitch(settingsFile.parent_path() / "background-control.txt", enabled);
    backgroundControl = enabled;
}

void VoiceControls::setBackgroundAnyApp(bool enabled) {
    writeSwitch(settingsFile.parent_path() / "background-any-app.txt", enabled);
    backgroundAnyApp = enabled;
}

void VoiceControls::setBackgroundApps(std::vector<std::string> apps) {
    std::ranges::sort(apps);
    apps.erase(std::unique(apps.begin(), apps.end()), apps.end());
    writeVoiceControl(settingsFile.parent_path() / "background-apps.txt", [&](auto& out) {
        for (const auto& app : apps) out << app << '\n';
    });
    backgroundApps = std::move(apps);
    std::erase_if(runningApps, [&](const auto& app) { return std::ranges::find(backgroundApps, app) != backgroundApps.end(); });
}

void VoiceControls::refreshRunningApps(double now) {
    if (now < nextAppsRead_) return;
    nextAppsRead_ = now + 3.0;
    std::vector<std::string> apps;
#ifdef __APPLE__
    apps = mac::appsWithWindows();
#elif defined(_WIN32)
    struct Scan {
        std::vector<std::string>* apps;
        DWORD self;
    } scan{&apps, GetCurrentProcessId()};
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto& scan = *reinterpret_cast<Scan*>(data);
        if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) || GetWindowTextLengthW(window) == 0 ||
            (GetWindowLongW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid == scan.self) return TRUE;
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process) return TRUE;
        wchar_t path[MAX_PATH];
        DWORD size = MAX_PATH;
        if (QueryFullProcessImageNameW(process, 0, path, &size)) {
            const std::wstring full(path, size);
            const std::wstring name = full.substr(full.find_last_of(L"\\/") + 1);
            std::string narrow;
            for (const wchar_t ch : name) {
                if (ch > 127) { narrow.clear(); break; }   // keep the list plain ASCII, as the allowlist file is
                narrow += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            if (!narrow.empty()) scan.apps->push_back(std::move(narrow));
        }
        CloseHandle(process);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&scan));
#endif
    std::ranges::sort(apps);
    apps.erase(std::unique(apps.begin(), apps.end()), apps.end());
    std::erase_if(apps, [&](const auto& app) { return std::ranges::find(backgroundApps, app) != backgroundApps.end(); });
    runningApps = std::move(apps);
}

void VoiceControls::save() const {
    writeVoiceControl(settingsFile, [&](auto& out) {
        out << microphone << ' ' << volume << ' ' << replyDelayMs << ' ' << bufferReply << ' '
            << muteMicrophone << ' ' << muteVoice << ' ' << talkMode << ' ' << talkShortcut.key << ' ' << muteShortcut.key
            << ' ' << replyTransitionPreset << ' ' << transitionMotion << ' ' << microphoneOverlay
            << ' ' << fishModel << ' ' << fishQuality << ' ' << fishSpeed << ' ' << fishVoiceReference
            << ' ' << waitForLoopEnd << ' ' << emotions << ' ' << animationControl << ' ' << screenAccess << ' ' << clipboardAccess
            << ' ' << talkShortcut.modifiers << ' ' << muteShortcut.modifiers << ' ' << speechModel << '\n';
    });
    writeVoiceControl(settingsFile.parent_path() / "system-audio.cfg", [&](auto& out) {
        out << systemAudioMode << ' ' << systemAudioShortcut.key << ' ' << systemAudioShortcut.modifiers << '\n';
    });
    writeVoiceControl(settingsFile.parent_path() / "dictation.cfg", [&](auto& out) {
        out << dictationMode << ' ' << dictationShortcut.key << ' ' << dictationShortcut.modifiers << '\n';
    });
    writeSwitch(settingsFile.parent_path() / "thinking-pose.txt", animateReplies);
}

void VoiceControls::applyCharacterVoice(const CharacterVoice& settings) {
    auto previous = static_cast<const CharacterVoice&>(*this);
    own() = settings.own();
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
    std::ifstream dictation(settingsFile.parent_path() / "dictation-available.txt");
    if (int available{}; dictation >> available) dictationAvailable = available == 1;
    if (dictationLearning) {
        std::ifstream question(settingsFile.parent_path() / "dictation-question.txt");
        std::string id, heard, correct;
        if (std::getline(question, id, '\t') && id != dictationQuestionId_ && std::getline(question, heard, '\t') &&
            std::getline(question, correct) && !question.eof()) {
            dictationQuestionId_ = std::move(id);
            dictationQuestion = DictationWord{trimmed(heard), trimmed(correct)};
        }
    }
    std::ifstream file(settingsFile.parent_path() / "status.txt");
    std::string state;
    if (std::getline(file, state) && !state.empty()) status_ = std::move(state);
    // She asks for an animation by writing "<id> <clip name>". Each id is handled once.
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

void VoiceControls::recordComputerAudio(bool on) const {
    if (!replaceDictationFile(settingsFile.parent_path() / "talk.txt", on ? "1 0 1" : "0"))
        std::cerr << "Could not switch to the computer's audio\n";
}

void VoiceControls::acknowledgeCapture(std::uint64_t id) const {
    writeVoiceControl(settingsFile.parent_path() / "capture-ack.txt", [&](auto& out) { out << id << '\n'; });
}

void VoiceControls::sendMessage(std::string_view text) const {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    if (text.empty()) return;
    const auto directory = settingsFile.parent_path() / "studio-messages";
    std::filesystem::create_directories(directory);
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    char name[48];
    std::snprintf(name, sizeof(name), "%020lld.txt", static_cast<long long>(stamp));
    writeVoiceControl(directory / name, [&](auto& out) { out << text << '\n'; });
}

void VoiceControls::stopReply() { stoppingUntil_ = glfwGetTime() + 0.25; }

bool VoiceControls::thinking() const {
    const auto* status = replyStatus(status_);
    return status && status->thinking;
}

bool VoiceControls::replyInProgress() const { return replyStatus(status_) != nullptr; }

std::string_view VoiceControls::thoughtBubbleText() const {
    const auto* status = replyStatus(status_);
    return status ? status->bubble : std::string_view{};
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
#if defined(_WIN32) || defined(__APPLE__)
        if (live) return DesktopOverlay::globalShortcutDown(binding);
#endif
        return !live && focused && shortcutDown(binding, [window](int key) {
            return glfwGetKey(window, key) == GLFW_PRESS;
        });
    };
    const bool talkDown = talkMode != 0 && keyDown(talkShortcut);
    const bool muteDown = keyDown(muteShortcut);
    const bool systemAudioDown = keyDown(systemAudioShortcut);
    const bool talkChanged = previousMode_ != talkMode || previousTalkShortcut_ != talkShortcut;
    const bool systemAudioChanged =
        previousSystemAudioMode_ != systemAudioMode || previousSystemAudioShortcut_ != systemAudioShortcut;
    const bool toggleMute = muteDown && !muteDown_ && muteShortcut == previousMuteShortcut_;
    if (talkChanged || muteMicrophone || talkMode == 0) talkActive_ = false;
    else if (talkMode == 1) talkActive_ = talkDown;
    else if (talkDown && !talkDown_) talkActive_ = !talkActive_;
    if (systemAudioChanged || systemAudioShortcut.key == GLFW_KEY_UNKNOWN) systemAudioActive_ = false;
    else if (systemAudioMode == 0) systemAudioActive_ = systemAudioDown;
    else if (systemAudioDown && !systemAudioDown_) systemAudioActive_ = !systemAudioActive_;
    const bool cornerManual = !systemAudioActive_ && talkMode == 0 && cornerListening.has_value();
    const bool stopping = glfwGetTime() < stoppingUntil_;
    const bool recording = systemAudioActive_ || stopping || (!muteMicrophone && (talkActive_ || cornerListening.value_or(false)));
    if (recording != publishedTalk_ || cornerManual != publishedCornerManual_ || systemAudioActive_ != publishedSystemAudio_) {
        writeVoiceControl(settingsFile.parent_path() / "talk.txt", [&](auto& out) {
            out << recording;
            if (systemAudioActive_) out << " 0 1";
            else if (cornerManual) out << " 1";
            out << '\n';
        });
        if (recording && !publishedTalk_) talkStarted_ = true;
        publishedTalk_ = recording;
        publishedCornerManual_ = cornerManual;
        publishedSystemAudio_ = systemAudioActive_;
    }
    talkDown_ = talkDown;
    muteDown_ = muteDown;
    systemAudioDown_ = systemAudioDown;
    previousMode_ = talkMode;
    previousSystemAudioMode_ = systemAudioMode;
    previousTalkShortcut_ = talkShortcut;
    previousMuteShortcut_ = muteShortcut;
    previousSystemAudioShortcut_ = systemAudioShortcut;
    if (toggleMute) {
        muteVoice = !muteVoice;
        save();
    }
}

} // namespace waifu
