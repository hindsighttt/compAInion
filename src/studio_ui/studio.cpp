// The Studio interface: a Blender-style workspace drawn with Dear ImGui through the bui widgets. Every control
// here reads and writes the same state the previous Studio panels did (render settings, voice controls,
// characters, desktop presentation, shortcuts), so main.cpp keeps using TuningPanel's API unchanged.

#define IMGUI_DEFINE_MATH_OPERATORS
#include "tuning_panel.hpp"

#include "avatar.hpp"
#include "bui.hpp"
#include "render_settings.hpp"
#include "render_settings_fields.hpp"
#include "renderer.hpp"
#include "settings_panel.hpp"
#ifdef _WIN32
#include "desktop_overlay.hpp"
#include "window_frame.hpp"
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
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace waifu {

namespace {

using bui::Icon;
using bui::px;
namespace theme = bui::theme;

constexpr const char* workspaceNames[]{"Layout", "Look Dev", "Animation", "Companion"};
constexpr const char* viewNames[]{"Final", "Ambient Occlusion", "View Normals", "Scene Depth", "Shadow Depth"};
constexpr Icon viewIcons[]{Icon::ViewFinal, Icon::ViewAO, Icon::ViewNormals, Icon::ViewDepth, Icon::ViewShadow};
constexpr const char* viewTips[]{"Final\nThe finished toon render.", "Ambient Occlusion\nShow the AO pass only.",
                                 "View Normals\nShow surface normals.", "Scene Depth\nShow the depth buffer.",
                                 "Shadow Depth\nShow the key light's shadow map."};

enum Tab { TabRender, TabLighting, TabLook, TabCharacter, TabVoice, TabMicrophone, TabAnimation, TabDesktop,
           TabAppearance, TabShortcuts, TabDiagnostics, TabCount };
struct TabInfo {
    const char* name;
    Icon icon;
    std::uint32_t tint;
    bool groupEnd;
};
static_assert(TabDesktop == SettingsUi::desktopTab);
constexpr TabInfo tabs[]{
    {"Render", Icon::Render, theme::iconScene, false},
    {"Lighting", Icon::Sun, theme::iconFolder, false},
    {"Toon Style", Icon::Look, theme::iconShading, true},
    {"Personality", Icon::Personality, theme::iconObject, false},
    {"Voice", Icon::Voice, theme::iconData, false},
    {"Microphone", Icon::Microphone, theme::iconData, true},
    {"Animation", Icon::Animation, theme::iconModifier, true},
    {"Desktop", Icon::Desktop, theme::iconScene, false},
    {"Appearance", Icon::Gear, theme::iconShading, false},
    {"Shortcuts", Icon::Keyboard, theme::iconScene, true},
    {"Diagnostics", Icon::Diagnostics, theme::iconScene, false},
};

enum class Kind { Properties, Timeline, ClipLibrary, TextEditor };
struct Area {
    const char* name;
    Kind kind;
};

// Each workspace has its own dock layout. The viewport is the empty central node: the OpenGL render fills it and
// camera input passes through it.
const std::array<std::vector<Area>, 4> workspaceAreas{{
    {{"Properties##layout", Kind::Properties}, {"Timeline##layout", Kind::Timeline}},
    {{"Properties##lookdev", Kind::Properties}},
    {{"Clips##anim", Kind::ClipLibrary}, {"Properties##anim", Kind::Properties}, {"Timeline##anim", Kind::Timeline}},
    {{"Text##companion", Kind::TextEditor}, {"Properties##companion", Kind::Properties}},
}};

ImGuiID dockId(int workspace) { return ImHashStr(workspaceNames[workspace], 0, ImHashStr("WaifuAI Studio workspace")); }

constexpr auto dockFlags = ImGuiDockNodeFlags_PassthruCentralNode | ImGuiDockNodeFlags_NoDockingOverCentralNode;

float titleBarHeight() { return px(30); }
float topBarHeight() { return px(34); }
float statusBarHeight() { return px(22); }

void scaleDockSplits(ImGuiDockNode* node, float ratio) {
    if (!node) return;
    node->SizeRef.x *= ratio;
    node->SizeRef.y *= ratio;
    for (auto* child : node->ChildNodes) scaleDockSplits(child, ratio);
}

std::string titleCase(std::string_view key) {
    std::string out;
    std::string word;
    const auto flush = [&]() {
        if (word.empty()) return;
        if (word == "fxaa" || word == "msaa" || word == "ao") {
            for (auto& ch : word) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        } else {
            word[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(word[0])));
        }
        if (!out.empty()) out += ' ';
        out += word;
        word.clear();
    };
    for (char ch : key) {
        if (ch == '_') flush();
        else word += ch;
    }
    flush();
    return out;
}

struct Subpanel {
    const char* name = nullptr;
    const char* prefix = nullptr;
    bool* toggle = nullptr;
};

Subpanel subpanelFor(std::string_view key, RenderSettings& s) {
    const auto starts = [&](std::string_view prefix) { return key.substr(0, prefix.size()) == prefix; };
    if (starts("lighting.toon")) return {"Toon Shading", "toon_", &s.lighting.toon};
    if (starts("lighting.ambient")) return {"Ambient", "ambient_", nullptr};
    if (starts("lighting.key")) return {"Key Light", "key_", nullptr};
    if (starts("lighting.fill")) return {"Fill Light", "fill_", nullptr};
    if (starts("lighting.")) return {"Exposure & Background", nullptr, nullptr};
    if (starts("style.palette")) return {"Palette", "palette_", nullptr};
    if (starts("style.toon_specular")) return {"Highlights", "toon_", nullptr};
    if (starts("style.outline")) return {"Outline", "outline_", &s.style.outline};
    if (starts("style.rim")) return {"Rim Light", "rim_", &s.style.rim};
    if (starts("style.")) return {"Shading", nullptr, nullptr};
    if (starts("cloth.collider")) return {"Colliders", "collider_", nullptr};
    if (starts("cloth.hair_")) return {"Hair", "hair_", nullptr};
    if (starts("cloth.skirt_")) return {"Skirt", "skirt_", nullptr};
    if (starts("cloth.tail_")) return {"Tail", "tail_", nullptr};
    if (starts("cloth.accessory_")) return {"Accessories", "accessory_", nullptr};
    return {};
}

bool* sectionToggle(std::string_view name, RenderSettings& s) {
    if (name == "Lighting") return &s.lighting.enabled;
    if (name == "Ambient occlusion") return &s.ao.enabled;
    if (name == "Shadows") return &s.shadows.enabled;
    if (name == "Floor") return &s.floor.enabled;
    if (name == "Hair motion") return &s.hair.enabled;
    if (name == "Cloth physics") return &s.hair.cloth.enabled;
    return nullptr;
}

// Draws RenderSettings sections through the same visitor the settings file is saved with, so every setting,
// range and label is the real one. Sections become panels, and related keys are grouped into subpanels.
void renderSettingsPanels(RenderSettings& settings, std::initializer_list<std::string_view> wanted) {
    bool inSection = false, runSection = false, inSub = false, runSub = false;
    std::string currentSub;
    const char* subPrefix = nullptr;
    const auto closeSub = [&]() {
        if (inSub) bui::endPanel();
        inSub = runSub = false;
        currentSub.clear();
        subPrefix = nullptr;
    };
    const auto closeSection = [&]() {
        closeSub();
        if (inSection) bui::endPanel();
        inSection = runSection = false;
    };
    const auto section = [&](const char* name) {
        closeSection();
        const std::string_view title(name);
        if (std::find(wanted.begin(), wanted.end(), title) == wanted.end()) return;
        std::string display = titleCase(std::string(title));
        if (title == "Ambient occlusion") display = "Ambient Occlusion";
        if (title == "Anti-aliasing") display = "Anti-Aliasing";
        if (title == "Floor") display = "Floor & Contact Shadow";
        if (title == "Style") display = "Toon Style";
        if (title == "Hair motion") display = "Hair Motion";
        if (title == "Cloth physics") display = "Cloth & Hair Physics";
        inSection = true;
        runSection = bui::beginPanel(display.c_str(), true, sectionToggle(title, settings));
    };
    // Returns the label to draw, or empty when the key is skipped.
    const auto prepare = [&](const char* key, bool isToggle) -> std::string {
        if (!inSection || !runSection) return {};
        const std::string_view k(key);
        if (isToggle && (k == "lighting.enabled" || k == "lighting.toon" || k == "ao.enabled" || k == "shadows.enabled" ||
                         k == "floor.enabled" || k == "hair.enabled" || k == "cloth.enabled" || k == "style.outline" ||
                         k == "style.rim"))
            return {};
        const Subpanel sub = subpanelFor(k, settings);
        const std::string subName = sub.name ? sub.name : "";
        if (subName != currentSub) {
            closeSub();
            if (sub.name) {
                currentSub = subName;
                subPrefix = sub.prefix;
                inSub = true;
                runSub = bui::beginPanel(sub.name, sub.toggle == nullptr || *sub.toggle, sub.toggle);
            }
        }
        if (inSub && !runSub) return {};
        std::string_view name = k.substr(k.find('.') + 1);
        if (subPrefix && name.substr(0, std::strlen(subPrefix)) == subPrefix) name.remove_prefix(std::strlen(subPrefix));
        if (name == "max_bend_degrees") return "Max Bend";
        if (name == "preview_degrees") return "Preview Sway";
        if (name == "preview_head_sway") return "Preview Head Sway";
        if (name == "frequency_hz") return "Frequency";
        if (name == "damping_ratio") return "Damping";
        return titleCase(name);
    };
    const auto number = [&](const char* key, auto& value, auto minimum, auto maximum) {
        const std::string label = prepare(key, false);
        if (label.empty()) return;
        ImGui::PushID(key);
        if constexpr (std::is_same_v<std::remove_reference_t<decltype(value)>, int>) {
            bui::propInt(label.c_str(), &value, minimum, maximum, "%d", true);
        } else {
            const std::string_view k(key);
            const bool factor = minimum >= 0.0f && maximum <= 1.0f;
            const char* format = maximum <= 0.1f ? "%.5f" : "%.3f";
            if (k.find("degrees") != std::string_view::npos) format = "%.1f°";
            else if (k == "lighting.exposure") format = "%+.2f EV";
            else if (k == "hair.frequency_hz") format = "%.2f Hz";
            bui::propFloat(label.c_str(), &value, minimum, maximum, format, factor);
        }
        ImGui::PopID();
    };
    const auto flag = [&](const char* key, bool& value) {
        const std::string label = prepare(key, true);
        if (label.empty() || std::string_view(key) == "display.vsync") return;
        ImGui::PushID(key);
        bui::propCheck(label.c_str(), &value);
        ImGui::PopID();
    };
    const auto vector = [&](const char* key, glm::vec3& value, bool direction = false) {
        const std::string label = prepare(key, false);
        if (label.empty()) return;
        ImGui::PushID(key);
        if (direction) {
            auto edited = value;
            if (bui::propVector(label.c_str(), glm::value_ptr(edited), 0.01f, "%.3f") && glm::dot(edited, edited) > 1e-8f)
                value = edited;
        } else {
            bui::propColor(label.c_str(), glm::value_ptr(value));
        }
        ImGui::PopID();
    };
    const auto choices = [&](const char* key, int& value, const auto& values) {
        const std::string label = prepare(key, false);
        if (label.empty()) return;
        std::vector<std::string> names;
        std::vector<const char*> pointers;
        int index = 0;
        for (std::size_t i = 0; i < values.size(); ++i) {
            const int v = values[i];
            if (v == value) index = static_cast<int>(i);
            names.push_back(v == 0 ? std::string("Off") : std::to_string(v));
        }
        for (const auto& n : names) pointers.push_back(n.c_str());
        ImGui::PushID(key);
        if (bui::propEnum(label.c_str(), &index, pointers.data(), static_cast<int>(pointers.size()))) value = values[index];
        ImGui::PopID();
    };
    visitRenderSettings(settings, section, number, flag, vector, choices);
    closeSection();
}

} // namespace

struct StudioUi {
    // ----- Small helpers -------------------------------------------------------------------------
    static bool clipIsFacial(const Avatar& avatar, std::size_t index) {
        return avatar.clipName(index).find("_Facial_") != std::string_view::npos;
    }

    static void saveVoice(TuningPanel& t) {
        if (!t.frame_.voice) return;
        try {
            t.frame_.voice->save();
        } catch (const std::exception& error) {
            t.status_ = error.what();
        }
    }

    template<class Action>
    static void guarded(TuningPanel& t, Action&& action) {
        try {
            action();
        } catch (const std::exception& error) {
            t.status_ = error.what();
        }
    }

    static std::string bindingName(const TuningPanel& t, StudioAction action) {
        return shortcutName(t.desktopPresentation_.studio[static_cast<std::size_t>(action)]);
    }

    static void areaTitle(Icon icon, const char* title) {
        auto* list = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        bui::drawIcon(list, icon, at + ImVec2(px(10), px(11)), px(14), bui::color(theme::text, 0.9f));
        list->AddText(at + ImVec2(px(24), px(3)), bui::color(theme::text, 0.9f), title);
        ImGui::Dummy({px(24) + ImGui::CalcTextSize(title).x + px(8), px(22)});
    }

    static void alignRight(float width) {
        const float right = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - px(6);
        const float x = right - width;
        if (x > ImGui::GetCursorScreenPos().x) {
            ImGui::SetCursorScreenPos({x, ImGui::GetCursorScreenPos().y});
            ImGui::Dummy({0, 0}); // Submit an item so ImGui accepts the moved cursor.
            ImGui::SameLine(0, 0);
        }
    }

    static void report(TuningPanel& t, const std::string& message) { t.status_ = message; }

    // ----- Characters, saving and reloading --------------------------------------------------------
    static void requestSave(TuningPanel& t) {
        guarded(t, [&] {
            if (t.activeCharacter_.empty()) {
                saveRenderSettings(t.settingsFile_, *t.frame_.settings);
                t.status_ = "Saved rendering settings";
            } else {
                t.characterRequest_ = CharacterRequest{CharacterAction::Save, t.activeCharacter_, {}, {}};
            }
        });
    }

    static void requestReload(TuningPanel& t) {
        if (t.activeCharacter_.empty()) t.reload(*t.frame_.settings);
        else t.characterRenderReload_ = true;
    }

    static void openSaveAs(TuningPanel& t) { t.saveAsOpen_ = true; }

    static void openCharacter(TuningPanel& t, const std::string& id) {
        if (id != t.activeCharacter_) t.characterRequest_ = CharacterRequest{CharacterAction::Open, id, {}, {}};
    }

    static void saveAsModal(TuningPanel& t) {
        if (t.saveAsOpen_) {
            t.saveAsOpen_ = false;
            t.characterNameDraft_.fill('\0');
            t.characterPromptDraft_.fill('\0');
            t.characterCreateError_.clear();
            ImGui::OpenPopup("Save as character");
        }
        const auto screen = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
        ImGui::SetNextWindowSize({std::min(screen.x - px(24), px(540)), 0.0f}, ImGuiCond_Appearing);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {px(14), px(12)});
        const bool open = ImGui::BeginPopupModal("Save as character", nullptr,
                                                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar);
        ImGui::PopStyleVar();
        if (!open) return;
        if (std::exchange(t.characterCreated_, false)) {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        ImGui::TextUnformatted("Save as character");
        ImGui::Spacing();
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##name", "Character name", t.characterNameDraft_.data(), t.characterNameDraft_.size());
        ImGui::TextDisabled("Personality prompt");
        ImGui::PushFont(bui::mono(), 0.0f);
        ImGui::InputTextMultiline("##personality", t.characterPromptDraft_.data(), t.characterPromptDraft_.size(),
                                  {ImGui::GetContentRegionAvail().x, std::clamp(screen.y - px(260), px(74), px(230))},
                                  ImGuiInputTextFlags_WordWrap);
        ImGui::PopFont();
        if (!t.characterCreateError_.empty()) ImGui::TextWrapped("%s", t.characterCreateError_.c_str());
        ImGui::Spacing();
        if (bui::button("Save", {px(80), 0}, true)) {
            t.characterRequest_ = CharacterRequest{CharacterAction::Create, {}, t.characterNameDraft_.data(),
                                                   t.characterPromptDraft_.data()};
        }
        ImGui::SameLine();
        if (bui::button("Cancel", {px(80), 0})) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ----- Personality prompt ------------------------------------------------------------------------
    static void ensurePersonality(TuningPanel& t) {
        if (t.systemPromptFile_.empty()) {
            t.personalityLoadedFor_.clear();
            return;
        }
        if (t.personalityLoadedFor_ != t.systemPromptFile_) {
            t.loadSystemPromptDraft();
            t.personalityLoadedFor_ = t.systemPromptFile_;
        }
    }

    static void savePersonality(TuningPanel& t) {
        guarded(t, [&] {
            t.saveSystemPromptDraft();
            // The file is now what the draft says, so remember it as the unedited copy.
            t.systemPromptOriginal_ = std::string(t.systemPromptDraft_.data());
            t.systemPromptError_.clear();
            t.status_ = "Personality saved. It takes effect on the next chat turn.";
        });
        if (t.status_ != "Personality saved. It takes effect on the next chat turn.") t.systemPromptError_ = t.status_;
    }

    static bool personalityEdited(const TuningPanel& t) {
        return std::string_view(t.systemPromptDraft_.data()) != t.systemPromptOriginal_.value_or(std::string{});
    }

    // ----- Shortcut recording -------------------------------------------------------------------------
    // One shortcut row. Click it, press the new combination, and it is applied if it is valid and unused.
    static bool shortcutRow(TuningPanel& t, int id, const char* label, Shortcut& binding,
                            std::span<const Shortcut> conflicts, bool optional = false) {
        const std::string text = t.recordingId_ == id ? "Press a key or chord..." : TuningPanel::bindingText(binding);
        ImGui::PushID(id + 1000);
        const bool clicked = bui::propShortcut(label, text.c_str(), t.recordingId_ == id);
        bool changed = t.recordShortcut(id, label, binding, conflicts, optional, clicked);
        if (optional && binding.key != GLFW_KEY_UNKNOWN && t.recordingId_ != id) {
            int pressed = -1;
            ImGui::PushID("clear");
            if (bui::propButtons("Clear Shortcut", nullptr, nullptr, &pressed) && pressed == 0) {
                binding = {};
                changed = true;
            }
            ImGui::PopID();
        }
        ImGui::PopID();
        return changed;
    }

    // ----- Properties tabs ---------------------------------------------------------------------------
    static void tabRender(TuningPanel& t) {
        auto& s = *t.frame_.settings;
        if (bui::beginPanel("Preview", true, nullptr)) {
            int view = static_cast<int>(*t.frame_.view);
            if (bui::propEnum("Render Pass", &view, viewNames, 5)) *t.frame_.view = static_cast<RenderView>(view);
            bui::hint("Show an intermediate render pass instead of the final image.");
            if (!t.presetDirectory_.empty()) {
                static constexpr const char* presets[]{"Custom", "Cissia Web Toon (01:58:26)", "Cissia Studio Toon (02:10:36)"};
                static constexpr const char* files[]{"", "cissia-render.cfg", "cissia-studio-render.cfg"};
                int preset = 0;
                if (bui::propEnum("Preset", &preset, presets, 3) && preset > 0) {
                    guarded(t, [&] {
                        auto loaded = loadRenderSettings(t.presetDirectory_ / files[preset]);
                        loaded.vsync = s.vsync;
                        s = loaded;
                        *t.frame_.view = RenderView::Final;
                        t.status_ = std::string("Applied ") + presets[preset];
                    });
                }
            }
            bui::propCheck("VSync", &s.vsync);
            int pressed = -1;
            if (bui::propButtons("Save", "Reload", "Reset Defaults", &pressed)) {
                if (pressed == 0) requestSave(t);
                if (pressed == 1) requestReload(t);
                if (pressed == 2) {
                    const bool vsync = s.vsync;
                    s = RenderSettings{};
                    s.vsync = vsync;
                    *t.frame_.view = RenderView::Final;
                    t.status_ = "Restored defaults";
                }
            }
            bui::hint("Save writes the rendering settings to disk. Reload discards unsaved changes.");
        }
        bui::endPanel();
        renderSettingsPanels(s, {"Ambient occlusion", "Shadows", "Anti-aliasing", "Floor"});
    }

    static void capabilities(TuningPanel& t) {
        auto* voice = t.frame_.voice;
        bool changed = false;
        if (bui::beginPanel("Capabilities", true)) {
            changed |= bui::propCheck("Emotions", &voice->emotions);
            bui::hint("Her voice carries emotion, and her face shows it while she talks.");
            changed |= bui::propCheck("Let her change animations", &voice->animationControl);
            bui::hint("She can sit, sleep, react and so on by picking her own body animation.");
            if (bool value = voice->speechGestures; bui::propCheck("Gestures mid-speech", &value))
                guarded(t, [&] { voice->setSpeechGestures(value); });
            bui::hint("Needs Emotions and Let her change animations. A surprised or shy tag in her reply plays a "
                      "matching gesture when her voice reaches that phrase.");
            if (bool value = voice->holdGestures; bui::propCheck("Hold gestures until done", &value))
                guarded(t, [&] { voice->setHoldGestures(value); });
            bui::hint("A gesture she picks while speaking loops until she stops talking or picks another, then she "
                      "returns to idle. Off: gestures play once and she goes back to idle.");
            if (bool value = voice->duckApps; bui::propCheck("Lower other apps while speaking", &value))
                guarded(t, [&] { voice->setDuckApps(value); });
            bui::hint("Other apps get quieter while she gives her answer, then return to their own volume.");
            ImGui::BeginDisabled(!voice->duckApps);
            if (int amount = voice->duckAmount; bui::propInt("Lower By", &amount, 0, 100, "%d%%") && amount != voice->duckAmount)
                guarded(t, [&] { voice->setDuckAmount(amount); });
            ImGui::EndDisabled();
            changed |= bui::propCheck("Let her see my screen", &voice->screenAccess);
            bui::hint("When you ask, she can check where your cursor is and look at your screen or one window. "
                      "Screenshots are sent to DeepSeek to be described, and are not kept.");
            changed |= bui::propCheck("Let her read my clipboard", &voice->clipboardAccess);
            bui::hint("When you ask, she can read what you copied: text, an image, or files from Explorer. Copied "
                      "images are sent to DeepSeek to be described, and are not kept.");
        }
        bui::endPanel();
        if (changed) saveVoice(t);
        if (voice->desktopPermissionFile.empty()) return;

        if (bui::beginPanel("Desktop Actions", false)) {
            static constexpr const char* modes[]{"Ask Each Time", "Approve Automatically"};
            int mode = voice->desktopPermissions;
            if (bui::propEnum("Permissions", &mode, modes, 2)) guarded(t, [&] { voice->setDesktopPermissions(mode); });
            bui::hint("Whether she asks before editing files, running commands or starting coding agents. "
                      "Remembered for future sessions.");
            if (bool full = voice->fullDiskAccess; bui::propCheck("Let her use my whole computer", &full))
                guarded(t, [&] { voice->setFullDiskAccess(full); });
            bui::hint("Her file tools can open, read and edit files anywhere on this computer, not just the workspace. "
                      "Coding agents stay in the workspace. Approvals follow Permissions. Takes effect immediately.");
            if (voice->fullDiskAccess)
                bui::propNote("Her file tools can read and edit files anywhere on this computer.", theme::warning);
            if (bool on = voice->backgroundControl; bui::propCheck("Let her use apps in the background", &on))
                guarded(t, [&] { voice->setBackgroundControl(on); });
            bui::hint("She can read, click, type and scroll in permitted app windows while you work. "
                      "Approvals follow Permissions. Takes effect immediately.");
            if (voice->backgroundControl) {
                if (bool on = voice->backgroundAnyApp; bui::propCheck("Allow every app", &on))
                    guarded(t, [&] { voice->setBackgroundAnyApp(on); });
                bui::hint("She can use any supported app you open. Turn this off to use your saved app list.");
                bui::propNote("Pages and documents can contain text meant to steer her.", theme::warning);
            }
            if (voice->backgroundControl && !voice->backgroundAnyApp) {
                const auto allowed = voice->backgroundApps;
                for (std::size_t i = 0; i < allowed.size(); ++i) {
                    ImGui::PushID(static_cast<int>(i) + 5000);
                    bui::propInfo("Allowed app", allowed[i].c_str());
                    if (bui::propButtons("Remove")) {
                        guarded(t, [&] {
                            auto apps = voice->backgroundApps;
                            std::erase(apps, allowed[i]);
                            voice->setBackgroundApps(std::move(apps));
                        });
                    }
                    ImGui::PopID();
                }
                if (allowed.empty()) bui::propNote("No apps allowed yet. Open the app, then pick it below.");
                voice->refreshRunningApps(ImGui::GetTime());
                std::vector<const char*> choices{"Choose an open app..."};
                for (const auto& app : voice->runningApps) choices.push_back(app.c_str());
                int choice = 0;
                if (bui::propEnum("Add app", &choice, choices.data(), static_cast<int>(choices.size())) && choice > 0) {
                    const std::string picked = voice->runningApps[static_cast<std::size_t>(choice) - 1];
                    guarded(t, [&] {
                        auto apps = voice->backgroundApps;
                        apps.push_back(picked);
                        voice->setBackgroundApps(std::move(apps));
                    });
                }
            }
        }
        bui::endPanel();

        if (bui::beginPanel("Scheduled Tasks", false)) {
            voice->refreshScheduled(ImGui::GetTime());
            bui::hint("Things she does by herself on a schedule while compAInion is open, then tells you the result "
                      "out loud. Ask her to set one up, for example \"every morning at nine, tell me the news\". "
                      "Pausing or deleting takes effect within a couple of seconds while voice chat is running.");
            const auto tasks = voice->scheduledTasks;
            for (std::size_t i = 0; i < tasks.size(); ++i) {
                ImGui::PushID(static_cast<int>(i) + 7000);
                bui::propInfo(tasks[i].name.c_str(), tasks[i].when.c_str());
                const std::string next = !tasks[i].enabled ? "Paused" : tasks[i].nextRun.empty() ? "Finished" : tasks[i].nextRun;
                bui::propInfo("Next run", next.c_str());
                int pressed = 0;
                if (bui::propButtons(tasks[i].enabled ? "Pause" : "Resume", "Delete", nullptr, &pressed)) {
                    guarded(t, [&] { voice->requestScheduled(pressed == 1 ? "delete" : tasks[i].enabled ? "pause" : "resume", tasks[i].id); });
                }
                ImGui::PopID();
            }
            if (tasks.empty()) bui::propNote("No scheduled tasks yet. Ask her to schedule one by voice.");
        }
        bui::endPanel();

        if (bui::beginPanel("MCP Servers", false)) {
            if (bool on = voice->mcpEnabled; bui::propCheck("Let her use MCP servers", &on))
                guarded(t, [&] { voice->setMcpEnabled(on); });
            bui::hint("Lets her use tools from the MCP servers in her config, and add or remove servers when you ask. "
                      "Each server is a program that runs on this computer, so only add ones you trust. Adding or "
                      "removing always asks you first.");
            voice->refreshMcp(ImGui::GetTime());
            for (std::size_t i = 0; i < voice->mcpServers.size(); ++i) {
                const auto server = voice->mcpServers[i];
                if (server.name.empty() || server.name[0] == '!') continue;
                ImGui::PushID(static_cast<int>(i));
                bool on = server.enabled;
                bool automatic = server.autoApprove;
                if (bui::propCheck(server.name.c_str(), &on)) guarded(t, [&] { voice->setMcpServer(i, on, automatic); });
                const char* label = server.state == "ready" ? "Running" : server.state == "failed" ? "Failed"
                    : server.state == "starting" ? "Starting" : "Off";
                std::string line = label;
                if (server.state == "ready") line += ", " + std::to_string(server.tools) + " tools";
                if (!server.message.empty()) line += ": " + server.message;
                bui::propInfo("Status", line.c_str());
                if (bui::propCheck("Approve calls automatically", &automatic))
                    guarded(t, [&] { voice->setMcpServer(i, on, automatic); });
                ImGui::PopID();
            }
            if (voice->mcpServers.empty()) bui::propNote("No servers yet. Ask her to add one, or edit mcp.json.");
            if (bui::propButtons("Open mcp.json")) {
                guarded(t, [&] {
                    const auto path = voice->mcpConfigPath();
                    std::filesystem::create_directories(path.parent_path());
                    if (!std::filesystem::exists(path)) std::ofstream(path) << "{\n  \"mcpServers\": {}\n}\n";
#ifdef _WIN32
                    ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
                });
            }
        }
        bui::endPanel();
    }

    static void personalityEditor(TuningPanel& t, float height) {
        const float width = ImGui::GetContentRegionAvail().x;
        ImGui::PushFont(bui::mono(), 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {px(8), px(6)});
        ImGui::InputTextMultiline("##prompt", t.systemPromptDraft_.data(), t.systemPromptDraft_.size(), {width, height},
                                  ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_AllowTabInput);
        ImGui::PopStyleVar();
        ImGui::PopFont();
    }

    static void tabCharacter(TuningPanel& t) {
        if (bui::beginPanel("Character", true, nullptr, Icon::Character)) {
            const auto active = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
            if (!t.characters_.empty()) {
                std::vector<const char*> names;
                for (const auto& entry : t.characters_) names.push_back(entry.name.c_str());
                int index = active == t.characters_.end() ? -1 : static_cast<int>(active - t.characters_.begin());
                if (bui::propEnum("Active", &index, names.data(), static_cast<int>(names.size())) && index >= 0)
                    openCharacter(t, t.characters_[static_cast<std::size_t>(index)].id);
            } else {
                bui::propNote("Save a character to switch to it here.");
            }
            bui::propInfo("Model", t.frame_.modelName->c_str());
            int pressed = -1;
            if (active != t.characters_.end()) {
                if (bui::propButtons("Save Character", "Save As New...", nullptr, &pressed)) {
                    if (pressed == 0) requestSave(t);
                    if (pressed == 1) openSaveAs(t);
                }
            } else if (bui::propButtons("Save As New Character...", nullptr, nullptr, &pressed)) {
                openSaveAs(t);
            }
        }
        bui::endPanel();
        if (bui::beginPanel("Personality", true, nullptr, Icon::TextEditor)) {
            if (t.systemPromptFile_.empty()) {
                bui::propNote("Save this model as a character to edit its personality.");
            } else if (!bui::measuring() && !bui::searching()) {
                ensurePersonality(t);
                personalityEditor(t, px(200));
                char count[96];
                std::snprintf(count, sizeof(count), "%zu / %zu bytes%s", std::strlen(t.systemPromptDraft_.data()),
                              personalityByteLimit, personalityEdited(t) ? "  (unsaved changes)" : "");
                bui::propNote(count);
                if (!t.systemPromptError_.empty()) bui::propNote(t.systemPromptError_.c_str(), theme::warning);
                int pressed = -1;
                if (bui::propButtons("Save Personality", "Reload From Disk", nullptr, &pressed)) {
                    if (pressed == 0) savePersonality(t);
                    if (pressed == 1) {
                        t.loadSystemPromptDraft();
                        t.status_ = "Reloaded the personality from disk";
                    }
                }
            } else if (!bui::measuring()) {
                bui::propNote("Personality text is hidden while searching.");
            }
        }
        bui::endPanel();
        if (t.frame_.voice) capabilities(t);
    }

    static void tabVoice(TuningPanel& t) {
        auto* voice = t.frame_.voice;
        bool changed = false;
        if (bui::beginPanel("Fish Audio", true, nullptr, Icon::Voice)) {
            changed |= bui::propEnum("TTS Model", &voice->fishModel, fishModels, IM_ARRAYSIZE(fishModels));
            bui::hint("Paid models use Fish Audio Developer API credits. S2.1 Pro (Free) costs nothing.");
            changed |= bui::propExpand("Quality", &voice->fishQuality, fishQualities, IM_ARRAYSIZE(fishQualities));
            bui::hint("High prioritizes synthesis quality. Balanced and Fast reduce latency.");
            float speed = static_cast<float>(voice->fishSpeed);
            if (bui::propFloat("Speech Speed", &speed, 0.5f, 2.0f, "%.2fx", false)) {
                voice->fishSpeed = std::round(static_cast<double>(speed) * 100.0) / 100.0;
                changed = true;
            }
            bui::hint("Normal speed is 1.0. Fish Audio accepts 0.5 to 2.0.");
            bui::propText("Voice ID", voice->fishVoiceDraft.data(), voice->fishVoiceDraft.size(), "32-character voice ID");
            const std::string_view draft(voice->fishVoiceDraft.data());
            int pressed = -1;
            if (bui::propButtons("Apply Voice ID", "Use Cissia's Voice", nullptr, &pressed)) {
                if (pressed == 0) {
                    if (!validFishVoice(draft)) {
                        t.status_ = "A voice ID is 32 hexadecimal characters.";
                    } else if (draft != voice->fishVoiceReference) {
                        voice->fishVoiceReference = std::string(draft);
                        changed = true;
                        t.status_ = "Applied the voice ID";
                    }
                } else {
                    voice->fishVoiceReference = cissiaFishVoice;
                    voice->fishVoiceDraft.fill('\0');
                    std::ranges::copy(std::string_view(cissiaFishVoice), voice->fishVoiceDraft.begin());
                    changed = true;
                    t.status_ = "Using Cissia's voice";
                }
            }
        }
        bui::endPanel();
        if (bui::beginPanel("Playback", true)) {
            changed |= bui::propInt("Volume", &voice->volume, 0, 100, "%d%%");
            changed |= bui::propCheck("Mute voice", &voice->muteVoice);
            const auto conflicts = t.voiceConflicts(0);
            changed |= shortcutRow(t, 20, "Mute Shortcut", voice->muteShortcut, conflicts, true);
            changed |= bui::propInt("Reply Delay", &voice->replyDelayMs, 0, 3000, "%d ms");
            bui::hint("With full buffering, wait this long after audio is ready. Otherwise, prebuffer this much audio.");
            changed |= bui::propCheck("Buffer full reply", &voice->bufferReply);
            bui::hint("Wait for all audio before speaking to prevent gaps between network chunks.");
        }
        bui::endPanel();
        if (changed) saveVoice(t);
    }

    static void tabMicrophone(TuningPanel& t) {
        auto* voice = t.frame_.voice;
        bool changed = false;
        if (bui::beginPanel("Input", true, nullptr, Icon::Microphone)) {
            std::vector<const char*> names;
            int index = 0;
            for (std::size_t i = 0; i < voice->microphones.size(); ++i) {
                names.push_back(voice->microphones[i].second.c_str());
                if (voice->microphones[i].first == voice->microphone) index = static_cast<int>(i);
            }
            if (bui::propEnum("Device", &index, names.data(), static_cast<int>(names.size()))) {
                voice->microphone = voice->microphones[static_cast<std::size_t>(index)].first;
                changed = true;
            }
            changed |= bui::propCheck("Mute microphone", &voice->muteMicrophone);
#ifdef _WIN32
            changed |= bui::propCheck("Show microphone overlay", &voice->microphoneOverlay);
            bui::hint("A small level meter on the desktop while she listens.");
            if (bool value = voice->showTranscript; bui::propCheck("Show what I'm saying", &value))
                guarded(t, [&] { voice->setShowTranscript(value); });
            bui::hint(voice->speechModel == 1 && !voice->speechOnGpu
                          ? "Your words appear on screen as you talk. Uses Parakeet for this (about 650 MB)."
                          : "Your words appear on screen as you talk.");
#endif
        }
        bui::endPanel();
        if (bui::beginPanel("Transcription", true)) {
            static constexpr const char* speechModels[]{"Parakeet v3", "Fluid Speech Pro"};
            changed |= bui::propEnum("Speech Model", &voice->speechModel, speechModels, 2);
            bui::hint("Changes apply when you restart compAInion.");
            if (voice->speechModel == 1) {
                bui::hint("Fluid Speech Pro downloads about 800 MB on first use.");
#ifdef _WIN32
                if (bool value = voice->speechOnGpu; bui::propCheck("Use graphics card", &value))
                    guarded(t, [&] { voice->setSpeechOnGpu(value); });
#endif
            }
        }
        bui::endPanel();
        if (bui::beginPanel("Talking", true)) {
            static constexpr const char* talkModes[]{"Always", "Hold", "Toggle"};
            changed |= bui::propExpand("Mic Mode", &voice->talkMode, talkModes, 3);
            bui::hint("Hold or toggle to talk also lets you interrupt her mid-sentence.");
            const auto conflicts = t.voiceConflicts(1);
            changed |= shortcutRow(t, 21, "Push to Talk", voice->talkShortcut, conflicts);
        }
        bui::endPanel();
#ifdef _WIN32
        if (bui::beginPanel("Computer Audio", true)) {
            static constexpr const char* systemAudioModes[]{"Hold", "Toggle"};
            changed |= bui::propExpand("Mode", &voice->systemAudioMode, systemAudioModes, 2);
            const auto conflicts = t.voiceConflicts(2);
            changed |= shortcutRow(t, 22, "Listen to Computer", voice->systemAudioShortcut, conflicts, true);
            bui::hint("While active, she listens to your computer's audio (such as Discord) instead of your microphone.");
        }
        bui::endPanel();
#endif
        if (changed) saveVoice(t);
    }

    static void tabAnimation(TuningPanel& t) {
        auto* voice = t.frame_.voice;
        const Avatar& avatar = *t.frame_.avatar;
        auto& s = *t.frame_.settings;
        if (bui::beginPanel("Playback", true, nullptr, Icon::Animation)) {
            bui::propCheck("Show playback bar", &t.playbackVisible_);
            bui::hint("The animation picker and timeline at the bottom of the window.");
        }
        bui::endPanel();
        if (voice) {
            const bool animated = voice->animateReplies;
            bool changed = false;
            if (bui::beginPanel("While She Talks", true, &voice->animateReplies)) {
                changed = voice->animateReplies != animated;
                bui::hint("Switch to a thinking pose while she prepares an answer, then back.");
                changed |= bui::propCheck("Wait for loop end", &voice->waitForLoopEnd);
                bui::hint("Finish the current animation loop before blending to thinking or idle.");
                static constexpr const char* transitions[]{"Smooth", "Softer"};
                changed |= bui::propExpand("Transition", &voice->replyTransitionPreset, transitions, 2);
                changed |= bui::propInt("Transition Motion", &voice->transitionMotion, 0, 100, "%d%%");
                bui::hint("Small head and upper-body corrections during the blend.");
            }
            bui::endPanel();
            if (changed) saveVoice(t);
        }
        if (t.frame_.roles && avatar.clipCount()) {
            if (bui::beginPanel("Animation Roles", true)) {
                std::vector<std::size_t> indices;
                std::vector<const char*> names{"None"};
                for (std::size_t i = 0; i < avatar.clipCount(); ++i) {
                    if (clipIsFacial(avatar, i)) continue;
                    indices.push_back(i);
                    names.push_back(avatar.clipName(i).data());
                }
                const auto role = [&](const char* label, std::optional<std::size_t>& value) {
                    int index = 0;
                    for (std::size_t i = 0; i < indices.size(); ++i)
                        if (value == indices[i]) index = static_cast<int>(i) + 1;
                    if (bui::propEnum(label, &index, names.data(), static_cast<int>(names.size()))) {
                        if (index == 0) value.reset();
                        else value = indices[static_cast<std::size_t>(index) - 1];
                    }
                };
                role("Idle Clip", t.frame_.roles->idle);
                role("Thinking Clip", t.frame_.roles->thinking);
            }
            bui::endPanel();
        }
        if (avatar.hasHairMotion(t.frame_.clip)) {
            if (avatar.hasClothPhysics()) renderSettingsPanels(s, {"Cloth physics"});
            else renderSettingsPanels(s, {"Hair motion"});
        }
    }

#ifdef _WIN32
    // Copies the saved desktop settings into the draft when a tab that edits them is opened.
    static void beginDesktopDraft(TuningPanel& t) {
        if (t.desktopDraftActive_) return;
        t.desktopDraftActive_ = true;
        t.startWithWindows_ = startupRegistered(true);
        t.desktopDraft_ = t.desktopPresentation_;
        t.desktopSettingsError_.clear();
    }

    static void drawCornerPreview(TuningPanel& t, float maxHeight) {
        const auto layout = DesktopOverlay::previewLayout(t.window_, t.desktopDraft_);
        const int canvasWidth = t.cornerPreviewCloseup_ ? layout.size : layout.workWidth;
        const int spriteHeight = layout.size + layout.headroom;
        const int canvasHeight = t.cornerPreviewCloseup_ ? spriteHeight : layout.workHeight;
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
        if (!ImGui::IsItemVisible() || !t.cornerPreviewTexture_) {
            t.draggingThought_ = false;
            return;
        }

        const float left = start.x + (t.cornerPreviewCloseup_ ? 0.0f : layout.x * scale);
        const float top = start.y + (t.cornerPreviewCloseup_ ? 0.0f : (layout.y - layout.headroom) * scale);
        auto& thought = t.desktopDraft_.thoughtBubble;
        const auto bounds = DesktopOverlay::thoughtBubbleBounds(layout.size, spriteHeight, layout.size, thought);
        const auto mouse = ImGui::GetIO().MousePos;
        const float slop = px(3);
        const bool overBubble = t.cornerPreviewError_.empty() && bounds &&
            mouse.x >= left + bounds->left * scale - slop && mouse.x <= left + (bounds->left + bounds->width) * scale + slop &&
            mouse.y >= top + bounds->top * scale - slop && mouse.y <= top + (bounds->top + bounds->height) * scale + slop;
        if (canvasActivated && overBubble) {
            t.draggingThought_ = true;
            t.thoughtGrabMouseX_ = mouse.x;
            t.thoughtGrabMouseY_ = mouse.y;
            t.thoughtGrabOffsetX_ = thought.offsetX;
            t.thoughtGrabOffsetY_ = thought.offsetY;
        }
        if (t.draggingThought_ && canvasActive && thought.enabled) {
            // Screen y grows downward; a positive offset raises the bubble.
            thought.offsetX = t.thoughtGrabOffsetX_ + static_cast<int>(std::lround((mouse.x - t.thoughtGrabMouseX_) / scale));
            thought.offsetY = t.thoughtGrabOffsetY_ - static_cast<int>(std::lround((mouse.y - t.thoughtGrabMouseY_) / scale));
            DesktopOverlay::clampThoughtOffset(thought, layout.size);
        } else {
            t.draggingThought_ = false;
        }
        if (t.draggingThought_ || (canvasHovered && overBubble)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            if (!t.draggingThought_) ImGui::SetTooltip("Drag to move the thought bubble");
        }
        t.cornerPreviewRequest_.emplace(TuningPanel::CornerPreviewRequest{t.desktopDraft_, layout.size, layout.headroom});

        auto* draw = ImGui::GetWindowDrawList();
        const ImU32 base = t.cornerPreviewLight_ ? IM_COL32(213, 216, 221, 255) : IM_COL32(34, 37, 43, 255);
        const ImU32 tile = t.cornerPreviewLight_ ? IM_COL32(190, 195, 202, 255) : IM_COL32(47, 51, 59, 255);
        draw->PushClipRect(start, end, true);
        draw->AddRectFilled(start, end, base);
        const float tileSize = px(24);
        int row = 0;
        for (float y = start.y; y < end.y; y += tileSize, ++row) {
            for (float x = start.x + (row % 2) * tileSize; x < end.x; x += tileSize * 2.0f)
                draw->AddRectFilled({x, y}, {x + tileSize, y + tileSize}, tile);
        }
        if (t.cornerPreviewError_.empty()) {
            const float bubble = layout.size * scale;
            // The texture uses the same premultiplied BGRA pixels as the Windows layered window.
            draw->AddCallback([](const ImDrawList*, const ImDrawCmd*) {
                glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            }, nullptr);
            draw->AddImage(static_cast<ImTextureID>(t.cornerPreviewTexture_), {left, top},
                           {left + bubble, top + spriteHeight * scale}, {0, 1}, {1, 0});
            draw->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
            if (bounds && (t.draggingThought_ || (canvasHovered && overBubble))) {
                draw->AddRect({left + bounds->left * scale - slop, top + bounds->top * scale - slop},
                              {left + (bounds->left + bounds->width) * scale + slop,
                               top + (bounds->top + bounds->height) * scale + slop},
                              bui::color(theme::selection), px(4), 0, px(1.5f));
            }
        }
        draw->PopClipRect();
        draw->AddRect(start, end, bui::color(theme::outline));
        if (!t.cornerPreviewError_.empty()) ImGui::TextWrapped("%s", t.cornerPreviewError_.c_str());
    }

    static void tabDesktop(TuningPanel& t) {
        beginDesktopDraft(t);
        auto& d = t.desktopDraft_;
        const auto* voice = t.frame_.voice;
        if (bui::beginPanel("Live Mode", true, nullptr, Icon::Live)) {
            const auto character = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
            bui::propNote(character != t.characters_.end() ? ("Saves to " + character->name).c_str()
                                                           : "Saves as the default desktop settings");
            if (bool startup = t.startWithWindows_; bui::propCheck("Start with Windows", &startup)) {
                try {
                    setStartupRegistered(startup);
                    t.startWithWindows_ = startup;
                    t.desktopSettingsError_.clear();
                } catch (const std::exception& error) {
                    t.desktopSettingsError_ = error.what();
                }
            }
            bui::hint("Starts compAInion when you sign in, directly in Live mode.");
            int pressed = -1;
            if (bui::propButtons("Save", "Save and Go Live", "Revert", &pressed)) {
                if (pressed == 0) t.saveDesktopDraft(false, true);
                if (pressed == 1) t.saveDesktopDraft(true, true);
                if (pressed == 2) {
                    t.desktopDraft_ = t.desktopPresentation_;
                    t.desktopSettingsError_.clear();
                }
            }
            if (!t.desktopSettingsError_.empty()) bui::propNote(t.desktopSettingsError_.c_str(), theme::warning);
        }
        bui::endPanel();

        static constexpr const char* corners[]{"Top Left", "Top Right", "Bottom Left", "Bottom Right"};
        // How the portrait is called up, shared by Corner Peek and a Card Mode set to peek.
        const auto peekTrigger = [&] {
            static constexpr const char* activationModes[]{"Toggle Shortcut", "Hold Shortcut", "Hold and Hover"};
            static constexpr PeekActivation activations[]{PeekActivation::ToggleShortcut, PeekActivation::HoldShortcut,
                                                          PeekActivation::HoldAndHover};
            int activation = static_cast<int>(std::ranges::find(activations, d.activation) - std::begin(activations));
            if (bui::propEnum("Activation", &activation, activationModes, 3)) d.activation = activations[activation];
            const std::array conflicts{d.openStudio, voice ? effectiveVoiceShortcut(voice->talkShortcut, true) : Shortcut{},
                                       voice ? effectiveVoiceShortcut(voice->muteShortcut, true) : Shortcut{},
                                       voice ? voice->systemAudioShortcut : Shortcut{},
                                       voice ? voice->dictationShortcut : Shortcut{}};
            shortcutRow(t, 30, "Peek Shortcut", d.peek, conflicts);
            const auto shortcut = shortcutName(d.peek);
            const bool card = d.card.enabled;
            switch (d.activation) {
            case PeekActivation::HoldAndHover:
                bui::propNote((card ? "In Live, hold " + shortcut + " and move the pointer over the card."
                                    : "In Live, hold " + shortcut + " and move the pointer into the chosen corner.").c_str());
                break;
            case PeekActivation::HoldShortcut:
                bui::propNote(("In Live, hold " + shortcut + " to show the portrait. Release to hide it.").c_str());
                break;
            case PeekActivation::ToggleShortcut:
                bui::propNote(("In Live, press " + shortcut + " to show or hide the portrait.").c_str());
                break;
            }
            bui::propCheck("Listen while peek is open", &d.listenWithPeek);
            bui::hint("Opening the portrait starts recording. Closing it sends what you said. Microphone mute still applies.");
        };

        const bool cornerWasOn = d.cornerPeek;
        if (bui::beginPanel("Corner Peek", true, &d.cornerPeek)) {
            bui::propEnum("Screen Corner", &d.corner, corners, 4);
            peekTrigger();
            bui::propInt("Overlay Size", &d.size, 260, 640, "%d px");
            if (bui::beginPanel("Portrait", true)) {
                bui::propFloat("Zoom and Crop", &d.portraitZoom, 0.60f, 1.65f, "%.2fx", false);
                bui::propFloat("Portrait Height", &d.portraitHeight, -0.32f, 0.32f, "%+.2f", false);
                bui::hint("Moves the character up or down inside the overlay.");
                bui::propFloat("Bottom Fade", &d.portraitBottomFade, 0.0f, 0.50f, "%.2f", false);
            }
            bui::endPanel();
            if (bui::beginPanel("Gradient", false)) {
                bui::propFloat("Size", &d.gradientSize, 0.25f, 1.65f, "%.2fx", false);
                bui::propColor("Center", d.centerColor.data());
                bui::propColor("Edge", d.edgeColor.data());
                bui::propFloat("Background Opacity", &d.opacity, 0.0f, 1.0f, "%.2f");
                bui::propFloat("Softness", &d.feather, 0.2f, 1.0f, "%.2f");
                bui::propFloat("Edge Falloff", &d.gradientAlphaFalloff, 0.25f, 4.0f, "%.2f", false);
                bui::hint("Shapes how the fading rim spreads: below one reaches further inward, above one hugs the edge.");
                bui::propFloat("Color Falloff", &d.gradientColorFalloff, 0.25f, 4.0f, "%.2f", false);
                bui::hint("Shapes the blend from center to edge: below one reaches the edge color sooner, above one "
                          "keeps the center color longer.");
            }
            bui::endPanel();
        }
        bui::endPanel();

        if (bui::beginPanel("Card Mode", true, &d.card.enabled)) {
            auto& c = d.card;
            bui::hint("Shows her in a rounded card styled like the microphone overlay. In Live, drag the card anywhere, "
                      "drag its edges or corners (or scroll over it) to resize it, and double-click it to put it back.");
            static constexpr const char* behaviors[]{"Always on Top", "Peek"};
            int behavior = c.peek ? 1 : 0;
            if (bui::propExpand("Behavior", &behavior, behaviors, 2)) c.peek = behavior == 1;
            bui::hint(c.peek ? "The card appears when you call it up or she replies, and hides when it is not needed."
                             : "The card stays in front of other windows.");
            bui::propEnum("Starting Corner", &d.corner, corners, 4);
            if (c.peek) peekTrigger();
            bui::propInt("Card Size", &c.size, CardSettings::minSize, CardSettings::maxSize, "%d px");
            if (bui::beginPanel("Portrait", true)) {
                bui::propFloat("Zoom and Crop", &d.portraitZoom, 0.60f, 1.65f, "%.2fx", false);
                bui::propFloat("Portrait Height", &d.portraitHeight, -0.32f, 0.32f, "%+.2f", false);
                bui::hint("Moves the character up or down inside the card.");
                bui::propColor("Backdrop", c.backdrop.data());
                bui::propFloat("Backdrop Opacity", &c.backdropOpacity, 0.0f, 1.0f, "%.2f");
            }
            bui::endPanel();
            if (bui::beginPanel("Frame", true)) {
                bui::propCheck("Graphite frame", &c.graphite);
                bui::hint("The microphone overlay's look. Turn off to choose the frame and border colors.");
                bui::propInt("Corner Rounding", &c.rounding, 0, 120, "%d px");
                bui::propInt("Frame Thickness", &c.padding, 0, 24, "%d px");
                bui::propCheck("Inner outline", &c.innerOutline);
                bui::propCheck("Shadow", &c.shadow);
                bui::propFloat("Card Opacity", &c.opacity, 0.15f, 1.0f, "%.2f");
                if (!c.graphite) {
                    bui::propColor("Frame Color", c.frame.data());
                    bui::propInt("Border Width", &c.borderWidth, 0, 5, "%d px");
                    if (c.borderWidth || c.innerOutline) bui::propColor("Border Color", c.border.data());
                }
            }
            bui::endPanel();
        }
        bui::endPanel();
        // Corner Peek and Card Mode are two looks for the same portrait: turning one on turns the other off.
        if (d.cornerPeek && d.card.enabled) {
            if (cornerWasOn) d.cornerPeek = false;
            else d.card.enabled = false;
        }

        const bool previewing = d.cornerPeek || d.card.enabled;
        if (previewing && bui::beginPanel("Live Preview", true)) {
            if (!bui::measuring() && !bui::searching()) {
                int pressed = -1;
                if (bui::propButtons(t.cornerPreviewCloseup_ ? "Show Screen" : "Show Close-up", nullptr, nullptr, &pressed))
                    t.cornerPreviewCloseup_ = !t.cornerPreviewCloseup_;
                bui::propCheck("Light backdrop", &t.cornerPreviewLight_);
                drawCornerPreview(t, px(300));
            }
        }
        if (previewing) bui::endPanel();

        auto& thought = d.thoughtBubble;
        if (bui::beginPanel("Thought Bubble", false, &thought.enabled)) {
            bui::hint("Shows short progress messages while she thinks or prepares to speak.");
            static constexpr const char* appearances[]{"Microphone Overlay", "Custom"};
            int appearance = thought.microphoneStyle ? 0 : 1;
            if (bui::propExpand("Appearance", &appearance, appearances, 2)) thought.microphoneStyle = appearance == 0;
            static constexpr const char* typefaces[]{"Segoe UI", "Georgia", "Consolas", "Inter (Hex)"};
            static_assert(ThoughtBubbleSettings::interTypeface == IM_ARRAYSIZE(typefaces) - 1);
            bui::propEnum("Typeface", &thought.typeface, typefaces, IM_ARRAYSIZE(typefaces));
            bui::propInt("Bubble Width", &thought.widthPercent, 45, 100, "%d%%");
            bui::propInt("Text Size", &thought.textSize, 12, 32, "%d px");
            bui::propInt("Padding", &thought.padding, 4, 24, "%d px");
            if (!thought.microphoneStyle) bui::propInt("Corner Rounding", &thought.rounding, 0, 40, "%d px");
            bui::propInt("Space Above Portrait", &thought.gap, 0, 45, "%d px");
            bool moved = bui::propInt("Horizontal Offset", &thought.offsetX, -ThoughtBubbleSettings::maxOffsetX,
                                      ThoughtBubbleSettings::maxOffsetX, "%+d px");
            moved |= bui::propInt("Vertical Offset", &thought.offsetY, -ThoughtBubbleSettings::maxLower,
                                  ThoughtBubbleSettings::maxRaise, "%+d px");
            bui::hint("Drag the bubble in the preview to place it. Raising it adds room above the portrait. "
                      "Lowering it places it over her.");
            ImGui::BeginDisabled(thought.offsetX == 0 && thought.offsetY == 0);
            if (bui::propButtons("Reset Position")) thought.offsetX = thought.offsetY = 0;
            ImGui::EndDisabled();
            if (moved) DesktopOverlay::clampThoughtOffset(thought, DesktopOverlay::previewLayout(t.window_, d).size);
            bui::propCheck(thought.microphoneStyle ? "Show activity dots" : "Show thought dots", &thought.tail);
            bui::propFloat("Bubble Opacity", &thought.opacity, 0.15f, 1.0f, "%.2f");
            bui::hint("Changes the background and border opacity.");
            bui::propColor("Text Color", thought.text.data());
            if (!thought.microphoneStyle) {
                bui::propColor("Background", thought.background.data());
                bui::propInt("Border Width", &thought.borderWidth, 0, 5, "%d px");
                if (thought.borderWidth) bui::propColor("Border Color", thought.border.data());
            }
        }
        bui::endPanel();
    }

    static void tabShortcuts(TuningPanel& t) {
        beginDesktopDraft(t);
        auto& d = t.desktopDraft_;
        const auto* voice = t.frame_.voice;
        const auto talkLive = voice ? effectiveVoiceShortcut(voice->talkShortcut, true) : Shortcut{};
        const auto muteLive = voice ? effectiveVoiceShortcut(voice->muteShortcut, true) : Shortcut{};
        const auto systemAudioShortcut = voice ? voice->systemAudioShortcut : Shortcut{};
        const auto dictationShortcut = voice ? voice->dictationShortcut : Shortcut{};
        if (bui::beginPanel("Studio", true, nullptr, Icon::Keyboard)) {
            for (std::size_t i = 0; i < studioActions.size(); ++i) {
                auto others = d.studio;
                others[i] = {};
                std::vector<Shortcut> conflicts(others.begin(), others.end());
                if (voice) {
                    conflicts.push_back(effectiveVoiceShortcut(voice->talkShortcut, false));
                    conflicts.push_back(effectiveVoiceShortcut(voice->muteShortcut, false));
                    conflicts.push_back(voice->systemAudioShortcut);
                    conflicts.push_back(voice->dictationShortcut);
                }
                shortcutRow(t, static_cast<int>(i), studioActions[i], d.studio[i], conflicts);
            }
        }
        bui::endPanel();
        if (bui::beginPanel("Desktop", true)) {
            const std::array peekConflicts{d.openStudio, talkLive, muteLive, systemAudioShortcut, dictationShortcut};
            shortcutRow(t, 30, "Peek (Corner Peek and Card)", d.peek, peekConflicts);
            const std::array openConflicts{d.peek, talkLive, muteLive, systemAudioShortcut, dictationShortcut};
            shortcutRow(t, 31, "Return to Studio", d.openStudio, openConflicts);
            if (voice) bui::propNote("Push-to-talk and mute shortcuts are under Microphone and Voice.");
            bui::propNote("Click a shortcut, then press the new key combination. Tap and release a modifier to use it "
                          "by itself.");
            int pressed = -1;
            if (bui::propButtons("Save Shortcuts", "Revert", nullptr, &pressed)) {
                if (pressed == 0) {
                    t.saveDesktopDraft(false, false);
                    if (t.desktopSettingsError_.empty()) t.status_ = "Saved shortcuts";
                }
                if (pressed == 1) {
                    t.desktopDraft_ = t.desktopPresentation_;
                    t.desktopSettingsError_.clear();
                }
            }
            if (!t.desktopSettingsError_.empty()) bui::propNote(t.desktopSettingsError_.c_str(), theme::warning);
        }
        bui::endPanel();
    }
#endif

    static void tabAppearance(TuningPanel& t) {
        bool changed = false;
        if (bui::beginPanel("Theme", true, nullptr, Icon::Gear)) {
            int preset = t.theme_.preset;
            if (bui::propEnum("Preset", &preset, bui::themePresetNames, 3)) {
                if (preset == 0 || preset == 1) t.theme_ = bui::themePreset(preset);
                else {
                    t.theme_ = t.customTheme_;
                    t.theme_.preset = 2;
                }
                changed = true;
            }
            bui::hint("Default keeps the original Studio look. Obsidian uses a deep dark palette.");
            int pressed = -1;
            if (bui::propButtons("Default", "Obsidian", nullptr, &pressed)) {
                if (pressed == 0 || pressed == 1) {
                    t.theme_ = bui::themePreset(pressed);
                    changed = true;
                }
            }
        }
        bui::endPanel();
        if (bui::beginPanel("Colors", true)) {
            bool colorChanged = false;
            colorChanged |= bui::propColor("Background", t.theme_.background.data());
            colorChanged |= bui::propColor("Surface", t.theme_.surface.data());
            colorChanged |= bui::propColor("Panels", t.theme_.panel.data());
            colorChanged |= bui::propColor("Controls", t.theme_.control.data());
            colorChanged |= bui::propColor("Borders", t.theme_.border.data());
            colorChanged |= bui::propColor("Accent", t.theme_.accent.data());
            colorChanged |= bui::propColor("Text", t.theme_.text.data());
            colorChanged |= bui::propColor("Secondary Text", t.theme_.textDim.data());
            if (colorChanged) {
                t.theme_.preset = 2;
                changed = true;
            }
        }
        bui::endPanel();
        if (changed) {
            bui::applyTheme(t.theme_);
            t.saveTheme();
        }
    }

    static void tabDiagnostics(TuningPanel& t) {
        auto& s = *t.frame_.settings;
        const Renderer& renderer = *t.frame_.renderer;
        if (bui::beginPanel("Performance", true, nullptr, Icon::Diagnostics)) {
            std::array<float, 120> ordered{};
            for (int i = 0; i < 120; ++i) ordered[static_cast<std::size_t>(i)] = t.frameTimes_[static_cast<std::size_t>((t.frameIndex_ + i) % 120)];
            char overlay[64];
            const float framerate = ImGui::GetIO().Framerate;
            std::snprintf(overlay, sizeof(overlay), "%.1f fps   %.2f ms", framerate, 1000.0f / std::max(1.0f, framerate));
            bui::propGraph("Frame Time", ordered.data(), 120, 33.3f, overlay);
            bui::propCheck("Performance overlay", &t.performanceOverlayVisible_);
            bui::propCheck("VSync", &s.vsync);
        }
        bui::endPanel();
        if (bui::beginPanel("GPU", true)) {
            if (!t.gpuRenderer_.empty()) bui::propInfo("Renderer", t.gpuRenderer_.c_str());
            bui::propInfo("Memory", t.gpuMemoryLine().c_str());
            const auto scale = ImGui::GetIO().DisplayFramebufferScale;
            char line[96];
            std::snprintf(line, sizeof(line), "%d x %d", static_cast<int>(t.viewport_.width * scale.x),
                          static_cast<int>(t.viewport_.height * scale.y));
            bui::propInfo("Viewport", line);
            std::snprintf(line, sizeof(line), "%zu", t.frame_.avatar->triangleCount());
            bui::propInfo("Triangles", line);
            std::snprintf(line, sizeof(line), "%d / %d requested", renderer.actualSamples(), s.aa.msaa);
            bui::propInfo("MSAA", line);
            std::snprintf(line, sizeof(line), "%d px", renderer.actualShadowResolution());
            bui::propInfo("Shadow Map", line);
        }
        bui::endPanel();
        if (bui::beginPanel("Shaders", true)) {
            bui::propInfo("Status", renderer.shaderStatus().c_str());
            const auto path = renderer.shaderDirectory().u8string();
            bui::propInfo("Folder", reinterpret_cast<const char*>(path.c_str()));
            if (!renderer.shaderError().empty()) bui::propNote(renderer.shaderError().c_str(), theme::warning);
            if (bui::propButtons("Reload Shaders")) t.frame_.renderer->updateShaders(true);
        }
        bui::endPanel();
    }

    static bool tabAvailable(const TuningPanel& t, int tab) {
        if (tab == TabVoice || tab == TabMicrophone) return t.frame_.voice != nullptr;
#ifndef _WIN32
        if (tab == TabDesktop || tab == TabShortcuts) return false;
#endif
        return true;
    }

    static void drawProperties(TuningPanel& t) {
        bui::beginHeader();
        areaTitle(Icon::Properties, "Properties");
        ImGui::SameLine();
        const float width = ImGui::GetWindowWidth() - ImGui::GetCursorPosX() - px(10);
        bui::searchField("##search", t.propertySearch_, sizeof(t.propertySearch_), "Search", std::max(px(60), width));
        bui::endHeader();

        bui::beginBody("##properties", theme::region, {0, 0}, false);
        auto* window = ImGui::GetCurrentWindow();
        auto* list = window->DrawList;
        const ImVec2 origin = window->Pos;
        const float stripWidth = px(34);
        const float height = window->Size.y;
        list->AddRectFilled(origin, origin + ImVec2(stripWidth, height), bui::color(theme::navBar), px(6),
                            ImDrawFlags_RoundCornersBottomLeft);
        float y = origin.y + px(6);
        for (int i = 0; i < TabCount; ++i) {
            if (!tabAvailable(t, i)) continue;
            const ImRect bb({origin.x + px(4), y}, {origin.x + stripWidth, y + px(28)});
            ImGui::SetCursorScreenPos(bb.Min);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##tab", bb.GetSize());
            const bool hovered = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) t.tab_ = i;
            bui::hint(tabs[i].name);
            ImGui::PopID();
            const bool active = t.tab_ == i;
            if (active) list->AddRectFilled(bb.Min, bb.Max, bui::color(theme::region), px(5), ImDrawFlags_RoundCornersLeft);
            else if (hovered) list->AddRectFilled(bb.Min, bb.Max - ImVec2(px(4), 0), bui::color(0xffffff12), px(5));
            bui::drawIcon(list, tabs[i].icon, bb.GetCenter() - ImVec2(px(2), 0), px(16),
                          bui::color(tabs[i].tint, active ? 1.0f : hovered ? 0.9f : 0.62f));
            y += px(30) + (tabs[i].groupEnd ? px(8) : 0.0f);
        }

        ImGui::SetCursorScreenPos(origin + ImVec2(stripWidth, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {px(6), px(6)});
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, px(7));
        ImGui::BeginChild("##panels", {window->Size.x - stripWidth, height}, ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoBackground);
        ImGui::PopStyleVar(2);
        // Context row, like Blender's object name above the panels.
        {
            const auto active = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
            const std::string name = active != t.characters_.end() ? active->name : *t.frame_.modelName;
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            auto* panelList = ImGui::GetWindowDrawList();
            bui::drawIcon(panelList, tabs[t.tab_].icon, pos + ImVec2(px(9), px(11)), px(14), bui::color(tabs[t.tab_].tint));
            const float tx = pos.x + px(22);
            panelList->AddText({tx, pos.y + px(3)}, bui::color(theme::text), name.c_str());
            const float nx = tx + ImGui::CalcTextSize(name.c_str()).x + px(8);
            bui::drawIcon(panelList, Icon::ChevronRight, {nx + px(3), pos.y + px(11)}, px(9), bui::color(theme::textDim));
            panelList->AddText({nx + px(12), pos.y + px(3)}, bui::color(theme::textDim), tabs[t.tab_].name);
            ImGui::Dummy({0, px(24)});
        }
        if (!t.frame_.renderer->shaderError().empty() && t.tab_ != TabDiagnostics) {
            bui::propNote("Shader reload failed. Open Diagnostics for the error.", theme::warning);
        }
        // Leaving the desktop tabs drops any unsaved draft; coming back starts from what is saved.
        if (t.tab_ != TabDesktop && t.tab_ != TabShortcuts) t.desktopDraftActive_ = false;
        bui::setSearch(t.propertySearch_);
        switch (t.tab_) {
        case TabRender: tabRender(t); break;
        case TabLighting: renderSettingsPanels(*t.frame_.settings, {"Lighting"}); break;
        case TabLook: renderSettingsPanels(*t.frame_.settings, {"Style"}); break;
        case TabCharacter: tabCharacter(t); break;
        case TabVoice: if (t.frame_.voice) tabVoice(t); break;
        case TabMicrophone: if (t.frame_.voice) tabMicrophone(t); break;
        case TabAnimation: tabAnimation(t); break;
#ifdef _WIN32
        case TabDesktop: tabDesktop(t); break;
        case TabShortcuts: tabShortcuts(t); break;
#endif
        case TabAppearance: tabAppearance(t); break;
        case TabDiagnostics: tabDiagnostics(t); break;
        default: break;
        }
        bui::setSearch("");
        ImGui::Dummy({0, px(20)});
        ImGui::EndChild();
        bui::endBody();
    }

    // ----- Clip library and text editor --------------------------------------------------------------
    static void drawClipLibrary(TuningPanel& t) {
        const Avatar& avatar = *t.frame_.avatar;
        bui::beginHeader();
        areaTitle(Icon::ClipLibrary, "Animations");
        ImGui::SameLine();
        bui::searchField("##clipsearch", t.clipFilter_, sizeof(t.clipFilter_), "Search clips",
                         std::max(px(60), ImGui::GetWindowWidth() - ImGui::GetCursorPosX() - px(10)));
        bui::endHeader();
        bui::beginBody("##clips", theme::outliner, {0, px(3)});
        if (!avatar.clipCount()) bui::propNote("This model has no animations.");
        std::string needle(t.clipFilter_);
        std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (std::size_t i = 0; i < avatar.clipCount(); ++i) {
            if (clipIsFacial(avatar, i)) continue;
            std::string lower(avatar.clipName(i));
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower.find(needle) == std::string::npos) continue;
            const float h = px(38);
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            ImGui::PushID(static_cast<int>(i));
            ImGui::InvisibleButton("##clip", {w, h});
            const bool hovered = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) t.clipRequest_ = i;
            if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) t.clipPlayRequest_ = true;
            ImGui::PopID();
            auto* list = ImGui::GetWindowDrawList();
            const bool active = t.frame_.clip == i;
            if (active) list->AddRectFilled(pos, pos + ImVec2(w, h), bui::color(theme::outlinerActive));
            else if (hovered) list->AddRectFilled(pos, pos + ImVec2(w, h), bui::color(0xffffff0f));
            list->AddRectFilled(pos + ImVec2(px(8), px(6)), pos + ImVec2(px(34), h - px(6)),
                                bui::color(active ? 0x4772b366 : 0xffffff10), px(4));
            bui::drawIcon(list, Icon::Action, pos + ImVec2(px(21), h * 0.5f), px(12),
                          bui::color(active ? 0xffffffff : theme::textDim));
            list->AddText(pos + ImVec2(px(44), px(4)), bui::color(theme::text), avatar.clipName(i).data());
            char detail[48];
            std::snprintf(detail, sizeof(detail), "%.1f s", avatar.clipDuration(i));
            list->AddText(pos + ImVec2(px(44), px(20)), bui::color(theme::textMuted), detail);
            const bool idle = t.frame_.roles && t.frame_.roles->idle == i;
            const bool thinking = t.frame_.roles && t.frame_.roles->thinking == i;
            if (idle || thinking) {
                const char* role = idle ? "IDLE" : "THINKING";
                const ImVec2 size = ImGui::CalcTextSize(role);
                const ImVec2 at(pos.x + w - size.x - px(20), pos.y + (h - px(16)) * 0.5f);
                list->AddRectFilled(at, at + ImVec2(size.x + px(10), px(16)), bui::color(idle ? 0x2e5a8cff : 0x6a4a8cff), px(8));
                list->AddText(at + ImVec2(px(5), (px(16) - size.y) * 0.5f), bui::color(0xffffffff), role);
            }
        }
        bui::endBody();
    }

    static void drawTextEditor(TuningPanel& t) {
        bui::beginHeader();
        areaTitle(Icon::TextEditor, "Personality");
        const bool available = !t.systemPromptFile_.empty();
        ImGui::SameLine();
        alignRight(px(64) + px(86) + px(6));
        ImGui::BeginDisabled(!available);
        if (bui::button("Reload", {px(64), 0})) {
            t.loadSystemPromptDraft();
            t.status_ = "Reloaded the personality from disk";
        }
        ImGui::SameLine();
        if (bui::button("Save", {px(86), 0}, true)) savePersonality(t);
        ImGui::EndDisabled();
        bui::endHeader();

        bui::beginBody("##text", 0x0f0f0fff, {0, 0}, false);
        auto* window = ImGui::GetCurrentWindow();
        if (!available) {
            ImGui::SetCursorScreenPos(window->Pos + ImVec2(px(14), px(12)));
            ImGui::TextDisabled("Save this model as a character to edit its personality.");
        } else {
            ensurePersonality(t);
            const float gutter = px(14);
            window->DrawList->AddRectFilled(window->Pos, window->Pos + ImVec2(gutter, window->Size.y), bui::color(0x151515ff), px(6),
                                            ImDrawFlags_RoundCornersBottomLeft);
            const float footer = px(22);
            ImGui::SetCursorScreenPos(window->Pos + ImVec2(gutter, 0));
            ImGui::PushFont(bui::mono(), 0.0f);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {px(12), px(10)});
            ImGui::InputTextMultiline("##editor", t.systemPromptDraft_.data(), t.systemPromptDraft_.size(),
                                      {window->Size.x - gutter, window->Size.y - footer},
                                      ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_AllowTabInput);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            ImGui::PopFont();
            char count[128];
            std::snprintf(count, sizeof(count), "%zu / %zu bytes%s", std::strlen(t.systemPromptDraft_.data()),
                          personalityByteLimit, personalityEdited(t) ? "  -  unsaved changes" : "");
            const std::string line = t.systemPromptError_.empty() ? std::string(count) : t.systemPromptError_;
            window->DrawList->AddText(window->Pos + ImVec2(gutter + px(12), window->Size.y - footer + px(3)),
                                      bui::color(t.systemPromptError_.empty() ? theme::textMuted : theme::warning), line.c_str());
        }
        bui::endBody();
    }

    // ----- Timeline ------------------------------------------------------------------------------------
    static constexpr float timelineFps = 30.0f;

    static bool drawTimeline(TuningPanel& t, const Avatar& avatar, std::size_t& clip, float& time, bool& paused,
                             bool& looping) {
        bool seeked = false;
        const float duration = avatar.clipDuration(clip);
        const int frames = std::max(1, static_cast<int>(std::lround(duration * timelineFps)) + 1);
        bui::beginHeader();
        areaTitle(Icon::Timeline, "Timeline");
        ImGui::SameLine();
        if (bui::pulldown("Playback")) {
            const std::string pause = bindingName(t, StudioAction::Pause);
            if (bui::menuItem(paused ? "Play" : "Pause", pause.c_str())) paused = !paused;
            if (bui::menuItem("Loop", nullptr, looping)) looping = !looping;
            if (bui::menuItem("Stop", nullptr, false, true)) {
                time = 0.0f;
                paused = true;
                seeked = true;
            }
            const std::string next = bindingName(t, StudioAction::NextClip);
            if (bui::menuItem("Next Animation", next.c_str(), false, avatar.clipCount() > 1)) {
                clip = (clip + 1) % avatar.clipCount();
                time = 0.0f;
                seeked = true;
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine(0, px(8));
        if (bui::dropdown("##clip", avatar.clipName(clip).data(), px(190), Icon::Action)) {
            for (std::size_t index = 0; index < avatar.clipCount(); ++index) {
                ImGui::PushID(static_cast<int>(index));
                if (bui::option(avatar.clipName(index).data(), index == clip) && index != clip) {
                    clip = index;
                    time = 0.0f;
                    seeked = true;
                }
                ImGui::PopID();
            }
            bui::endDropdown();
        }
        ImGui::SameLine();
        if (bui::toolButton("##loop", Icon::Loop, looping, "Loop\nRepeat the clip when it reaches the end.")) looping = !looping;

        // Transport, centered.
        const float transportWidth = 5 * px(22) + 4 * px(2);
        const float center = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() * 0.5f;
        ImGui::SameLine();
        if (center - transportWidth * 0.5f > ImGui::GetCursorScreenPos().x)
            ImGui::SetCursorScreenPos({center - transportWidth * 0.5f, ImGui::GetCursorScreenPos().y});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {px(2), 0});
        const auto seek = [&](float to) {
            time = std::clamp(to, 0.0f, duration);
            paused = true;
            seeked = true;
        };
        if (bui::toolButton("##start", Icon::JumpStart, false, "Stop\nJump to the first frame and pause.")) seek(0.0f);
        ImGui::SameLine();
        if (bui::toolButton("##back", Icon::PlayReverse, false, "Step Back\nGo back one frame.")) seek(time - 1.0f / timelineFps);
        ImGui::SameLine();
        const std::string pauseKey = bindingName(t, StudioAction::Pause);
        if (bui::toolButton("##play", paused ? Icon::Play : Icon::Pause, !paused,
                            (std::string("Play / Pause  (") + pauseKey + ")").c_str()))
            paused = !paused;
        ImGui::SameLine();
        if (bui::toolButton("##forward", Icon::NextKey, false, "Step Forward\nGo forward one frame.")) seek(time + 1.0f / timelineFps);
        ImGui::SameLine();
        if (bui::toolButton("##end", Icon::JumpEnd, false, "Jump to End\nGo to the last frame and pause.")) seek(duration);
        ImGui::PopStyleVar();

        ImGui::SameLine();
        alignRight(px(64) + px(8) + px(90));
        int frame = std::clamp(static_cast<int>(std::lround(time * timelineFps)) + 1, 1, frames);
        ImGui::BeginDisabled(duration <= 0.0f);
        if (bui::intField("##frame", &frame, 1, frames, px(64))) seek((frame - 1) / timelineFps);
        ImGui::EndDisabled();
        ImGui::SameLine(0, px(8));
        ImGui::AlignTextToFramePadding();
        char total[48];
        std::snprintf(total, sizeof(total), "/ %d  ·  %.2f s", frames, duration);
        ImGui::TextColored(ImVec4(0.65f, 0.65f, 0.65f, 1), "%s", total);
        bui::endHeader();

        // Body: scrub strip, frame grid and playhead.
        bui::beginBody("##timeline", theme::region, {0, 0}, false);
        auto* window = ImGui::GetCurrentWindow();
        auto* list = window->DrawList;
        const ImRect body(window->Pos, window->Pos + window->Size);
        const float margin = px(18);
        const ImRect track(body.Min + ImVec2(margin, 0), body.Max - ImVec2(margin, 0));
        const float scrub = px(24);
        list->AddRectFilled(body.Min, {body.Max.x, body.Min.y + scrub}, bui::color(theme::scrubbing));
        const auto frameX = [&](float f) { return track.Min.x + (f - 1.0f) / std::max(1, frames - 1) * track.GetWidth(); };
        const float pixelsPerFrame = track.GetWidth() / std::max(1, frames - 1);
        int step = 1;
        for (int candidate : {1, 2, 5, 10, 20, 50, 100, 200, 500}) {
            step = candidate;
            if (candidate * pixelsPerFrame >= px(46)) break;
        }
        for (int f = 0; f <= frames; f += step) {
            const int labelFrame = std::max(1, f);
            const float x = frameX(static_cast<float>(labelFrame));
            list->AddLine({x, body.Min.y + scrub}, {x, body.Max.y}, bui::color(0xffffff0c));
            char text[16];
            std::snprintf(text, sizeof(text), "%d", labelFrame);
            const ImVec2 size = ImGui::CalcTextSize(text);
            list->AddText({x - size.x * 0.5f, body.Min.y + (scrub - size.y) * 0.5f}, bui::color(theme::textDim), text);
        }

        // Scrubbing anywhere in the body, or with the wheel.
        ImGui::SetCursorScreenPos(body.Min);
        ImGui::InvisibleButton("##scrub", ImMax(body.GetSize(), ImVec2(1, 1)));
        if (duration > 0.0f) {
            if (ImGui::IsItemActive()) {
                const float f = 1.0f + (ImGui::GetIO().MousePos.x - track.Min.x) / std::max(1.0f, track.GetWidth()) * (frames - 1);
                seek((std::round(f) - 1.0f) / timelineFps);
            }
            const float wheel = ImGui::IsItemHovered() ? ImGui::GetIO().MouseWheel : 0.0f;
            if (wheel != 0.0f) seek(time + wheel / timelineFps);
        }

        // Playhead.
        const float currentFrame = time * timelineFps + 1.0f;
        const float head0 = frameX(std::clamp(currentFrame, 1.0f, static_cast<float>(frames)));
        list->AddLine({head0, body.Min.y + scrub}, {head0, body.Max.y}, bui::color(theme::selection), px(2));
        char label[16];
        std::snprintf(label, sizeof(label), "%d", static_cast<int>(currentFrame));
        const ImVec2 size = ImGui::CalcTextSize(label);
        const ImRect head({head0 - size.x * 0.5f - px(7), body.Min.y + px(3)}, {head0 + size.x * 0.5f + px(7), body.Min.y + scrub - px(3)});
        list->AddRectFilled(head.Min, head.Max, bui::color(theme::selection), px(4));
        list->AddText({head.Min.x + px(7), head.GetCenter().y - size.y * 0.5f}, bui::color(0xffffffff), label);
        bui::endBody();
        return seeked;
    }

    // ----- Top bar, status bar and viewport overlays ---------------------------------------------------
    static void switchWorkspace(TuningPanel& t, int index) {
        if (index == t.workspace_) return;
        t.workspace_ = index;
        // Each workspace opens on the tab it is for.
        static constexpr int home[]{-1, TabLook, TabAnimation, TabCharacter};
        if (home[index] >= 0 && tabAvailable(t, home[index])) t.tab_ = home[index];
    }

#ifdef _WIN32
    static void windowButtons(ImDrawList* list, const WindowFrame& frame, float height, ImU32 idle) {
        using Button = WindowFrame::Button;
        const Button hovered = frame.hovered(), pressed = frame.pressed();
        const float width = px(46), arm = std::round(px(5)), line = std::max(1.0f, std::round(px(1)));
        float x = ImGui::GetIO().DisplaySize.x - 3 * width;
        for (const Button button : {Button::Minimize, Button::Maximize, Button::Close}) {
            const bool hot = hovered == button, held = pressed == button;
            if (hot) {
                const std::uint32_t fill = button == Button::Close ? (held ? 0xb3271cff : 0xc42b1cff) : held ? 0xffffff12 : 0xffffff1f;
                list->AddRectFilled({x, 0}, {x + width, height}, bui::color(fill));
            }
            const ImU32 tint = hot ? bui::color(0xffffffff) : idle;
            const ImVec2 c(std::floor(x + width * 0.5f), std::floor(height * 0.5f));
            if (button == Button::Minimize) {
                list->AddRectFilled({c.x - arm, c.y}, {c.x + arm, c.y + line}, tint);
            } else if (button == Button::Close) {
                list->AddLine(c - ImVec2(arm, arm), c + ImVec2(arm, arm), tint, line);
                list->AddLine(c + ImVec2(-arm, arm), c + ImVec2(arm, -arm), tint, line);
            } else if (frame.maximized()) {
                const float back = std::round(px(2));
                list->AddRect(c + ImVec2(-arm, back - arm), c + ImVec2(arm - back, arm), tint, px(1), 0, line);
                const ImVec2 corner[]{c + ImVec2(back - arm, -arm), c + ImVec2(arm, -arm), c + ImVec2(arm, arm - back)};
                for (int i = 0; i < 2; ++i) list->AddLine(corner[i], corner[i + 1], tint, line);
            } else {
                list->AddRect(c - ImVec2(arm, arm), c + ImVec2(arm, arm), tint, px(1), 0, line);
            }
            x += width;
        }
    }
#endif

    // The window's own title bar: logo, menus, what is open, and the window buttons. Stays when panels are hidden.
    static void titleBar(TuningPanel& t, float height) {
        auto& io = ImGui::GetIO();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize({io.DisplaySize.x, height});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, bui::color(theme::topBar));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::Begin("##titlebar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        auto* list = ImGui::GetWindowDrawList();
        const float rowY = (height - px(22)) * 0.5f;
        bui::drawIcon(list, Icon::Logo, {px(18), height * 0.5f}, px(18), bui::color(0xff7aa8ff));
        ImGui::SetCursorScreenPos({px(34), rowY});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {px(2), 0});
        if (bui::pulldown("File")) {
            if (bui::menuItem("Save Character", nullptr, false, !t.activeCharacter_.empty(), Icon::Check)) requestSave(t);
            if (bui::menuItem("Save As New Character...")) {
                openSaveAs(t);
                t.visible_ = true;
            }
            if (bui::menuItem("Save Rendering Settings", nullptr, false, t.activeCharacter_.empty())) requestSave(t);
            const std::string reload = bindingName(t, StudioAction::Reload);
            if (bui::menuItem("Reload Settings", reload.c_str())) requestReload(t);
            ImGui::Separator();
            const std::string exit = bindingName(t, StudioAction::Exit);
            if (bui::menuItem("Quit", exit.c_str())) glfwSetWindowShouldClose(t.window_, GLFW_TRUE);
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (bui::pulldown("Edit")) {
            // Everything here opens in the panels, so bring them back if they are hidden.
            const auto show = [&](bool chosen) {
                if (chosen) t.visible_ = true;
                return chosen;
            };
            if (show(bui::menuItem("Settings...", SettingsUi::shortcut, false, true, Icon::Gear))) SettingsUi::open(t);
            ImGui::Separator();
#ifdef _WIN32
            if (show(bui::menuItem("Shortcuts...", nullptr, false, true, Icon::Keyboard))) SettingsUi::open(t, SettingsPageId::Shortcuts);
            if (show(bui::menuItem("Desktop Settings...", nullptr, false, true, Icon::Desktop))) t.tab_ = TabDesktop;
#endif
            if (show(bui::menuItem("Rendering Settings...", nullptr, false, true, Icon::Render))) t.tab_ = TabRender;
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (bui::pulldown("Window")) {
            for (int i = 0; i < 4; ++i)
                if (bui::menuItem(workspaceNames[i], nullptr, t.workspace_ == i)) {
                    switchWorkspace(t, i);
                    t.visible_ = true;
                }
            ImGui::Separator();
            if (bui::menuItem("Reset Layout")) t.resetLayout_ = true;
            const std::string overlay = bindingName(t, StudioAction::Performance);
            if (bui::menuItem("Performance Overlay", overlay.c_str(), t.performanceOverlayVisible_))
                t.performanceOverlayVisible_ = !t.performanceOverlayVisible_;
            const std::string timeline = bindingName(t, StudioAction::Timeline);
            if (bui::menuItem("Timeline", timeline.c_str(), t.playbackVisible_)) t.playbackVisible_ = !t.playbackVisible_;
            const std::string panels = bindingName(t, StudioAction::Panels);
            if (bui::menuItem(t.visible_ ? "Hide Panels" : "Show Panels", panels.c_str())) t.visible_ = !t.visible_;
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        const float menusEnd = ImGui::GetCursorScreenPos().x;
        ImGui::PopStyleVar();
#ifdef _WIN32
        if (t.windowFrame_) {
            const bool focused = t.windowFrame_->focused();
            const float buttonWidth = px(46);
            const float left = menusEnd + px(12), right = io.DisplaySize.x - 3 * buttonWidth - px(12);
            const auto active = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
            const std::string title = (active != t.characters_.end() ? active->name : *t.frame_.modelName) + " - compAInion Studio";
            const ImVec2 size = ImGui::CalcTextSize(title.c_str());
            if (right - left > px(60)) {
                // Centered in the window, moved over only when the menus or buttons are in the way.
                const float x = std::floor(std::max(left, std::min((io.DisplaySize.x - size.x) * 0.5f, right - size.x)));
                const float y = std::floor((height - size.y) * 0.5f);
                ImGui::PushStyleColor(ImGuiCol_Text, bui::color(focused ? theme::text : theme::textMuted));
                ImGui::RenderTextEllipsis(list, {x, y}, {right, y + size.y}, right, title.c_str(), nullptr, &size);
                ImGui::PopStyleColor();
            }
            windowButtons(list, *t.windowFrame_, height, bui::color(focused ? theme::text : theme::textMuted));
            const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
            const bool menuOpen = !popups.empty() && popups.back().Window && !(popups.back().Window->Flags & ImGuiWindowFlags_Modal);
            t.windowFrame_->setLayout({static_cast<int>(height), static_cast<int>(buttonWidth), static_cast<int>(menusEnd), menuOpen});
        }
#endif
        ImGui::End();
    }

    // Workspace tabs, the open character and Go Live.
    static void topBar(TuningPanel& t, float top, float height) {
        auto& io = ImGui::GetIO();
        ImGui::SetNextWindowPos({0, top});
        ImGui::SetNextWindowSize({io.DisplaySize.x, height});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, bui::color(theme::topBar));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::Begin("##topbar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        auto* list = ImGui::GetWindowDrawList();
        const float rowY = top + (height - px(22)) * 0.5f;

        // Workspace tabs.
        float x = px(8);
        for (int i = 0; i < 4; ++i) {
            const ImVec2 size(ImGui::CalcTextSize(workspaceNames[i]).x + px(22), height - px(5));
            const ImRect bb({x, top + px(5)}, {x + size.x, top + height});
            ImGui::SetCursorScreenPos(bb.Min);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##workspace", bb.GetSize());
            ImGui::PopID();
            const bool hovered = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) switchWorkspace(t, i);
            const bool active = t.workspace_ == i;
            if (active) list->AddRectFilled(bb.Min, bb.Max, bui::color(theme::header), px(5), ImDrawFlags_RoundCornersTop);
            else if (hovered) list->AddRectFilled(bb.Min, bb.Max, bui::color(0xffffff0c), px(5), ImDrawFlags_RoundCornersTop);
            const ImVec2 text = ImGui::CalcTextSize(workspaceNames[i]);
            list->AddText({bb.GetCenter().x - text.x * 0.5f, bb.GetCenter().y - text.y * 0.5f},
                          bui::color(active ? 0xffffffff : hovered ? theme::text : theme::textDim), workspaceNames[i]);
            x += size.x + px(1);
        }

        // Right side: character switcher and Go Live.
#ifdef _WIN32
        const float liveWidth = px(92);
#else
        const float liveWidth = 0.0f;
#endif
        const float characterWidth = px(150);
        const float right = io.DisplaySize.x - px(8);
        const float settingsWidth = px(22) + px(6);
        const float left = right - liveWidth - characterWidth - px(6) - settingsWidth;
        if (left > x + px(10)) {
            ImGui::SetCursorScreenPos({left, rowY});
            if (bui::toolButton("##settings", Icon::Gear, false, (std::string("Settings  (") + SettingsUi::shortcut + ")").c_str()))
                SettingsUi::open(t);
            ImGui::SameLine(0, px(6));
            const auto active = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
            const char* preview = active == t.characters_.end() ? "Unsaved" : active->name.c_str();
            if (bui::dropdown("##character", preview, characterWidth, Icon::Character)) {
                for (const auto& entry : t.characters_) {
                    ImGui::PushID(entry.id.c_str());
                    if (bui::option(entry.name.c_str(), entry.id == t.activeCharacter_)) openCharacter(t, entry.id);
                    ImGui::PopID();
                }
                if (!t.characters_.empty()) ImGui::Separator();
                if (bui::option("Save As New Character...", false, Icon::Plus)) openSaveAs(t);
                bui::endDropdown();
            }
#ifdef _WIN32
            ImGui::SameLine(0, px(6));
            if (bui::button("Go Live", {liveWidth, 0}, true, Icon::Live)) t.liveRequested_ = true;
            const std::string back = shortcutName(t.desktopPresentation_.openStudio);
            bui::hint(("Go Live\nPut her on your desktop. " + back + " returns to Studio.").c_str());
#endif
        }
        ImGui::End();
    }

    static void mouseGlyph(ImDrawList* list, ImVec2 pos, int button) {
        const float w = px(9), h = px(13);
        list->AddRect(pos, pos + ImVec2(w, h), bui::color(theme::textDim), px(4), 0, px(1));
        if (button == 0) list->AddRectFilled(pos, pos + ImVec2(w * 0.5f, h * 0.45f), bui::color(theme::text), px(4), ImDrawFlags_RoundCornersTopLeft);
        if (button == 1) list->AddRectFilled(pos + ImVec2(w * 0.5f, 0), pos + ImVec2(w, h * 0.45f), bui::color(theme::text), px(4), ImDrawFlags_RoundCornersTopRight);
        if (button == 2) list->AddRectFilled(pos + ImVec2(w * 0.5f - px(1), px(2)), pos + ImVec2(w * 0.5f + px(1), px(6)), bui::color(theme::text));
    }

    static int hoveredArea;

    static void statusBar(TuningPanel& t, float height) {
        auto& io = ImGui::GetIO();
        ImGui::SetNextWindowPos({0, io.DisplaySize.y - height});
        ImGui::SetNextWindowSize({io.DisplaySize.x, height});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, bui::color(0x121212ff));
        ImGui::Begin("##statusbar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
                     ImGuiWindowFlags_NoInputs);
        ImGui::PopStyleColor();
        auto* list = ImGui::GetWindowDrawList();
        const float y = io.DisplaySize.y - height;
        const float textY = y + (height - ImGui::GetTextLineHeight()) * 0.5f;
        struct Hint {
            int button;
            std::string text;
        };
        std::vector<Hint> hints;
        const bool overViewport = t.viewport_.contains(io.MousePos.x, io.MousePos.y) && !io.WantCaptureMouse;
        if (overViewport) {
            hints = {{0, "Orbit"}, {1, "Pan"}, {2, "Zoom"}, {-1, bindingName(t, StudioAction::Frame) + "  Frame Model"}};
        } else if (hoveredArea == static_cast<int>(Kind::Properties)) {
            hints = {{0, "Drag to Change"}, {-1, "Click  Type Value"}, {-1, "Shift Drag  Precise"}};
        } else if (hoveredArea == static_cast<int>(Kind::Timeline)) {
            hints = {{0, "Scrub"}, {2, "Step Frames"}, {-1, bindingName(t, StudioAction::Pause) + "  Play / Pause"},
                     {-1, bindingName(t, StudioAction::NextClip) + "  Next Animation"}};
        } else if (hoveredArea == static_cast<int>(Kind::ClipLibrary)) {
            hints = {{0, "Choose Clip"}, {-1, "Double Click  Play"}};
        }
        float x = px(10);
        for (const auto& h : hints) {
            if (h.button >= 0) {
                mouseGlyph(list, {x, y + (height - px(13)) * 0.5f}, h.button);
                x += px(14);
            }
            list->AddText({x, textY}, bui::color(theme::textDim), h.text.c_str());
            x += ImGui::CalcTextSize(h.text.c_str()).x + px(18);
        }

        // Last message from a control, fading after a few seconds.
        const double age = ImGui::GetTime() - t.statusTime_;
        if (age < 6.0 && !t.status_.empty()) {
            const float alpha = static_cast<float>(std::min(1.0, (6.0 - age) * 2.0));
            x += px(10);
            list->AddText({x, textY}, bui::color(theme::text, alpha), t.status_.c_str());
        }
        const auto active = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
        const std::string name = active != t.characters_.end() ? active->name : *t.frame_.modelName;
        char right[256];
        std::snprintf(right, sizeof(right), "%s  |  %zu tris  |  %.0f fps", name.c_str(), t.frame_.avatar->triangleCount(), io.Framerate);
        const float rw = ImGui::CalcTextSize(right).x;
        list->AddText({io.DisplaySize.x - rw - px(12), textY}, bui::color(theme::textMuted), right);
        if (t.frame_.voice) {
            const std::string voice = "Voice: " + t.frame_.voice->status();
            const float vw = ImGui::CalcTextSize(voice.c_str()).x;
            const float vx = io.DisplaySize.x - rw - px(36) - vw;
            if (vx > x + px(20)) {
                list->AddCircleFilled({vx - px(9), y + height * 0.5f}, px(4), bui::color(theme::live));
                list->AddText({vx, textY}, bui::color(theme::textDim), voice.c_str());
            }
        }
        ImGui::End();
    }

    // The header strip over the top of the viewport, and the small tool shelf beside it.
    static void viewportOverlay(TuningPanel& t) {
        const StudioRect v = t.viewport_;
        if (v.width < px(120) || v.height < px(80)) return;
        constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                               ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
        ImGui::SetNextWindowPos({static_cast<float>(v.x), static_cast<float>(v.y)});
        ImGui::SetNextWindowSize({static_cast<float>(v.width), px(28)});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        const bool open = ImGui::Begin("##viewport_header", nullptr, flags);
        ImGui::PopStyleVar();
        if (open) {
            bui::beginHeader(true);
            areaTitle(Icon::Viewport3D, "Viewport");
            ImGui::SameLine(0, px(6));
            if (bui::pulldown("View")) {
                const std::string frame = bindingName(t, StudioAction::Frame);
                if (bui::menuItem("Frame Model", frame.c_str(), false, true, Icon::Frame)) t.frameRequested_ = true;
                ImGui::Separator();
                const std::string overlay = bindingName(t, StudioAction::Performance);
                if (bui::menuItem("Performance Overlay", overlay.c_str(), t.performanceOverlayVisible_))
                    t.performanceOverlayVisible_ = !t.performanceOverlayVisible_;
                if (t.frame_.voice && bui::menuItem("Prompt Box", nullptr, t.promptBoxVisible_, true, Icon::Chat))
                    t.promptBoxVisible_ = !t.promptBoxVisible_;
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            if (bui::pulldown("Character")) {
                if (bui::menuItem("Save Character", nullptr, false, !t.activeCharacter_.empty(), Icon::Check)) requestSave(t);
                if (bui::menuItem("Save As New Character...")) openSaveAs(t);
                const std::string reload = bindingName(t, StudioAction::Reload);
                if (bui::menuItem("Reload Render Settings", reload.c_str())) requestReload(t);
                if (!t.characters_.empty()) ImGui::Separator();
                for (const auto& entry : t.characters_) {
                    ImGui::PushID(entry.id.c_str());
                    if (bui::menuItem(entry.name.c_str(), nullptr, entry.id == t.activeCharacter_)) openCharacter(t, entry.id);
                    ImGui::PopID();
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            if (bui::pulldown("Render")) {
                for (int i = 0; i < 5; ++i)
                    if (bui::menuItem(viewNames[i], nullptr, static_cast<int>(*t.frame_.view) == i))
                        *t.frame_.view = static_cast<RenderView>(i);
                ImGui::Separator();
                if (bui::menuItem("Reload Shaders")) t.frame_.renderer->updateShaders(true);
                if (bui::menuItem("VSync", nullptr, t.frame_.settings->vsync)) t.frame_.settings->vsync = !t.frame_.settings->vsync;
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            const float shadingWidth = 5 * px(22) + 4 * px(1);
            const float extraToggle = t.frame_.voice ? px(22) + px(4) : 0.0f;
            alignRight(shadingWidth + px(22) + extraToggle + px(10));
            if (t.frame_.voice) {
                if (bui::toolButton("##prompt_toggle", Icon::Chat, t.promptBoxVisible_,
                                    "Prompt Box\nShow or hide the message prompt box in the viewport."))
                    t.promptBoxVisible_ = !t.promptBoxVisible_;
                ImGui::SameLine(0, px(4));
            }
            if (bui::toolButton("##overlay", Icon::Overlay, t.performanceOverlayVisible_,
                                "Viewport Overlays\nShow the frame rate over the viewport."))
                t.performanceOverlayVisible_ = !t.performanceOverlayVisible_;
            ImGui::SameLine(0, px(10));
            int view = static_cast<int>(*t.frame_.view);
            if (bui::iconSegments("##shading", &view, viewIcons, viewTips, 5)) *t.frame_.view = static_cast<RenderView>(view);
            bui::endHeader();
            ImGui::Dummy({0, 0});
        }
        ImGui::End();

        // Tool shelf with the one action that needs the camera: frame the model.
        const float size = px(30);
        ImGui::SetNextWindowPos({static_cast<float>(v.x) + px(8), static_cast<float>(v.y) + px(38)});
        ImGui::SetNextWindowSize({size + px(6), size + px(6)});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {px(3), px(3)});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, bui::color(0x0b0b0bcc));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, px(6));
        if (ImGui::Begin("##viewport_tools", nullptr, flags & ~ImGuiWindowFlags_NoBackground)) {
            const std::string frame = bindingName(t, StudioAction::Frame);
            if (bui::toolButton("##frame", Icon::Frame, false,
                                ("Frame Model  (" + frame + ")\nCenter the camera on her.").c_str(), size))
                t.frameRequested_ = true;
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();

        // Floating message prompt box centered at the bottom of the viewport, reusing Card mode's graphite shell.
        if (t.frame_.voice && t.promptBoxVisible_ && v.width >= px(260) && v.height >= px(160)) {
            auto* voice = t.frame_.voice;
            const float boxW = std::floor(std::clamp(static_cast<float>(v.width) - px(48), px(260), px(580)));
            const float boxH = std::floor(px(86));
            const float x = std::floor(static_cast<float>(v.x) + (static_cast<float>(v.width) - boxW) * 0.5f);
            const float y = std::floor(static_cast<float>(v.y) + static_cast<float>(v.height) - boxH - px(16));
#ifdef _WIN32
            CardSettings promptCard;
            promptCard.graphite = true;
            promptCard.shadow = true;
            promptCard.innerOutline = true;
            promptCard.padding = std::max(3, static_cast<int>(std::lround(px(4))));
            promptCard.rounding = static_cast<int>(std::lround(px(20)));
            promptCard.backdrop = {0x11 / 255.0f, 0x11 / 255.0f, 0x14 / 255.0f};
            promptCard.backdropOpacity = 0.96f;
            promptCard.opacity = 1.0f;
            const int margin = DesktopOverlay::cardMargin(promptCard);
            const int texW = static_cast<int>(boxW) + 2 * margin;
            const int texH = static_cast<int>(boxH) + 2 * margin;
            if (!t.promptCardTexture_ || t.promptCardWidth_ != texW || t.promptCardHeight_ != texH) {
                std::vector<std::uint8_t> pixels(static_cast<std::size_t>(texW) * static_cast<std::size_t>(texH) * 4, 0);
                DesktopOverlay::composeCard({texW, texH, pixels.data()}, promptCard);
                // composeCard writes premultiplied BGRA; convert to straight RGBA for ImGui's alpha blending.
                for (std::size_t i = 0; i < pixels.size(); i += 4) {
                    const std::uint8_t b = pixels[i + 0];
                    const std::uint8_t g = pixels[i + 1];
                    const std::uint8_t r = pixels[i + 2];
                    const std::uint8_t a = pixels[i + 3];
                    if (a > 0) {
                        pixels[i + 0] = static_cast<std::uint8_t>(std::min(255, static_cast<int>(r) * 255 / a));
                        pixels[i + 1] = static_cast<std::uint8_t>(std::min(255, static_cast<int>(g) * 255 / a));
                        pixels[i + 2] = static_cast<std::uint8_t>(std::min(255, static_cast<int>(b) * 255 / a));
                    } else {
                        pixels[i + 0] = pixels[i + 1] = pixels[i + 2] = 0;
                    }
                }
                if (!t.promptCardTexture_) glGenTextures(1, &t.promptCardTexture_);
                glBindTexture(GL_TEXTURE_2D, t.promptCardTexture_);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, texW, texH, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                glBindTexture(GL_TEXTURE_2D, 0);
                t.promptCardWidth_ = texW;
                t.promptCardHeight_ = texH;
            }
#else
            const int margin = 0;
#endif
            constexpr auto promptFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                                         ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing;
            ImGui::SetNextWindowPos({x - static_cast<float>(margin), y - static_cast<float>(margin)});
            ImGui::SetNextWindowSize({boxW + static_cast<float>(2 * margin), boxH + static_cast<float>(2 * margin)});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
            const bool promptOpen = ImGui::Begin("##viewport_prompt", nullptr, promptFlags);
            ImGui::PopStyleVar();
            if (promptOpen) {
                auto* list = ImGui::GetWindowDrawList();
                const ImVec2 winMin{x - static_cast<float>(margin), y - static_cast<float>(margin)};
                const ImVec2 winMax{x + boxW + static_cast<float>(margin), y + boxH + static_cast<float>(margin)};
#ifdef _WIN32
                if (t.promptCardTexture_) {
                    list->AddImage(static_cast<ImTextureID>(static_cast<std::uintptr_t>(t.promptCardTexture_)),
                                   winMin, winMax, {0.0f, 1.0f}, {1.0f, 0.0f});
                }
#else
                list->AddRectFilled({x, y}, {x + boxW, y + boxH}, bui::color(theme::panel, 0.96f), px(20));
                list->AddRect({x, y}, {x + boxW, y + boxH}, bui::color(theme::outline), px(20), 0, px(1));
#endif

                const auto active = std::ranges::find(t.characters_, t.activeCharacter_, &CharacterEntry::id);
                const std::string charName = active != t.characters_.end() ? active->name : "Cissia";
                const std::string placeholder = "Ask " + charName + " anything...";

                const float padX = px(18);
                const float padTop = px(14);
                ImGui::SetCursorScreenPos({x + padX, y + padTop});
                ImGui::SetNextItemWidth(boxW - padX * 2.0f);
                ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_Text, bui::color(theme::text));
                ImGui::PushStyleColor(ImGuiCol_TextDisabled, bui::color(theme::textDim));
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, px(3)});
                static bool refocusPrompt = false;
                if (refocusPrompt) {
                    ImGui::SetKeyboardFocusHere();
                    refocusPrompt = false;
                }
                const bool enterPressed = ImGui::InputTextWithHint(
                    "##studio_prompt_input", placeholder.c_str(), t.promptDraft_.data(), t.promptDraft_.size(),
                    ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(7);

                // Bottom row inside the card: character/status on the left, minimal mic icon & circular send button on the right.
                const float footerCenterY = y + boxH - px(24);
                const bool busy = voice->replyInProgress();
                const std::uint32_t dotColor = busy ? theme::warning : (voice->muteMicrophone ? theme::textMuted : theme::selection);
                list->AddCircleFilled({x + padX + px(4), footerCenterY}, px(3.5f), bui::color(dotColor), 16);
                const std::string footerText = charName + "  -  " + voice->status();
                const ImVec2 footerSize = ImGui::CalcTextSize(footerText.c_str());
                list->AddText({x + padX + px(14), footerCenterY - footerSize.y * 0.5f}, bui::color(theme::textDim),
                              footerText.c_str());

                const std::string_view draftView(t.promptDraft_.data());
                const bool hasText = std::ranges::any_of(draftView, [](unsigned char ch) { return !std::isspace(ch); });

                // Circular send button on the far right (matching the screenshot's crisp circular button).
                const float sendSize = px(28);
                const ImVec2 sendPos{x + boxW - padX - sendSize, footerCenterY - sendSize * 0.5f};
                ImGui::SetCursorScreenPos(sendPos);
                const bool sendClicked = ImGui::InvisibleButton("##studio_prompt_send", {sendSize, sendSize});
                const bool sendHovered = ImGui::IsItemHovered();
                const ImVec2 sendCenter = sendPos + ImVec2(sendSize * 0.5f, sendSize * 0.5f);
                const ImU32 circleFill = hasText
                    ? (sendHovered ? bui::color(0xffffffff) : bui::color(0xececf0ff))
                    : (sendHovered ? bui::color(0x2e2e34ff) : bui::color(0x222227ff));
                list->AddCircleFilled(sendCenter, sendSize * 0.5f, circleFill, 28);
                const ImU32 arrowTint = hasText ? bui::color(0x0b0b0dff) : bui::color(theme::textDim);
                const float a = px(4.5f);
                list->AddLine({sendCenter.x, sendCenter.y + a}, {sendCenter.x, sendCenter.y - a}, arrowTint, px(1.8f));
                list->AddLine({sendCenter.x - a * 0.85f, sendCenter.y - a * 0.1f}, {sendCenter.x, sendCenter.y - a},
                              arrowTint, px(1.8f));
                list->AddLine({sendCenter.x + a * 0.85f, sendCenter.y - a * 0.1f}, {sendCenter.x, sendCenter.y - a},
                              arrowTint, px(1.8f));
                bui::hint("Send message  (Enter)");

                // Clean icon-only mic toggle just left of the send button (no solid square fill).
                const float micSize = px(26);
                const ImVec2 micPos{sendPos.x - micSize - px(8), footerCenterY - micSize * 0.5f};
                ImGui::SetCursorScreenPos(micPos);
                if (ImGui::InvisibleButton("##studio_prompt_mic", {micSize, micSize})) {
                    voice->muteMicrophone = !voice->muteMicrophone;
                    saveVoice(t);
                }
                const bool micHovered = ImGui::IsItemHovered();
                const ImVec2 micCenter = micPos + ImVec2(micSize * 0.5f, micSize * 0.5f);
                if (micHovered) list->AddCircleFilled(micCenter, micSize * 0.5f, bui::color(0xffffff18), 24);
                const ImU32 micTint = voice->muteMicrophone
                    ? bui::color(theme::textMuted)
                    : bui::color(micHovered ? theme::text : theme::textDim);
                bui::drawIcon(list, Icon::Microphone, micCenter, px(14), micTint);
                if (voice->muteMicrophone) {
                    const float r = px(6.5f);
                    list->AddLine({micCenter.x - r, micCenter.y + r}, {micCenter.x + r, micCenter.y - r},
                                  bui::color(theme::warning), px(1.6f));
                }
                bui::hint(voice->muteMicrophone ? "Unmute microphone" : "Mute microphone");

                if ((enterPressed || sendClicked) && hasText) {
                    guarded(t, [&] { voice->sendMessage(draftView); });
                    t.promptDraft_.fill('\0');
                    if (enterPressed) refocusPrompt = true;
                }
            }
            ImGui::End();
        }
    }

    // ----- Layout --------------------------------------------------------------------------------------
    static void buildDock(TuningPanel& t, int index, ImVec2 size) {
        const ImGuiID root = dockId(index);
        const auto& a = workspaceAreas[static_cast<std::size_t>(index)];
        ImGui::DockBuilderRemoveNode(root);
        ImGui::DockBuilderAddNode(root, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(root, size);
        ImGuiID center = root;
        const auto fraction = [&](float pixels, float of) { return std::clamp(pixels / std::max(1.0f, of), 0.12f, 0.6f); };
        const float side = px(340);
        (void)t;
        switch (index) {
        case 0: {
            ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, fraction(side, size.x), nullptr, &center);
            ImGuiID timeline = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, fraction(px(150), size.y), nullptr, &center);
            ImGui::DockBuilderDockWindow(a[0].name, right);
            ImGui::DockBuilderDockWindow(a[1].name, timeline);
            break;
        }
        case 1: {
            ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, fraction(px(380), size.x), nullptr, &center);
            ImGui::DockBuilderDockWindow(a[0].name, right);
            break;
        }
        case 2: {
            ImGuiID timeline = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, fraction(px(190), size.y), nullptr, &center);
            ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, fraction(side, size.x - px(240)), nullptr, &center);
            ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, fraction(px(240), size.x - side), nullptr, &center);
            ImGui::DockBuilderDockWindow(a[0].name, left);
            ImGui::DockBuilderDockWindow(a[1].name, right);
            ImGui::DockBuilderDockWindow(a[2].name, timeline);
            break;
        }
        default: {
            ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, fraction(side, size.x), nullptr, &center);
            ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.5f, nullptr, &center);
            ImGui::DockBuilderDockWindow(a[0].name, left);
            ImGui::DockBuilderDockWindow(a[1].name, right);
            break;
        }
        }
        ImGui::DockBuilderFinish(root);
        ImGui::MarkIniSettingsDirty();
    }

    // The window background between and around the areas, with the viewport cut out and rounded.
    static void paintGaps(TuningPanel& t, ImDrawList* list, ImVec2 origin, ImVec2 size) {
        const ImU32 gap = bui::color(theme::editorBorder);
        const ImVec2 min = origin, max = origin + size;
        const ImVec2 vmin(static_cast<float>(t.viewport_.x), static_cast<float>(t.viewport_.y));
        const ImVec2 vmax(vmin.x + t.viewport_.width, vmin.y + t.viewport_.height);
        if (t.viewport_.width <= 0 || t.viewport_.height <= 0) return;
        list->AddRectFilled(min, {max.x, vmin.y}, gap);
        list->AddRectFilled({min.x, vmax.y}, max, gap);
        list->AddRectFilled({min.x, vmin.y}, {vmin.x, vmax.y}, gap);
        list->AddRectFilled({vmax.x, vmin.y}, {max.x, vmax.y}, gap);
        // Round the render's corners to match the other areas.
        const float r = px(6);
        const ImVec2 corners[4]{vmin, {vmax.x, vmin.y}, vmax, {vmin.x, vmax.y}};
        const ImVec2 dirs[4]{{1, 1}, {-1, 1}, {-1, -1}, {1, -1}};
        for (int i = 0; i < 4; ++i) {
            const ImVec2 c = corners[i], d = dirs[i];
            list->PathLineTo(c);
            list->PathLineTo(c + ImVec2(d.x * r, 0));
            for (int s = 0; s <= 8; ++s) {
                const float a = IM_PI * 0.5f * static_cast<float>(s) / 8.0f;
                const ImVec2 center = c + ImVec2(d.x * r, d.y * r);
                list->PathLineTo(center + ImVec2(-d.x * std::sin(a) * r, -d.y * std::cos(a) * r));
            }
            list->PathFillConvex(gap);
        }
    }

    static void draw(TuningPanel& t) {
        auto& io = ImGui::GetIO();
        t.saveViewOptions();
        // Keep every workspace's layout alive while the panels are hidden.
        const bool drawable = t.viewport_.width > 0 && t.viewport_.height > 0;
        const float titleHeight = titleBarHeight();
        if (drawable) {
            titleBar(t, titleHeight);
            const int below = static_cast<int>(titleHeight);
            t.viewport_.y = below;
            t.viewport_.height = std::max(0, t.viewport_.height - below);
        }
        if (!t.visible_ || !drawable) {
            for (int i = 0; i < 4; ++i)
                if (ImGui::DockBuilderGetNode(dockId(i))) ImGui::DockSpace(dockId(i), {}, dockFlags | ImGuiDockNodeFlags_KeepAliveOnly);
            return;
        }
        if (t.tab_ < 0 || !tabAvailable(t, t.tab_)) t.tab_ = t.frame_.voice ? TabCharacter : TabRender;
        if (t.status_ != t.lastStatus_) {
            t.lastStatus_ = t.status_;
            t.statusTime_ = ImGui::GetTime();
        }
        t.frameTimes_[static_cast<std::size_t>(t.frameIndex_)] = io.DeltaTime * 1000.0f;
        t.frameIndex_ = (t.frameIndex_ + 1) % 120;
        hoveredArea = -1;
        t.shortcutRowClicked_ = false;
        const bool cancelRecording = t.recordingId_ >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left);

        const float top = titleHeight + topBarHeight(), bottom = statusBarHeight();
        topBar(t, titleHeight, topBarHeight());
        statusBar(t, bottom);

        // Host window that holds the active workspace's dock layout.
        const ImVec2 hostPos(0, top);
        const ImVec2 hostSize(io.DisplaySize.x, std::max(1.0f, io.DisplaySize.y - top - bottom));
        ImGui::SetNextWindowPos(hostPos);
        ImGui::SetNextWindowSize(hostSize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {px(3), px(3)});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::Begin("##StudioWorkspace", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoNavFocus);
        ImGui::PopStyleVar(2);
        paintGaps(t, ImGui::GetWindowDrawList(), hostPos, hostSize);
        const ImVec2 dockSize = ImGui::GetContentRegionAvail();
        for (int i = 0; i < 4; ++i) {
            const ImGuiID id = dockId(i);
            if (i == t.workspace_) {
                if (t.resetLayout_ || !ImGui::DockBuilderGetNode(id)) buildDock(t, i, dockSize);
                ImGui::DockSpace(id, dockSize, dockFlags);
            } else if (ImGui::DockBuilderGetNode(id)) {
                ImGui::DockSpace(id, dockSize, dockFlags | ImGuiDockNodeFlags_KeepAliveOnly);
            }
        }
        t.resetLayout_ = false;
        ImGui::End();

        // The central node is the hole the OpenGL render fills and camera input passes through.
        if (const auto* center = ImGui::DockBuilderGetCentralNode(dockId(t.workspace_))) {
            const auto x = static_cast<int>(center->Pos.x);
            const auto y = static_cast<int>(center->Pos.y);
            t.viewport_ = {x, y, static_cast<int>(center->Pos.x + center->Size.x) - x,
                           static_cast<int>(center->Pos.y + center->Size.y) - y};
        }

        for (const auto& area : workspaceAreas[static_cast<std::size_t>(t.workspace_)]) {
            if (area.kind == Kind::Timeline) continue; // Drawn by drawPlayback, which owns the clip, time and pause state.
            if (bui::beginArea(area.name)) {
                if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) hoveredArea = static_cast<int>(area.kind);
                switch (area.kind) {
                case Kind::Properties: drawProperties(t); break;
                case Kind::ClipLibrary: drawClipLibrary(t); break;
                case Kind::TextEditor: drawTextEditor(t); break;
                default: break;
                }
            }
            bui::endArea();
        }
        viewportOverlay(t);
        saveAsModal(t);
        SettingsUi::draw(t);
        if (t.recordingId_ >= 0 && (cancelRecording && !t.shortcutRowClicked_)) {
            t.recordingId_ = -1;
            t.recordingShortcut_ = t.editingShortcut_ = false;
        }
        if (!t.shortcutEditorDrawn_) t.recordingId_ = -1;
    }

    static bool playback(TuningPanel& t, const Avatar& avatar, std::size_t& clip, float& time, bool& paused, bool& looping) {
        bool seeked = false;
        if (t.clipRequest_ && avatar.clipCount()) {
            const auto requested = std::exchange(t.clipRequest_, std::nullopt);
            if (*requested < avatar.clipCount()) {
                clip = *requested;
                time = 0.0f;
                if (std::exchange(t.clipPlayRequest_, false)) paused = false;
                seeked = true;
            }
        } else {
            t.clipRequest_.reset();
            t.clipPlayRequest_ = false;
        }
        if (!t.timelineVisible_) return seeked;
        for (const auto& area : workspaceAreas[static_cast<std::size_t>(t.workspace_)]) {
            if (area.kind != Kind::Timeline) continue;
            if (bui::beginArea(area.name)) {
                if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) hoveredArea = static_cast<int>(Kind::Timeline);
                seeked |= drawTimeline(t, avatar, clip, time, paused, looping);
            }
            bui::endArea();
        }
        return seeked;
    }

    static void performanceOverlay(TuningPanel& t) {
        if (!t.performanceOverlayVisible_ || t.viewport_.width <= 0 || t.viewport_.height <= 0 || !t.frame_.modelName) return;
        const float offset = t.visible_ ? px(40) : px(12);
        ImGui::SetNextWindowPos({t.viewport_.x + px(t.visible_ ? 50.0f : 12.0f), t.viewport_.y + offset});
        constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                               ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus |
                               ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground;
        if (ImGui::Begin("##PerformanceOverlay", nullptr, flags)) {
            const auto shadowText = [](const char* text, ImU32 color) {
                const ImVec2 at = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddText(at + ImVec2(1, 1), bui::color(0x000000b0), text);
                ImGui::GetWindowDrawList()->AddText(at, color, text);
                ImGui::Dummy(ImGui::CalcTextSize(text));
            };
            shadowText(t.frame_.modelName->c_str(), bui::color(theme::text));
            if (t.frame_.view && *t.frame_.view != RenderView::Final)
                shadowText((std::string("Preview: ") + viewNames[static_cast<int>(*t.frame_.view)]).c_str(), bui::color(0x8ab4f8ff));
            const float fps = ImGui::GetIO().Framerate;
            char line[96];
            if (fps > 0.0f) std::snprintf(line, sizeof(line), "%.0f fps  ·  %.2f ms", fps, 1000.0f / fps);
            else std::snprintf(line, sizeof(line), "Measuring frame rate");
            shadowText(line, bui::color(theme::textDim));
            shadowText(("GPU  " + t.gpuMemoryLine()).c_str(), bui::color(theme::textDim));
        }
        ImGui::End();
    }
};

int StudioUi::hoveredArea = -1;

void TuningPanel::rescaleLayout(float ratio) {
    for (int i = 0; i < 4; ++i) scaleDockSplits(ImGui::DockBuilderGetNode(dockId(i)), ratio);
}

void TuningPanel::draw(RenderSettings& settings, RenderView& view, Renderer& renderer, const Avatar& avatar,
                       std::size_t clip, VoiceControls* voice, const std::string& modelName, AnimationRoles* roles) {
    frame_ = {&settings, &view, &renderer, &avatar, clip, voice, &modelName, roles};
    StudioUi::draw(*this);
}

bool TuningPanel::drawPlayback(const Avatar& avatar, std::size_t& clip, float& time, bool& paused, bool& looping) {
    frame_.clip = clip;
    return StudioUi::playback(*this, avatar, clip, time, paused, looping);
}

void TuningPanel::drawPerformanceOverlay() { StudioUi::performanceOverlay(*this); }

} // namespace waifu
