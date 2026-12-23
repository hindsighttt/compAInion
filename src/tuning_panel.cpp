#include "tuning_panel.hpp"

#include "avatar.hpp"
#include "studio_ui/bui.hpp"
#include "studio_ui/settings_panel.hpp"
#include "render_settings.hpp"
#include "render_settings_fields.hpp"
#include "renderer.hpp"
#ifdef _WIN32
#include "desktop_overlay.hpp"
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

#ifdef _WIN32
// "Start with Windows" is the standard per-user sign-in entry. It runs "compAInion.exe --startup", which
// opens the voice session straight into Live.
constexpr const wchar_t* startupKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* startupValue = L"compAInion";
// The entry's name before the project was renamed; moved to startupValue when found.
constexpr const wchar_t* legacyStartupValue = L"WaifuAI";

std::wstring startupCommand() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return L"\"" + path + L"\" --startup";
}

bool startupRegistered(bool refresh) {
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, startupKey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    std::wstring value(2048, L'\0');
    DWORD size = static_cast<DWORD>(value.size() * sizeof(wchar_t)), type{};
    const bool present = RegQueryValueExW(key, startupValue, nullptr, &type,
                                          reinterpret_cast<BYTE*>(value.data()), &size) == ERROR_SUCCESS && type == REG_SZ;
    if (!present) {
        size = static_cast<DWORD>(value.size() * sizeof(wchar_t));
        if (RegQueryValueExW(key, legacyStartupValue, nullptr, &type, reinterpret_cast<BYTE*>(value.data()), &size) ==
                ERROR_SUCCESS && type == REG_SZ) {
            // Registered under the old name: register under the new one, pointing at this executable.
            const auto command = startupCommand();
            if (RegSetValueExW(key, startupValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                               static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS)
                RegDeleteValueW(key, legacyStartupValue);
            RegCloseKey(key);
            return true;
        }
    }
    if (present) {
        value.resize(size / sizeof(wchar_t));
        while (!value.empty() && value.back() == L'\0') value.pop_back();
        // Moved or rebuilt in another folder: point the entry at this copy.
        if (refresh && value != startupCommand()) {
            const auto command = startupCommand();
            RegSetValueExW(key, startupValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                           static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
        }
    }
    RegCloseKey(key);
    return present;
}

void setStartupRegistered(bool enabled) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, startupKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        throw std::runtime_error("Could not update the Windows startup list");
    LONG result = ERROR_SUCCESS;
    if (enabled) {
        const auto command = startupCommand();
        result = RegSetValueExW(key, startupValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                                static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        result = RegDeleteValueW(key, startupValue);
        if (result == ERROR_FILE_NOT_FOUND) result = ERROR_SUCCESS;
        RegDeleteValueW(key, legacyStartupValue);
    }
    RegCloseKey(key);
    if (result != ERROR_SUCCESS) throw std::runtime_error("Could not update the Windows startup list");
}
#endif

std::string trimmed(std::string_view text) {
    const auto space = [](unsigned char ch) { return ch <= ' '; };
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
    return std::string(text);
}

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

// The core-only GL loader omits these optional driver query tokens.
constexpr GLenum dedicatedVideoMemory = 0x9047; // GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX
constexpr GLenum freeVideoMemory = 0x9049;      // GL_GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX
constexpr GLenum freeTextureMemory = 0x87FC;   // GL_TEXTURE_FREE_MEMORY_ATI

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
    int recognizer;
    if (settings >> recognizer && recognizer == 1) speechModel = 1;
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
    std::ifstream backgroundMode(directory / "background-control.txt");
    std::string backgroundText;
    backgroundControl = backgroundMode >> backgroundText && backgroundText == "on";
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
    std::ifstream gestures(directory / "speech-gestures.txt");
    std::string gestureMode;
    speechGestures = gestures >> gestureMode && gestureMode == "on";
    std::ifstream transcript(directory / "show-transcript.txt");
    std::string transcriptMode;
    showTranscript = transcript >> transcriptMode && transcriptMode == "on";
    std::ifstream learning(directory / "dictation-learning.txt");
    std::string learningMode;
    dictationLearning = learning >> learningMode && learningMode == "on";
    dictationWords = readDictationWords(directory / "dictation-words.txt");
    std::ifstream question(directory / "dictation-question.txt");
    question >> dictationQuestionId_; // Left over from an earlier session.
    std::ifstream speechGpu(directory / "speech-gpu.txt");
    std::string speechGpuMode;
    speechOnGpu = speechGpu >> speechGpuMode && speechGpuMode == "on";
    std::ifstream thinkingPose(directory / "thinking-pose.txt");
    std::string thinkingMode;
    if (thinkingPose >> thinkingMode) animateReplies = thinkingMode != "off";
    std::ifstream holding(directory / "hold-gestures.txt");
    std::string holdMode;
    holdGestures = holding >> holdMode && holdMode == "on";
    std::ifstream ducking(directory / "duck-apps.txt");
    std::string duckMode;
    int amount = 75;
    duckApps = ducking >> duckMode && duckMode == "on";
    if (ducking >> amount) duckAmount = std::clamp(amount, 0, 100);
    std::ifstream mcp(directory / "mcp-enabled.txt");
    std::string mcpMode;
    mcpEnabled = mcp >> mcpMode && mcpMode == "on";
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
#ifdef _WIN32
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
    writeVoiceControl(settingsFile.parent_path() / "mcp-enabled.txt", [&](auto& out) {
        out << (enabled ? "on" : "off") << '\n';
    });
    mcpEnabled = enabled;
}

std::filesystem::path VoiceControls::mcpConfigPath() const {
    if (const char* override = std::getenv("WAIFU_MCP_CONFIG"); override && *override) return override;
    if (const char* local = std::getenv("LOCALAPPDATA"); local && *local) return std::filesystem::path(local) / "WaifuAI" / "mcp.json";
    return settingsFile.parent_path() / "mcp.json";
}

// The chat process writes one tab-separated row per configured server: name, state, tools, enabled, auto, message.
void VoiceControls::refreshMcp(double now) {
    if (now < nextMcpRead_) return;
    nextMcpRead_ = now + 1.0;
    std::ifstream in(settingsFile.parent_path() / "mcp-status.txt");
    std::vector<McpServer> rows;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> fields;
        std::size_t start = 0;
        for (;;) {
            const auto tab = line.find('\t', start);
            fields.push_back(line.substr(start, tab == std::string::npos ? tab : tab - start));
            if (tab == std::string::npos) break;
            start = tab + 1;
        }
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
        if (!line.empty() && line.back() == '') line.pop_back();
        std::vector<std::string> fields;
        std::size_t start = 0;
        for (;;) {
            const auto tab = line.find('	', start);
            fields.push_back(line.substr(start, tab == std::string::npos ? tab : tab - start));
            if (tab == std::string::npos) break;
            start = tab + 1;
        }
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

void VoiceControls::setShowTranscript(bool enabled) {
    writeVoiceControl(settingsFile.parent_path() / "show-transcript.txt", [&](auto& out) {
        out << (enabled ? "on" : "off") << '\n';
    });
    showTranscript = enabled;
}

void VoiceControls::setDictationLearning(bool enabled) {
    writeVoiceControl(settingsFile.parent_path() / "dictation-learning.txt", [&](auto& out) {
        out << (enabled ? "on" : "off") << '\n';
    });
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
    writeVoiceControl(settingsFile.parent_path() / "speech-gpu.txt", [&](auto& out) {
        out << (enabled ? "on" : "off") << '\n';
    });
    speechOnGpu = enabled;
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

void VoiceControls::setBackgroundControl(bool enabled) {
    writeVoiceControl(settingsFile.parent_path() / "background-control.txt", [&](auto& out) {
        out << (enabled ? "on" : "off") << '\n';
    });
    backgroundControl = enabled;
}

void VoiceControls::setBackgroundAnyApp(bool enabled) {
    writeVoiceControl(settingsFile.parent_path() / "background-any-app.txt", [&](auto& out) {
        out << (enabled ? "on" : "off") << '\n';
    });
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
#ifdef _WIN32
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
    writeVoiceControl(settingsFile.parent_path() / "thinking-pose.txt", [&](auto& out) {
        out << (animateReplies ? "on" : "off") << '\n';
    });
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
    const bool recording = systemAudioActive_ || (!muteMicrophone && (talkActive_ || cornerListening.value_or(false)));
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
        themeFile_ = layoutFile.parent_path() / "studio-theme.cfg";
        viewOptionsFile_ = layoutFile.parent_path() / "studio-view.cfg";
    }
    auto& io = ImGui::GetIO();
    io.IniFilename = layoutFilename_.empty() ? nullptr : layoutFilename_.c_str();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_DockingEnable;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    bui::setup(1.0f);
    loadTheme();
    loadViewOptions();
#ifdef _WIN32
    // Keeps the sign-in entry pointing at this executable, and moves one saved under the old project name.
    startWithWindows_ = startupRegistered(true);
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
#ifdef _WIN32
    if (promptCardTexture_) glDeleteTextures(1, &promptCardTexture_);
#endif
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
}

void TuningPanel::loadTheme() {
    theme_ = bui::themePreset(0);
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
    if (theme_.preset == 0 || theme_.preset == 1) theme_ = bui::themePreset(theme_.preset);
    bui::applyTheme(theme_);
}

void TuningPanel::saveTheme() {
    if (theme_.preset == 2) customTheme_ = theme_;
    if (themeFile_.empty()) return;
    try {
        writeVoiceControl(themeFile_, [&](auto& out) {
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
        writeVoiceControl(viewOptionsFile_, [&](auto& out) {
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
        shortcutRowClicked_ = true;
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
        status_ = chord == pasteShortcut ? "Ctrl+V is used to paste your words. Choose another shortcut."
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
#ifdef _WIN32
    conflicts.push_back(desktopPresentation_.peek);
    conflicts.push_back(desktopPresentation_.openStudio);
#endif
    return conflicts;
}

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
            rescaleLayout(ratio);
            ImGui::ScaleWindowsInViewport(static_cast<ImGuiViewportP*>(ImGui::GetMainViewport()), ratio);
        }
        uiScale_ = scale;
        bui::setScale(scale);
    }
    ImGui::NewFrame();

    const auto size = ImGui::GetIO().DisplaySize;
    viewport_ = {0, 0, static_cast<int>(size.x), static_cast<int>(size.y)};
    timelineVisible_ = visible_ && playbackVisible_ && hasClips;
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

#ifdef _WIN32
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
    writeVoiceControl(desktopSettingsFile_.parent_path() / "desktop-look-shared.txt",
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
        const bool vsync = settings.vsync; // Not a rendering setting to the user, so it stays as it is.
        settings = loadRenderSettings(settingsFile_, settingsOptional_);
        settings.vsync = vsync;
        status_ = "Reloaded rendering settings";
    } catch (const std::exception& error) {
        status_ = error.what();
    }
}

} // namespace waifu
