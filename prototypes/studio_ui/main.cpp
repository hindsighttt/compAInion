// WaifuAI Studio UI prototype: a Blender-style layout built on Dear ImGui.
// Standalone: no avatar, renderer or voice. Settings are real RenderSettings, everything else is mock state.

#define IMGUI_DEFINE_MATH_OPERATORS
#include "bui.hpp"
#include "render_settings.hpp"
#include "render_settings_fields.hpp"
#include "avatar.hpp"
#include "character_profile.hpp"
#include "renderer.hpp"

#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <imgui_internal.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using bui::Icon;
using bui::px;
namespace theme = bui::theme;

namespace {

// ---------------------------------------------------------------------------------------------
// Mock application state

enum class Editor { Viewport, Outliner, Properties, Timeline, TextEditor, ClipLibrary, Count };
constexpr const char* editorNames[]{"3D Viewport", "Outliner", "Properties", "Timeline", "Text Editor", "Clip Library"};
constexpr Icon editorIcons[]{Icon::Viewport3D, Icon::Outliner, Icon::Properties, Icon::Timeline, Icon::TextEditor,
                             Icon::ClipLibrary};

enum Tab { TabRender, TabLighting, TabLook, TabCharacter, TabVoice, TabMicrophone, TabAnimation, TabDesktop,
           TabShortcuts, TabDiagnostics, TabCount };
struct TabInfo {
    const char* name;
    Icon icon;
    std::uint32_t tint;
    bool groupEnd;
};
constexpr TabInfo tabs[]{
    {"Render", Icon::Render, theme::iconScene, false},
    {"Lighting", Icon::Sun, theme::iconFolder, false},
    {"Toon Style", Icon::Look, theme::iconShading, true},
    {"Personality", Icon::Personality, theme::iconObject, false},
    {"Voice", Icon::Voice, theme::iconData, false},
    {"Microphone", Icon::Microphone, theme::iconData, true},
    {"Animation", Icon::Animation, theme::iconModifier, true},
    {"Desktop", Icon::Desktop, theme::iconScene, false},
    {"Shortcuts", Icon::Keyboard, theme::iconScene, true},
    {"Diagnostics", Icon::Diagnostics, theme::iconScene, false},
};

enum Selection { SelCharacter, SelBody, SelCamera, SelKeyLight, SelFillLight, SelFloor, SelClip, SelNone };

struct Clip {
    const char* name;
    float seconds;
    std::size_t index;  // Clip index in the loaded model.
};
// Placeholder clips until a model loads, then the model's own clips (facial clips left out).
std::vector<std::string> clipNames;
std::vector<Clip> clips;
int clipCount = 0;
constexpr float fps = 30.0f;

void setClips(const std::vector<std::pair<std::string, float>>& list, const std::vector<std::size_t>& indices) {
    clipNames.clear();
    for (const auto& entry : list) clipNames.push_back(entry.first);
    clips.clear();
    for (std::size_t i = 0; i < list.size(); ++i) clips.push_back({clipNames[i].c_str(), list[i].second, indices[i]});
    clipCount = static_cast<int>(clips.size());
}

void setMockClips() {
    const std::vector<std::pair<std::string, float>> mock{
        {"Idle_Breathing", 6.0f}, {"Thinking_ChinTap", 4.2f}, {"Wave_Hello", 2.8f}, {"Shy_Fidget", 3.4f},
        {"Surprised_Jump", 1.9f}, {"Laugh_Small", 2.4f}, {"Nod_Yes", 1.2f}, {"Head_Tilt", 1.6f},
        {"Sit_Floor_Loop", 8.0f}, {"Sleep_Curl", 10.0f}};
    std::vector<std::size_t> indices(mock.size());
    for (std::size_t i = 0; i < indices.size(); ++i) indices[i] = i;
    setClips(mock, indices);
}

// Saved characters (names for the UI) and the model that is loaded now.
std::vector<std::string> characterNames{"Cissia", "Velina", "Jane"};
std::vector<const char*> characters;

void setCharacters(std::vector<std::string> names) {
    characterNames = std::move(names);
    characters.clear();
    for (const auto& name : characterNames) characters.push_back(name.c_str());
}

struct Model {
    std::unique_ptr<waifu::CharacterLibrary> library;
    std::vector<waifu::CharacterEntry> entries;
    std::unique_ptr<waifu::Avatar> avatar;
    waifu::Renderer* renderer = nullptr;
    waifu::Bounds bounds{};
    float radius = 1.0f;
    std::string path = "No model";
    int loaded = -1;
    float previewTime = 0.0f;
    bool viewportVisible = false;
    ImRect viewport;
};
Model model;

// glTF models are Y-up; the prototype's viewport works Z-up like Blender.
glm::vec3 toZup(glm::vec3 v) { return {v.x, -v.z, v.y}; }
glm::vec3 toYup(glm::vec3 v) { return {v.x, v.z, -v.y}; }
float minDistance() { return model.avatar ? model.radius * 0.15f : 0.6f; }
float maxDistance() { return model.avatar ? model.radius * 25.0f : 40.0f; }
constexpr const char* views[]{"Final", "Ambient Occlusion", "View Normals", "Scene Depth", "Shadow Depth"};
constexpr Icon viewIcons[]{Icon::ViewFinal, Icon::ViewAO, Icon::ViewNormals, Icon::ViewDepth, Icon::ViewShadow};
constexpr const char* workspaces[]{"Layout", "Look Dev", "Animation", "Companion"};

struct Area {
    const char* name;
    Editor editor;
};

struct State {
    waifu::RenderSettings settings;
    int view = 0;
    int workspace = 0;
    int tab = TabRender;
    int selection = SelCharacter;
    int character = 0;
    int mode = 0;

    // Viewport camera (Z up, like Blender).
    float yaw = -0.95f, pitch = 0.22f, distance = 4.4f;
    glm::vec3 target{0.0f, 0.0f, 0.85f};
    float goalYaw = -0.95f, goalPitch = 0.22f;
    bool animatingView = false;
    bool ortho = false;
    int tool = 0;
    bool perfOverlay = true;
    bool showCharacter = true, showCamera = true, showKey = true, showFill = true;

    // Timeline.
    int clip = 0;
    float time = 0.0f;
    bool playing = true;
    bool looping = true;

    // Companion.
    std::vector<char> prompt = std::vector<char>(16384, '\0');
    bool emotions = true, animationControl = true, gestures = true, holdGestures = false, duckApps = false;
    int duckAmount = 75;
    bool screenAccess = false, clipboardAccess = false, fullDisk = false;
    int permissions = 0;
    char characterName[81] = "Cissia";

    // Voice.
    int fishModel = 0, fishQuality = 0;
    float speechSpeed = 1.0f;
    char voiceId[65] = "8ef4a238714b45718ce04243307c57a7";
    int volume = 80, replyDelay = 350;
    bool muteVoice = false, bufferReply = true;

    // Microphone.
    int microphone = 0, talkMode = 1;
    bool muteMicrophone = false, microphoneOverlay = true;

    // Animation.
    bool animateReplies = true, waitForLoopEnd = true;
    int replyTransition = 0, transitionMotion = 40, idleRole = 0, thinkingRole = 1;
    float playbackSpeed = 1.0f;

    // Desktop.
    bool cornerPeek = true, listenWithPeek = false, startWithWindows = false;
    int corner = 3, peekSize = 440, activation = 0;
    float centerColor[3]{0.58f, 0.82f, 0.97f}, edgeColor[3]{0.34f, 0.59f, 0.85f};
    float peekOpacity = 0.66f, feather = 0.72f, gradientSize = 1.0f, alphaFalloff = 1.0f, colorFalloff = 1.0f;
    float portraitZoom = 1.0f, portraitHeight = 0.0f, bottomFade = 0.15f;
    bool thoughtBubble = true, thoughtTail = true;
    int thoughtStyle = 0, thoughtWidth = 72, thoughtText = 17, thoughtPadding = 12, thoughtRounding = 18;
    float thoughtOpacity = 0.94f;
    float thoughtBackground[3]{0.09f, 0.11f, 0.16f}, thoughtTextColor[3]{0.96f, 0.97f, 1.0f},
          thoughtBorder[3]{0.53f, 0.63f, 0.84f};

    // Shortcuts.
    std::array<std::string, 11> shortcuts{"F1", "F2", "F3", "F5", "R", "Space", "Tab", "Escape",
                                          "Ctrl+Shift+F4", "Ctrl+Shift+F8", "Ctrl+Shift+V"};
    int recording = -1;

    char outlinerFilter[64]{};
    char propertySearch[64]{};
    char clipFilter[64]{};
    std::array<float, 120> frameTimes{};
    int frameIndex = 0;
    std::string report;
    double reportTime = -10.0;
    Editor hovered = Editor::Viewport;
    std::string activeRow = "Cissia";
    bool pinned = false;
    bool resetLayout = false;
    std::map<std::string, Editor> areaEditors;
    std::string gpu;
};

State state;

void report(std::string text) {
    state.report = std::move(text);
    state.reportTime = ImGui::GetTime();
}

const char* selectionName() {
    switch (state.selection) {
    case SelCharacter: return characters[state.character];
    case SelBody: return "Body";
    case SelCamera: return "Camera";
    case SelKeyLight: return "Key Light";
    case SelFillLight: return "Fill Light";
    case SelFloor: return "Floor";
    case SelClip: return clips[state.clip].name;
    default: return "Scene";
    }
}

void select(int selection, const char* row = nullptr) {
    state.selection = selection;
    if (row) state.activeRow = row;
    else if (selection == SelClip) state.activeRow = clips[state.clip].name;
    else state.activeRow = selection == SelNone ? "" : selectionName();
    if (state.pinned) return;
    switch (selection) {
    case SelCharacter: state.tab = TabCharacter; break;
    case SelBody: state.tab = TabLook; break;
    case SelCamera: state.tab = TabRender; break;
    case SelKeyLight:
    case SelFillLight: state.tab = TabLighting; break;
    case SelFloor: state.tab = TabRender; break;
    case SelClip: state.tab = TabAnimation; break;
    default: break;
    }
}

int frameCount() { return std::max(1, static_cast<int>(clips[state.clip].seconds * fps)); }

void frameModel() {
    if (model.avatar) {
        // Same framing as Studio's Camera::frame: centered, three radii away, slightly to her left.
        state.target = toZup((model.bounds.min + model.bounds.max) * 0.5f);
        state.distance = model.radius * 3.0f;
        state.goalYaw = -IM_PI * 0.5f + 0.15f;
        state.goalPitch = 0.12f;
    } else {
        state.target = {0.0f, 0.0f, 0.85f};
        state.distance = 4.4f;
        state.goalYaw = -0.95f;
        state.goalPitch = 0.22f;
    }
    state.animatingView = true;
}

void snapView(float yaw, float pitch) {
    state.goalYaw = yaw;
    state.goalPitch = pitch;
    // Take the short way round.
    while (state.goalYaw - state.yaw > IM_PI) state.goalYaw -= 2 * IM_PI;
    while (state.goalYaw - state.yaw < -IM_PI) state.goalYaw += 2 * IM_PI;
    state.animatingView = true;
}

// ---------------------------------------------------------------------------------------------
// Workspaces: each one is its own dock layout, like Blender's screens.

struct Workspace {
    std::vector<Area> areas;
    ImGuiID dock = 0;
};
std::array<Workspace, 4> workspaceLayouts;

void buildLayouts() {
    workspaceLayouts[0].areas = {{"Viewport##layout", Editor::Viewport},
                                 {"Properties##layout", Editor::Properties}, {"Timeline##layout", Editor::Timeline}};
    workspaceLayouts[1].areas = {{"Viewport##lookdev", Editor::Viewport},
                                 {"Properties##lookdev", Editor::Properties}};
    workspaceLayouts[2].areas = {{"Clips##anim", Editor::ClipLibrary}, {"Viewport##anim", Editor::Viewport},
                                 {"Properties##anim", Editor::Properties}, {"Timeline##anim", Editor::Timeline}};
    workspaceLayouts[3].areas = {{"Text##companion", Editor::TextEditor}, {"Viewport##companion", Editor::Viewport},
                                 {"Properties##companion", Editor::Properties}};
    for (int i = 0; i < 4; ++i) {
        workspaceLayouts[i].dock = ImHashStr(workspaces[i]);
        for (const auto& area : workspaceLayouts[i].areas) state.areaEditors.emplace(area.name, area.editor);
    }
}

void buildDock(int index, ImVec2 size) {
    const ImGuiID root = workspaceLayouts[index].dock;
    const auto& a = workspaceLayouts[index].areas;
    ImGui::DockBuilderRemoveNode(root);
    ImGui::DockBuilderAddNode(root, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(root, size);
    ImGuiID center = root;
    const auto fraction = [&](float pixels, float of) { return std::clamp(pixels / of, 0.12f, 0.6f); };
    const float side = px(330);
    switch (index) {
    case 0: {
        ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, fraction(side, size.x), nullptr, &center);
        ImGuiID timeline = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, fraction(px(150), size.y), nullptr, &center);
        ImGui::DockBuilderDockWindow(a[0].name, center);
        ImGui::DockBuilderDockWindow(a[1].name, right);
        ImGui::DockBuilderDockWindow(a[2].name, timeline);
        break;
    }
    case 1: {
        ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, fraction(px(380), size.x), nullptr, &center);
        ImGui::DockBuilderDockWindow(a[0].name, center);
        ImGui::DockBuilderDockWindow(a[1].name, right);
        break;
    }
    case 2: {
        ImGuiID timeline = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, fraction(px(230), size.y), nullptr, &center);
        ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, fraction(side, size.x - px(230)), nullptr, &center);
        ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, fraction(px(240), size.x - side), nullptr, &center);
        ImGui::DockBuilderDockWindow(a[0].name, left);
        ImGui::DockBuilderDockWindow(a[1].name, center);
        ImGui::DockBuilderDockWindow(a[2].name, right);
        ImGui::DockBuilderDockWindow(a[3].name, timeline);
        break;
    }
    case 3: {
        ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, fraction(side, size.x), nullptr, &center);
        ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.5f, nullptr, &center);
        ImGui::DockBuilderDockWindow(a[0].name, left);
        ImGui::DockBuilderDockWindow(a[1].name, center);
        ImGui::DockBuilderDockWindow(a[2].name, right);
        break;
    }
    }
    ImGui::DockBuilderFinish(root);
}

// Editor type dropdown shared by every area header. Lets any area become any editor, as in Blender.
void editorSwitch(const char* areaName) {
    Editor& editor = state.areaEditors[areaName];
    // The prototype has no Outliner: the character, lights and clips are reachable from the other editors.
    const char* names[static_cast<int>(Editor::Count)];
    Icon icons[static_cast<int>(Editor::Count)];
    int map[static_cast<int>(Editor::Count)];
    int count = 0;
    for (int i = 0; i < static_cast<int>(Editor::Count); ++i) {
        if (static_cast<Editor>(i) == Editor::Outliner) continue;
        names[count] = editorNames[i];
        icons[count] = editorIcons[i];
        map[count++] = i;
    }
    const int chosen = bui::editorTypeMenu(editorIcons[static_cast<int>(editor)], names, icons, count);
    if (chosen >= 0) editor = static_cast<Editor>(map[chosen]);
}

// Places the next header widget so a group of `width` ends at the right edge.
void alignRight(float width) {
    const float right = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - px(6);
    const float x = right - width;
    if (x > ImGui::GetCursorScreenPos().x) {
        ImGui::SetCursorScreenPos({x, ImGui::GetCursorScreenPos().y});
    }
}

// ---------------------------------------------------------------------------------------------
// 3D viewport (drawn with ImDrawList; in the real app the OpenGL render fills this region)

struct Camera {
    glm::mat4 view, projection;
    glm::vec3 eye;
    ImRect rect;
    float near = 0.05f;

    bool project(glm::vec3 p, ImVec2& out, float* depth = nullptr) const {
        const glm::vec4 clip = projection * view * glm::vec4(p, 1.0f);
        if (clip.w <= near * 0.5f) return false;
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        out = {rect.Min.x + (ndc.x * 0.5f + 0.5f) * rect.GetWidth(), rect.Min.y + (0.5f - ndc.y * 0.5f) * rect.GetHeight()};
        if (depth) *depth = clip.w;
        return true;
    }

    // Line with clipping against the near plane.
    void line(ImDrawList* list, glm::vec3 a, glm::vec3 b, ImU32 tint, float width) const {
        glm::vec3 va = glm::vec3(view * glm::vec4(a, 1.0f));
        glm::vec3 vb = glm::vec3(view * glm::vec4(b, 1.0f));
        const float limit = -near;
        if (va.z > limit && vb.z > limit) return;
        if (va.z > limit) va = glm::mix(va, vb, (va.z - limit) / (va.z - vb.z));
        if (vb.z > limit) vb = glm::mix(vb, va, (vb.z - limit) / (vb.z - va.z));
        const auto toScreen = [&](glm::vec3 v) {
            const glm::vec4 clip = projection * glm::vec4(v, 1.0f);
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            return ImVec2(rect.Min.x + (ndc.x * 0.5f + 0.5f) * rect.GetWidth(), rect.Min.y + (0.5f - ndc.y * 0.5f) * rect.GetHeight());
        };
        list->AddLine(toScreen(va), toScreen(vb), tint, width);
    }
};

Camera makeCamera(const ImRect& rect) {
    Camera camera;
    camera.rect = rect;
    const glm::vec3 offset{std::cos(state.pitch) * std::cos(state.yaw), std::cos(state.pitch) * std::sin(state.yaw),
                           std::sin(state.pitch)};
    camera.eye = state.target + offset * state.distance;
    camera.view = glm::lookAt(camera.eye, state.target, {0, 0, 1});
    const float aspect = std::max(0.1f, rect.GetWidth() / std::max(1.0f, rect.GetHeight()));
    if (state.ortho) {
        const float h = state.distance * 0.42f;
        camera.projection = glm::ortho(-h * aspect, h * aspect, -h, h, -100.0f, 100.0f);
        camera.near = -50.0f;
    } else {
        camera.projection = glm::perspective(glm::radians(40.0f), aspect, camera.near, 200.0f);
    }
    return camera;
}

struct Box {
    glm::vec3 center, half;
    std::uint32_t tint;
};

// A plain mannequin standing in for the character model.
const std::vector<Box>& mannequin() {
    static const std::vector<Box> boxes{
        {{-0.1f, 0.0f, 0.42f}, {0.065f, 0.075f, 0.42f}, 0x9a9a9aff},
        {{0.1f, 0.0f, 0.42f}, {0.065f, 0.075f, 0.42f}, 0x9a9a9aff},
        {{-0.1f, -0.04f, 0.03f}, {0.07f, 0.12f, 0.03f}, 0x7d7d7dff},
        {{0.1f, -0.04f, 0.03f}, {0.07f, 0.12f, 0.03f}, 0x7d7d7dff},
        {{0.0f, 0.0f, 0.86f}, {0.2f, 0.13f, 0.1f}, 0x8a8a8aff},
        {{0.0f, 0.0f, 1.12f}, {0.16f, 0.1f, 0.17f}, 0xa5a5a5ff},
        {{0.0f, 0.0f, 1.31f}, {0.2f, 0.11f, 0.05f}, 0xa5a5a5ff},
        {{-0.25f, 0.0f, 1.1f}, {0.045f, 0.045f, 0.24f}, 0x9a9a9aff},
        {{0.25f, 0.0f, 1.1f}, {0.045f, 0.045f, 0.24f}, 0x9a9a9aff},
        {{0.0f, 0.0f, 1.4f}, {0.04f, 0.04f, 0.05f}, 0x9a9a9aff},
        {{0.0f, 0.0f, 1.55f}, {0.11f, 0.12f, 0.13f}, 0xb0b0b0ff},
        {{0.0f, 0.06f, 1.53f}, {0.125f, 0.09f, 0.17f}, 0x6f6f78ff},
    };
    return boxes;
}

// Draws the mannequin; returns true when `mouse` is over it.
bool drawMannequin(ImDrawList* list, const Camera& camera, glm::vec3 lightDir, bool selected, float sway, ImVec2 mouse) {
    struct Face {
        ImVec2 points[4];
        float depth;
        ImU32 fill;
    };
    std::vector<Face> faces;
    static const int corners[6][4]{{0, 1, 3, 2}, {4, 6, 7, 5}, {0, 4, 5, 1}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 5, 7, 3}};
    static const glm::vec3 normals[6]{{0, 0, -1}, {0, 0, 1}, {0, -1, 0}, {0, 1, 0}, {-1, 0, 0}, {1, 0, 0}};
    const glm::vec3 light = glm::normalize(lightDir);
    const float c = std::cos(sway), s = std::sin(sway);
    const auto rotate = [&](glm::vec3 p) { return glm::vec3(p.x * c - p.y * s, p.x * s + p.y * c, p.z); };
    for (const auto& box : mannequin()) {
        glm::vec3 v[8];
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 sign{(i & 4) ? 1.0f : -1.0f, (i & 2) ? 1.0f : -1.0f, (i & 1) ? 1.0f : -1.0f};
            v[i] = rotate(box.center + glm::vec3(sign.x * box.half.x, sign.y * box.half.y, sign.z * box.half.z));
        }
        // corners[] indexes x by bit 2, y by bit 1, z by bit 0.
        for (int f = 0; f < 6; ++f) {
            const glm::vec3 n = rotate(normals[f]);
            const glm::vec3 centerPoint = (v[corners[f][0]] + v[corners[f][1]] + v[corners[f][2]] + v[corners[f][3]]) * 0.25f;
            const glm::vec3 toEye = state.ortho ? -glm::vec3(glm::inverse(camera.view)[2]) * -1.0f : camera.eye - centerPoint;
            if (glm::dot(n, toEye) <= 0.0f) continue;
            Face face{};
            bool ok = true;
            for (int k = 0; k < 4 && ok; ++k) ok = camera.project(v[corners[f][k]], face.points[k]);
            if (!ok) continue;
            face.depth = glm::length(camera.eye - centerPoint);
            const float shade = 0.42f + 0.58f * std::max(0.0f, glm::dot(n, light));
            const ImVec4 base = ImGui::ColorConvertU32ToFloat4(IM_COL32((box.tint >> 24) & 0xff, (box.tint >> 16) & 0xff,
                                                                        (box.tint >> 8) & 0xff, 255));
            face.fill = ImGui::ColorConvertFloat4ToU32({base.x * shade, base.y * shade, base.z * shade, 1.0f});
            faces.push_back(face);
        }
    }
    std::sort(faces.begin(), faces.end(), [](const Face& a, const Face& b) { return a.depth > b.depth; });
    if (selected) {
        const float o = px(2.0f);
        const ImVec2 offsets[]{{-o, 0}, {o, 0}, {0, -o}, {0, o}, {-o * 0.7f, -o * 0.7f}, {o * 0.7f, -o * 0.7f},
                               {-o * 0.7f, o * 0.7f}, {o * 0.7f, o * 0.7f}};
        const ImU32 outline = bui::color(theme::activeObject);
        for (const auto& offset : offsets)
            for (const auto& face : faces) {
                const ImVec2 moved[4]{face.points[0] + offset, face.points[1] + offset, face.points[2] + offset, face.points[3] + offset};
                list->AddConvexPolyFilled(moved, 4, outline);
            }
    }
    bool hit = false;
    for (const auto& face : faces) {
        list->AddConvexPolyFilled(face.points, 4, face.fill);
        hit |= ImTriangleContainsPoint(face.points[0], face.points[1], face.points[2], mouse) ||
               ImTriangleContainsPoint(face.points[0], face.points[2], face.points[3], mouse);
    }
    return hit;
}

void drawCameraObject(ImDrawList* list, const Camera& camera, bool selected) {
    const glm::vec3 position{3.0f, -3.2f, 1.45f};
    const glm::vec3 forward = glm::normalize(glm::vec3(0, 0, 1.05f) - position);
    const glm::vec3 right = glm::normalize(glm::cross(forward, {0, 0, 1}));
    const glm::vec3 up = glm::cross(right, forward);
    const float d = 0.55f, w = 0.32f, h = 0.2f;
    const glm::vec3 base = position + forward * d;
    const glm::vec3 c[4]{base + right * w + up * h, base - right * w + up * h, base - right * w - up * h, base + right * w - up * h};
    const ImU32 tint = selected ? bui::color(theme::activeObject) : bui::color(0x0d0d0dff);
    const float width = px(1.4f);
    for (int i = 0; i < 4; ++i) {
        camera.line(list, position, c[i], tint, width);
        camera.line(list, c[i], c[(i + 1) % 4], tint, width);
    }
    // The "up" marker, skipped when the view is right next to the camera so it can't blow up.
    ImVec2 t[3];
    float d0 = 0, d1 = 0, d2 = 0;
    if (camera.project(base + up * (h + 0.04f) + right * 0.15f, t[0], &d0) && camera.project(base + up * (h + 0.04f) - right * 0.15f, t[1], &d1) &&
        camera.project(base + up * (h + 0.17f), t[2], &d2) && std::min({d0, d1, d2}) > 0.4f)
        list->AddTriangleFilled(t[0], t[1], t[2], tint);
}

void drawLight(ImDrawList* list, const Camera& camera, glm::vec3 direction, bool selected, bool fill) {
    const glm::vec3 position = glm::vec3(0, 0, 1.0f) + glm::normalize(direction) * 2.4f;
    ImVec2 screen;
    if (!camera.project(position, screen)) return;
    const ImU32 tint = selected ? bui::color(theme::activeObject) : bui::color(0x0d0d0dff);
    const ImU32 soft = selected ? bui::color(theme::activeObject, 0.6f) : bui::color(0x0d0d0d80);
    // Dashed drop line to the floor.
    ImVec2 ground;
    if (camera.project({position.x, position.y, 0.0f}, ground)) {
        const ImVec2 delta = ground - screen;
        const float length = std::sqrt(delta.x * delta.x + delta.y * delta.y);
        for (float t = 0.0f; t < length; t += px(8)) {
            const float a = t / length, b = std::min(1.0f, (t + px(4)) / length);
            list->AddLine(screen + delta * a, screen + delta * b, soft, px(1));
        }
    }
    camera.line(list, position, glm::vec3(0, 0, 1.0f) + glm::normalize(direction) * 1.6f, tint, px(1.4f));
    list->AddCircle(screen, px(fill ? 7.0f : 9.0f), tint, 24, px(1.5f));
    list->AddCircleFilled(screen, px(3), tint);
    if (!fill) list->AddCircle(screen, px(13), soft, 24, px(1));
}

void drawGrid(ImDrawList* list, const Camera& camera) {
    const int extent = 16;
    const glm::vec2 focus{state.target.x, state.target.y};
    for (int i = -extent; i <= extent; ++i) {
        for (int j = -extent; j < extent; ++j) {
            for (int axis = 0; axis < 2; ++axis) {
                const glm::vec3 a = axis == 0 ? glm::vec3(i, j, 0) : glm::vec3(j, i, 0);
                const glm::vec3 b = axis == 0 ? glm::vec3(i, j + 1, 0) : glm::vec3(j + 1, i, 0);
                if (i == 0) continue;  // Axis lines are drawn separately.
                const float distance = glm::length(glm::vec2((a + b) * 0.5f) - focus);
                const float fade = std::clamp(1.0f - distance / extent, 0.0f, 1.0f);
                if (fade <= 0.02f) continue;
                camera.line(list, a, b, bui::color(0x5b5b5bff, fade * fade), px(1));
            }
        }
    }
    camera.line(list, {-60, 0, 0}, {60, 0, 0}, bui::color(theme::axisX, 0.75f), px(1.4f));
    camera.line(list, {0, -60, 0}, {0, 60, 0}, bui::color(theme::axisY, 0.75f), px(1.4f));
}

// Navigation gizmo in the corner: click an axis to look along it, drag to orbit.
void drawGizmo(ImDrawList* list, const Camera& camera, ImVec2 center, float radius) {
    struct Axis {
        ImVec2 pos;
        float depth;
        int index;
        bool positive;
    };
    const glm::mat3 rotation(camera.view);
    std::array<Axis, 6> axes{};
    for (int i = 0; i < 3; ++i) {
        glm::vec3 dir(0.0f);
        dir[i] = 1.0f;
        const glm::vec3 v = rotation * dir;
        axes[i * 2] = {center + ImVec2(v.x, -v.y) * radius, v.z, i, true};
        axes[i * 2 + 1] = {center - ImVec2(v.x, -v.y) * radius, -v.z, i, false};
    }
    std::sort(axes.begin(), axes.end(), [](const Axis& a, const Axis& b) { return a.depth < b.depth; });
    const ImRect bounds(center - ImVec2(radius + px(12), radius + px(12)), center + ImVec2(radius + px(12), radius + px(12)));
    ImGui::SetCursorScreenPos(bounds.Min);
    ImGui::InvisibleButton("##gizmo", bounds.GetSize());
    const bool hovered = ImGui::IsItemHovered() || ImGui::IsItemActive();
    if (hovered) list->AddCircleFilled(center, radius + px(12), bui::color(0xffffff18), 40);
    static constexpr std::uint32_t colors[]{theme::axisX, theme::axisY, theme::axisZ};
    static constexpr const char* letters[]{"X", "Y", "Z"};
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    int hoveredAxis = -1;
    for (int k = 5; k >= 0; --k) {
        const ImVec2 d = mouse - axes[k].pos;
        if (d.x * d.x + d.y * d.y < px(10) * px(10)) {
            hoveredAxis = k;
            break;
        }
    }
    for (int k = 0; k < 6; ++k) {
        const auto& axis = axes[k];
        const std::uint32_t tint = colors[axis.index];
        const bool hot = k == hoveredAxis;
        if (axis.positive) {
            list->AddLine(center, axis.pos, bui::color(tint), px(2));
            list->AddCircleFilled(axis.pos, px(9), hot ? bui::lighten(tint, 50) : bui::color(tint), 20);
            const ImVec2 size = ImGui::CalcTextSize(letters[axis.index]);
            list->AddText(ImFloor(axis.pos - size * 0.5f), IM_COL32(20, 20, 20, 255), letters[axis.index]);
        } else {
            list->AddCircleFilled(axis.pos, px(8), bui::color(tint, hot ? 0.75f : 0.35f), 20);
            list->AddCircle(axis.pos, px(8), bui::color(tint, 0.9f), 20, px(1.2f));
        }
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
        const ImVec2 delta = ImGui::GetIO().MouseDelta;
        state.yaw -= delta.x * 0.01f;
        state.pitch = std::clamp(state.pitch + delta.y * 0.01f, -1.55f, 1.55f);
        state.animatingView = false;
    } else if (ImGui::IsItemDeactivated() && hoveredAxis >= 0 && !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left)) {
        const auto& axis = axes[hoveredAxis];
        const float sign = axis.positive ? 1.0f : -1.0f;
        if (axis.index == 0) snapView(sign > 0 ? 0.0f : IM_PI, 0.0f);
        if (axis.index == 1) snapView(sign > 0 ? IM_PI * 0.5f : -IM_PI * 0.5f, 0.0f);
        if (axis.index == 2) snapView(state.yaw, sign > 0 ? 1.5607f : -1.5607f);
    }
}

// Round translucent buttons under the gizmo; drag zoom and pan, click the others.
bool navButton(const char* id, Icon icon, ImVec2 center, bool active, const char* tip) {
    const float r = px(14);
    ImGui::SetCursorScreenPos(center - ImVec2(r, r));
    ImGui::InvisibleButton(id, {r * 2, r * 2});
    const bool hovered = ImGui::IsItemHovered() || ImGui::IsItemActive();
    auto* list = ImGui::GetWindowDrawList();
    list->AddCircleFilled(center, r, active ? bui::color(theme::selection) : bui::color(hovered ? 0xffffff30 : 0x00000040), 24);
    bui::drawIcon(list, icon, center, px(15), bui::color(0xffffffff, 0.9f));
    bui::hint(tip);
    return ImGui::IsItemClicked();
}

void viewportEditor(const char* areaName) {
    auto* window = ImGui::GetCurrentWindow();
    auto* list = window->DrawList;
    const ImRect area(window->Pos, window->Pos + window->Size);
    const float headerHeight = px(28);
    if (model.avatar) {
        // The real renderer fills this rectangle before ImGui draws on top.
        model.viewport = area;
        model.viewportVisible = true;
    } else {
        list->AddRectFilled(area.Min, area.Max, bui::color(theme::viewport), px(6));
    }

    // Interaction surface for the whole viewport; overlays submitted later win the hover.
    const ImRect canvas(area.Min + ImVec2(0, headerHeight), area.Max);
    ImGui::SetCursorScreenPos(canvas.Min);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##viewport", ImMax(canvas.GetSize(), ImVec2(1, 1)),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    auto& io = ImGui::GetIO();
    const bool hovered = ImGui::IsItemHovered();
    if (ImGui::IsItemActive()) {
        const bool middle = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        const bool right = ImGui::IsMouseDown(ImGuiMouseButton_Right);
        const bool left = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        const ImVec2 d = io.MouseDelta;
        const bool orbit = right || (middle && !io.KeyShift) || (left && state.tool == 1);
        const bool pan = (middle && io.KeyShift) || (left && state.tool == 2);
        if (orbit && (d.x != 0 || d.y != 0)) {
            state.yaw -= d.x * 0.008f;
            state.pitch = std::clamp(state.pitch + d.y * 0.008f, -1.55f, 1.55f);
            state.animatingView = false;
        } else if (pan) {
            const glm::mat3 rotation = glm::transpose(glm::mat3(glm::lookAt(glm::vec3(0), -glm::vec3(std::cos(state.pitch) * std::cos(state.yaw),
                std::cos(state.pitch) * std::sin(state.yaw), std::sin(state.pitch)), {0, 0, 1})));
            const float scale = state.distance * 0.0016f;
            state.target += rotation * glm::vec3(-d.x * scale, d.y * scale, 0.0f);
        } else if (left && state.tool == 3) {
            state.distance = std::clamp(state.distance * (1.0f + d.y * 0.005f), minDistance(), maxDistance());
        } else if (left && state.tool == 4) {
            auto& key = state.settings.lighting.key.direction;
            const float yaw = std::atan2(key.y, key.x) - d.x * 0.01f;
            const float pitch = std::clamp(std::asin(std::clamp(key.z, -1.0f, 1.0f)) + d.y * 0.01f, -1.4f, 1.4f);
            key = {std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
        }
    }
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left) && state.tool == 0;
    if (hovered && io.MouseWheel != 0.0f) state.distance = std::clamp(state.distance * std::pow(0.88f, io.MouseWheel), minDistance(), maxDistance());
    if (hovered && !io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_F) || ImGui::IsKeyPressed(ImGuiKey_Home) || ImGui::IsKeyPressed(ImGuiKey_KeypadDecimal)) frameModel();
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad1)) snapView(-IM_PI * 0.5f, 0.0f);
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad3)) snapView(0.0f, 0.0f);
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad7)) snapView(-IM_PI * 0.5f, 1.5607f);
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad5)) state.ortho = !state.ortho;
    }

    // Scene.
    const Camera camera = makeCamera(area);
    list->PushClipRect(canvas.Min, canvas.Max - ImVec2(0, px(2)), true);
    const auto& settings = state.settings;
    if (settings.floor.enabled && !model.avatar) {
        const int segments = 48;
        std::vector<ImVec2> ring;
        for (int i = 0; i < segments; ++i) {
            const float a = i * 2.0f * IM_PI / segments;
            ImVec2 p;
            if (camera.project({std::cos(a) * settings.floor.radius * 0.5f, std::sin(a) * settings.floor.radius * 0.5f, 0.0f}, p))
                ring.push_back(p);
        }
        if (ring.size() == static_cast<std::size_t>(segments))
            list->AddConcavePolyFilled(ring.data(), segments, bui::color(0x00000030));
    }
    const ImVec2 mouse = io.MousePos;
    bool overCharacter = false;
    if (model.avatar) {
        // Click-select uses her screen-space bounding box.
        ImRect box(ImVec2(FLT_MAX, FLT_MAX), ImVec2(-FLT_MAX, -FLT_MAX));
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 corner{(i & 1) ? model.bounds.max.x : model.bounds.min.x, (i & 2) ? model.bounds.max.y : model.bounds.min.y,
                                   (i & 4) ? model.bounds.max.z : model.bounds.min.z};
            ImVec2 s;
            if (camera.project(toZup(corner), s)) box.Add(s);
        }
        overCharacter = state.showCharacter && box.Contains(mouse);
    } else {
        drawGrid(list, camera);
        const float sway = state.playing ? std::sin(state.time * 1.4f) * 0.03f : 0.0f;
        overCharacter = state.showCharacter &&
            drawMannequin(list, camera, settings.lighting.key.direction, state.selection == SelCharacter || state.selection == SelBody, sway, mouse);
        if (state.showCamera) drawCameraObject(list, camera, state.selection == SelCamera);
        if (state.showKey) drawLight(list, camera, settings.lighting.key.direction, state.selection == SelKeyLight || state.tool == 4, false);
        if (state.showFill) drawLight(list, camera, settings.lighting.fill.direction, state.selection == SelFillLight, true);
    }
    list->PopClipRect();
    if (model.avatar) {
        // Round the render's corners to match the other areas.
        const float r = px(6);
        const ImU32 gap = bui::color(theme::editorBorder);
        const ImVec2 corners[4]{area.Min, {area.Max.x, area.Min.y}, area.Max, {area.Min.x, area.Max.y}};
        const ImVec2 centers[4]{area.Min + ImVec2(r, r), {area.Max.x - r, area.Min.y + r}, area.Max - ImVec2(r, r), {area.Min.x + r, area.Max.y - r}};
        for (int i = 0; i < 4; ++i) {
            const float start = IM_PI * (1.0f + 0.5f * i);
            list->PathLineTo(corners[i]);
            list->PathArcTo(centers[i], r, start, start + IM_PI * 0.5f, 8);
            list->PathFillConcave(gap);
        }
    }
    if (clicked) {
        // Pick the light, camera or character under the cursor, as in Blender's click select.
        const auto near = [&](glm::vec3 p, float radius) {
            ImVec2 s;
            if (!camera.project(p, s)) return false;
            const ImVec2 d = s - mouse;
            return d.x * d.x + d.y * d.y < radius * radius;
        };
        const auto lightPos = [](glm::vec3 dir) { return glm::vec3(0, 0, 1.0f) + glm::normalize(dir) * 2.4f; };
        if (state.showKey && near(lightPos(settings.lighting.key.direction), px(14))) select(SelKeyLight);
        else if (state.showFill && near(lightPos(settings.lighting.fill.direction), px(12))) select(SelFillLight);
        else if (state.showCamera && !model.avatar && near({3.3f, -2.9f, 1.4f}, px(40))) select(SelCamera);
        else if (overCharacter) select(SelCharacter);
        else select(SelNone);
    }

    // Overlay text, as in Blender's top-left viewport info.
    const auto shadowText = [&](ImVec2 pos, const char* text, std::uint32_t tint) {
        list->AddText(pos + ImVec2(1, 1), IM_COL32(0, 0, 0, 150), text);
        list->AddText(pos, bui::color(tint), text);
    };
    const float infoX = canvas.Min.x + px(52);
    float infoY = canvas.Min.y + px(8);
    shadowText({infoX, infoY}, state.ortho ? "User Orthographic" : "User Perspective", theme::text);
    infoY += ImGui::GetTextLineHeight() + px(1);
    char info[160];
    std::snprintf(info, sizeof(info), "(%d) Studio | %s", static_cast<int>(state.time * fps) + 1, selectionName());
    shadowText({infoX, infoY}, info, theme::text);
    if (state.view != 0) {
        infoY += ImGui::GetTextLineHeight() + px(1);
        std::snprintf(info, sizeof(info), "Preview: %s", views[state.view]);
        shadowText({infoX, infoY}, info, 0x8ab4f8ff);
    }
    if (state.perfOverlay) {
        infoY += ImGui::GetTextLineHeight() + px(6);
        std::snprintf(info, sizeof(info), "%.0f fps  ·  %.2f ms", io.Framerate, 1000.0f / std::max(1.0f, io.Framerate));
        shadowText({infoX, infoY}, info, 0xa6a6a6ff);
    }
    if (state.tool == 4) {
        shadowText({infoX, canvas.Max.y - px(26)}, "Drag to aim the key light", 0xffd27aff);
    }

    // Tool shelf.
    {
        struct Tool {
            Icon icon;
            const char* tip;
        };
        static constexpr Tool tools[]{{Icon::Select, "Select\nClick an object to select it."},
                                      {Icon::Orbit, "Orbit\nDrag to turn the camera around her."},
                                      {Icon::Pan, "Pan\nDrag to move the camera."},
                                      {Icon::Zoom, "Zoom\nDrag up and down to zoom."},
                                      {Icon::LightTool, "Aim Key Light\nDrag to change the key light direction."}};
        const float size = px(30), gap = px(2);
        ImVec2 at = canvas.Min + ImVec2(px(8), px(8));
        const float groupHeight = 4 * size + 3 * gap + px(8);
        list->AddRectFilled(at - ImVec2(px(3), px(3)), at + ImVec2(size + px(3), groupHeight - px(5)), bui::color(0x1d1d1dcc), px(6));
        list->AddRectFilled(at + ImVec2(-px(3), groupHeight + px(3)), at + ImVec2(size + px(3), groupHeight + size * 2 + gap + px(9)),
                            bui::color(0x1d1d1dcc), px(6));
        for (int i = 0; i < 5; ++i) {
            if (i == 4) at.y += px(10);
            ImGui::SetCursorScreenPos(at);
            ImGui::PushID(i);
            if (bui::toolButton("##tool", tools[i].icon, state.tool == i, tools[i].tip, size)) state.tool = i;
            ImGui::PopID();
            at.y += size + gap;
        }
        ImGui::SetCursorScreenPos(at);
        if (bui::toolButton("##frame", Icon::Frame, false, "Frame Model  (F)\nCenter the camera on her.", size)) frameModel();
    }

    // Gizmo and navigation buttons.
    const float gizmoRadius = px(38);
    const ImVec2 gizmoCenter(canvas.Max.x - gizmoRadius - px(24), canvas.Min.y + gizmoRadius + px(22));
    drawGizmo(list, camera, gizmoCenter, gizmoRadius);
    ImVec2 nav(gizmoCenter.x + px(4), gizmoCenter.y + gizmoRadius + px(36));
    navButton("##zoom", Icon::Zoom, nav, false, "Zoom\nDrag to zoom the view.");
    if (ImGui::IsItemActive()) state.distance = std::clamp(state.distance * (1.0f + io.MouseDelta.y * 0.006f), minDistance(), maxDistance());
    nav.y += px(32);
    navButton("##pan", Icon::Pan, nav, false, "Move\nDrag to move the view.");
    if (ImGui::IsItemActive()) {
        const glm::mat3 inv = glm::transpose(glm::mat3(camera.view));
        const float scale = state.distance * 0.0016f;
        state.target += inv * glm::vec3(-io.MouseDelta.x * scale, io.MouseDelta.y * scale, 0.0f);
    }
    nav.y += px(32);
    if (navButton("##camera", Icon::Camera, nav, false, "Studio Camera\nLook through the camera Live mode uses.")) {
        snapView(std::atan2(-3.2f, 3.0f), 0.08f);
        state.target = {0, 0, 1.05f};
    }
    nav.y += px(32);
    if (navButton("##ortho", Icon::Ortho, nav, state.ortho, "Perspective / Orthographic  (Numpad 5)")) state.ortho = !state.ortho;

    // Header over the viewport.
    ImGui::SetCursorScreenPos(area.Min);
    bui::beginHeader(true);
    editorSwitch(areaName);
    ImGui::SameLine();
    ImGui::SameLine(0, px(6));
    if (bui::pulldown("View")) {
        if (bui::menuItem("Frame Model", "F", false, true, Icon::Frame)) frameModel();
        if (bui::menuItem("Reset Camera", "Home")) frameModel();
        ImGui::Separator();
        if (bui::menuItem("Front", "Numpad 1")) snapView(-IM_PI * 0.5f, 0.0f);
        if (bui::menuItem("Right", "Numpad 3")) snapView(0.0f, 0.0f);
        if (bui::menuItem("Top", "Numpad 7")) snapView(-IM_PI * 0.5f, 1.5607f);
        if (bui::menuItem("Orthographic", "Numpad 5", state.ortho)) state.ortho = !state.ortho;
        ImGui::Separator();
        if (bui::menuItem("Performance Overlay", "F2", state.perfOverlay)) state.perfOverlay = !state.perfOverlay;
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (bui::pulldown("Character")) {
        if (bui::menuItem("Save Character", "Ctrl S", false, true, Icon::Check)) report("Saved Cissia's render settings");
        if (bui::menuItem("Save As New Character...")) report("Opened Save As");
        if (bui::menuItem("Reload Render Settings", "F5")) report("Reloaded render settings and shaders");
        ImGui::Separator();
        for (int i = 0; i < static_cast<int>(characters.size()); ++i)
            if (bui::menuItem(characters[i], nullptr, state.character == i)) {
                state.character = i;
                report(std::string("Switched to ") + characters[i]);
            }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (bui::pulldown("Render")) {
        for (int i = 0; i < 5; ++i)
            if (bui::menuItem(views[i], nullptr, state.view == i, true)) state.view = i;
        ImGui::Separator();
        if (bui::menuItem("Reload Shaders", "F5")) report("All shaders compiled");
        if (bui::menuItem("VSync", nullptr, state.settings.vsync)) state.settings.vsync = !state.settings.vsync;
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    const float shadingWidth = 5 * px(22) + 4 * px(1);
    alignRight(shadingWidth + px(22) + px(10));
    if (bui::toolButton("##overlay", Icon::Overlay, state.perfOverlay, "Viewport Overlays\nShow frame rate over the viewport.")) {
        state.perfOverlay = !state.perfOverlay;
    }
    ImGui::SameLine(0, px(10));
    static constexpr const char* viewTips[]{"Final\nThe finished toon render.", "Ambient Occlusion\nShow the AO pass only.",
                                            "View Normals\nShow surface normals.", "Scene Depth\nShow the depth buffer.",
                                            "Shadow Depth\nShow the key light's shadow map."};
    bui::iconSegments("##shading", &state.view, viewIcons, viewTips, 5);
    bui::endHeader();
}

// ---------------------------------------------------------------------------------------------
// Outliner

void outlinerEditor(const char* areaName) {
    bui::beginHeader();
    editorSwitch(areaName);
    ImGui::SameLine();
    const float width = ImGui::GetWindowWidth() - px(38) - px(5) - px(36);
    bui::searchField("##filter", state.outlinerFilter, sizeof(state.outlinerFilter), "Filter", std::max(px(60), width));
    ImGui::SameLine();
    bui::toolButton("##filters", Icon::Filter, false, "Filter\nChoose what the Outliner shows.");
    bui::endHeader();

    bui::beginBody("##outliner", theme::outliner, {0, px(3)});
    const bool filtering = state.outlinerFilter[0] != '\0';
    int rowIndex = 0;
    auto* storage = ImGui::GetStateStorage();
    const auto row = [&](const char* name, Icon icon, std::uint32_t iconTint, int depth, int selection, bool children,
                         bool* visible = nullptr, const char* badge = nullptr, bool active = false) -> bool {
        const ImGuiID openId = ImGui::GetID(name) + 7;
        bool open = storage->GetBool(openId, true);
        std::string lower(name), needle(state.outlinerFilter);
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (filtering && lower.find(needle) == std::string::npos) return children;
        const float h = px(21);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const ImRect bb(pos, pos + ImVec2(w, h));
        auto* list = ImGui::GetWindowDrawList();
        if (rowIndex++ % 2) list->AddRectFilled(bb.Min, bb.Max, bui::color(0xffffff07));
        const bool selected = selection != SelNone && state.activeRow == name;
        if (selected) list->AddRectFilled(bb.Min, bb.Max, bui::color(theme::outlinerActive));
        ImGui::PushID(name);
        ImGui::SetCursorScreenPos(pos);
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##row", bb.GetSize());
        const bool rowHovered = ImGui::IsItemHovered();
        if (rowHovered && !selected) list->AddRectFilled(bb.Min, bb.Max, bui::color(0xffffff0f));
        const float x = pos.x + px(6) + depth * px(18);
        if (children && !filtering) {
            const ImRect arrow({x - px(2), pos.y}, {x + px(14), pos.y + h});
            bui::drawIcon(list, open ? Icon::ChevronDown : Icon::ChevronRight, arrow.GetCenter(), px(9), bui::color(theme::text, 0.7f));
            if (ImGui::IsItemClicked() && arrow.Contains(ImGui::GetIO().MousePos)) {
                open = !open;
                storage->SetBool(openId, open);
            } else if (ImGui::IsItemClicked() && selection != SelNone) {
                select(selection, name);
            }
        } else if (ImGui::IsItemClicked() && selection != SelNone) {
            if (selection == SelClip) {
                for (int c = 0; c < clipCount; ++c)
                    if (std::strcmp(clips[c].name, name) == 0) state.clip = c;
                state.time = 0.0f;
            }
            select(selection, name);
        }
        bui::drawIcon(list, icon, {x + px(22), bb.GetCenter().y}, px(14),
                      bui::color(selected && iconTint == theme::iconObject ? theme::activeObject : iconTint));
        list->AddText({x + px(34), pos.y + (h - ImGui::GetTextLineHeight()) * 0.5f},
                      bui::color(selected ? 0xffffffff : theme::text, visible && !*visible ? 0.45f : 1.0f), name);
        if (badge) {
            const ImVec2 size = ImGui::CalcTextSize(badge);
            const float bx = x + px(40) + ImGui::CalcTextSize(name).x;
            list->AddRectFilled({bx, bb.GetCenter().y - px(8)}, {bx + size.x + px(10), bb.GetCenter().y + px(8)},
                                bui::color(active ? theme::selection : 0x4a4a4aff), px(8));
            list->AddText({bx + px(5), bb.GetCenter().y - size.y * 0.5f}, bui::color(0xffffffff), badge);
        }
        if (visible) {
            ImGui::SetCursorScreenPos({bb.Max.x - px(30), pos.y});
            if (bui::toolButton("##eye", *visible ? Icon::Eye : Icon::EyeOff, false, "Hide in Viewport", px(21))) *visible = !*visible;
        }
        ImGui::PopID();
        ImGui::SetCursorScreenPos({pos.x, pos.y + h});
        return children && (open || filtering);
    };

    static bool collectionVisible = true;
    auto& floorOn = state.settings.floor.enabled;
    if (row("Scene Collection", Icon::Scene, theme::iconScene, 0, SelNone, true)) {
        if (row("Studio", Icon::Collection, theme::iconCollection, 1, SelNone, true, &collectionVisible)) {
            row(characters[state.character], Icon::Object, theme::iconObject, 2, SelCharacter, false, &state.showCharacter);
            row("Key Light", Icon::Light, theme::iconObject, 2, SelKeyLight, false, &state.showKey);
            row("Fill Light", Icon::Light, theme::iconObject, 2, SelFillLight, false, &state.showFill);
            row("Floor", Icon::Mesh, theme::iconObject, 2, SelFloor, false, &floorOn);
        }
        if (row("Animations", Icon::Collection, theme::iconFolder, 1, SelNone, true)) {
            for (int i = 0; i < clipCount; ++i) {
                const char* badge = i == state.idleRole ? "Idle" : i == state.thinkingRole ? "Thinking" : nullptr;
                row(clips[i].name, Icon::Action, theme::iconScene, 2, SelClip, false, nullptr, badge, state.clip == i);
            }
        }
    }
    bui::endBody();
}

// ---------------------------------------------------------------------------------------------
// Properties

std::string titleCase(std::string_view key) {
    std::string out;
    bool start = true;
    std::string word;
    const auto flush = [&]() {
        if (word.empty()) return;
        if (word == "fxaa" || word == "msaa" || word == "ao") {
            for (auto& ch : word) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        } else if (word == "hz") {
            word = "(Hz)";
        } else {
            word[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(word[0])));
        }
        if (!out.empty()) out += ' ';
        out += word;
        word.clear();
    };
    for (char ch : key) {
        if (ch == '_') {
            flush();
            start = true;
        } else {
            word += ch;
            start = false;
        }
    }
    (void)start;
    flush();
    return out;
}

struct Subpanel {
    const char* name = nullptr;
    const char* prefix = nullptr;
    bool* toggle = nullptr;
};

Subpanel subpanelFor(std::string_view key, waifu::RenderSettings& s) {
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
    return {};
}

bool* sectionToggle(std::string_view name, waifu::RenderSettings& s) {
    if (name == "Lighting") return &s.lighting.enabled;
    if (name == "Ambient occlusion") return &s.ao.enabled;
    if (name == "Shadows") return &s.shadows.enabled;
    if (name == "Floor") return &s.floor.enabled;
    if (name == "Hair motion") return &s.hair.enabled;
    return nullptr;
}

// Draws RenderSettings sections through the same visitor the app saves with, so labels and ranges
// are the real ones. Sections become panels; related keys are grouped into subpanels.
void renderSettingsPanels(waifu::RenderSettings& settings, std::initializer_list<std::string_view> wanted) {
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
        std::replace(display.begin(), display.end(), ' ', ' ');
        if (title == "Ambient occlusion") display = "Ambient Occlusion";
        if (title == "Anti-aliasing") display = "Anti-Aliasing";
        if (title == "Floor") display = "Floor & Contact Shadow";
        if (title == "Style") display = "Toon Style";
        if (title == "Hair motion") display = "Hair Motion";
        inSection = true;
        runSection = bui::beginPanel(display.c_str(), true, sectionToggle(title, settings));
    };
    // Returns the label to draw, or null when the key should be skipped.
    const auto prepare = [&](const char* key, bool isToggle) -> std::string {
        if (!inSection || !runSection) return {};
        const std::string_view k(key);
        if (isToggle && (k == "lighting.enabled" || k == "lighting.toon" || k == "ao.enabled" || k == "shadows.enabled" ||
                         k == "floor.enabled" || k == "hair.enabled" || k == "style.outline" || k == "style.rim"))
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
            const char* format = maximum <= 0.1f ? "%.4f" : maximum <= 2.0f ? "%.3f" : "%.2f";
            if (k.find("degrees") != std::string_view::npos) format = "%.1f°";
            else if (k.find("pixels") != std::string_view::npos || k.find("width") != std::string_view::npos) format = "%.2f px";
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
        if (direction) bui::propVector(label.c_str(), glm::value_ptr(value), 0.005f, "%.3f");
        else bui::propColor(label.c_str(), glm::value_ptr(value));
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
            names.push_back(v == 0 ? "Off" : std::string_view(key) == "aa.msaa" ? std::to_string(v) + "x" : std::to_string(v) + " px");
        }
        for (const auto& n : names) pointers.push_back(n.c_str());
        ImGui::PushID(key);
        if (bui::propEnum(label.c_str(), &index, pointers.data(), static_cast<int>(pointers.size()))) value = values[index];
        ImGui::PopID();
    };
    waifu::visitRenderSettings(settings, section, number, flag, vector, choices);
    closeSection();
}

void tabRender() {
    auto& s = state.settings;
    if (bui::beginPanel("Preview", true, nullptr)) {
        bui::propEnum("Render Pass", &state.view, views, 5);
        bui::hint("Show an intermediate render pass instead of the final image.");
        static int preset = 0;
        static constexpr const char* presets[]{"Custom", "Cissia Web Toon", "Cissia Studio Toon"};
        if (bui::propEnum("Preset", &preset, presets, 3) && preset) report(std::string("Applied ") + presets[preset]);
        bui::propCheck("VSync", &s.vsync);
        int pressed = -1;
        if (bui::propButtons("Save", "Reload", "Reset Defaults", &pressed)) {
            if (pressed == 0) report("Saved rendering settings");
            if (pressed == 1) report("Reloaded rendering settings");
            if (pressed == 2) {
                s = waifu::RenderSettings{};
                state.view = 0;
                report("Restored defaults");
            }
        }
    }
    bui::endPanel();
    renderSettingsPanels(s, {"Ambient occlusion", "Shadows", "Anti-aliasing", "Floor"});
}

void tabCharacter() {
    if (bui::beginPanel("Character", true, nullptr, Icon::Character)) {
        bui::propEnum("Active", &state.character, characters.data(), static_cast<int>(characters.size()));
        bui::propText("Name", state.characterName, sizeof(state.characterName));
        bui::propInfo("Model", model.path.c_str());
        int pressed = -1;
        if (bui::propButtons("Save Character", "Save As New...", nullptr, &pressed))
            report(pressed == 0 ? "Saved character" : "Created a new character from this model");
    }
    bui::endPanel();
    if (bui::beginPanel("Personality", true, nullptr, Icon::TextEditor)) {
        if (!bui::measuring() && !bui::searching()) {
            const float width = ImGui::GetContentRegionAvail().x;
            ImGui::PushFont(bui::mono(), 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {px(8), px(6)});
            ImGui::InputTextMultiline("##prompt", state.prompt.data(), state.prompt.size(), {width, px(200)},
                                      ImGuiInputTextFlags_WordWrap);
            ImGui::PopStyleVar();
            ImGui::PopFont();
            char count[64];
            std::snprintf(count, sizeof(count), "%zu / 16000 characters", std::strlen(state.prompt.data()));
            bui::propNote(count);
            bui::propButtons("Save Personality", "Revert");
        } else if (!bui::measuring()) {
            bui::propNote("Personality text is hidden while searching.");
        }
    }
    bui::endPanel();
    if (bui::beginPanel("Capabilities", true)) {
        bui::propCheck("Emotions", &state.emotions);
        bui::hint("Her voice carries emotion, and her face shows it while she talks.");
        bui::propCheck("Let her change animations", &state.animationControl);
        bui::hint("She can sit, sleep, react and so on by picking her own body animation.");
        ImGui::BeginDisabled(!state.emotions || !state.animationControl);
        bui::propCheck("Gestures mid-speech", &state.gestures);
        bui::hint("A surprised or shy tag in her reply plays a matching gesture when her voice reaches that phrase.");
        bui::propCheck("Hold gestures until done", &state.holdGestures);
        ImGui::EndDisabled();
        bui::propCheck("Lower other apps while speaking", &state.duckApps);
        ImGui::BeginDisabled(!state.duckApps);
        bui::propInt("Lower By", &state.duckAmount, 0, 100, "%d%%");
        ImGui::EndDisabled();
        bui::propCheck("Let her see my screen", &state.screenAccess);
        bui::hint("Screenshots are sent to DeepSeek to be described, and are not kept.");
        bui::propCheck("Let her read my clipboard", &state.clipboardAccess);
    }
    bui::endPanel();
    if (bui::beginPanel("Desktop Actions", false)) {
        static constexpr const char* modes[]{"Ask Each Time", "Approve Automatically"};
        bui::propEnum("Permissions", &state.permissions, modes, 2);
        bui::propCheck("Let her use my whole computer", &state.fullDisk);
        if (state.fullDisk) bui::propNote("Her file tools can read and edit files anywhere on this computer.", theme::warning);
    }
    bui::endPanel();
}

void tabVoice() {
    static constexpr const char* models[]{"S2.1 Pro (Free)", "S2.1 Pro (Paid)", "Drama 3", "S2 Pro", "S1", "S3 Pro"};
    static constexpr const char* qualities[]{"High", "Balanced", "Fast"};
    if (bui::beginPanel("Fish Audio", true, nullptr, Icon::Voice)) {
        bui::propEnum("TTS Model", &state.fishModel, models, 6);
        bui::hint("Paid models use Fish Audio Developer API credits. S2.1 Pro (Free) costs nothing.");
        bui::propExpand("Quality", &state.fishQuality, qualities, 3);
        bui::propFloat("Speech Speed", &state.speechSpeed, 0.5f, 2.0f, "%.2fx", false);
        bui::propText("Voice ID", state.voiceId, sizeof(state.voiceId), "32-character voice ID");
        bui::propButtons("Apply Voice ID", "Use Cissia's Voice");
    }
    bui::endPanel();
    if (bui::beginPanel("Playback", true)) {
        bui::propInt("Volume", &state.volume, 0, 100, "%d%%");
        bui::propCheck("Mute voice", &state.muteVoice);
        bui::propShortcut("Mute Shortcut", "None", false);
        bui::propInt("Reply Delay", &state.replyDelay, 0, 3000, "%d ms");
        bui::propCheck("Buffer full reply", &state.bufferReply);
        bui::hint("Wait for all audio before speaking to prevent gaps between network chunks.");
    }
    bui::endPanel();
}

void tabMicrophone() {
    static constexpr const char* devices[]{"Windows Default", "Microphone (USB Audio)", "Headset (Wireless)"};
    static constexpr const char* talkModes[]{"Always", "Hold", "Toggle"};
    if (bui::beginPanel("Input", true, nullptr, Icon::Microphone)) {
        bui::propEnum("Device", &state.microphone, devices, 3);
        static float level[60];
        for (int i = 0; i < 60; ++i) level[i] = 0.25f + 0.2f * std::sin(i * 0.5f + static_cast<float>(ImGui::GetTime()) * 3.0f) *
                                                 std::sin(i * 0.13f + static_cast<float>(ImGui::GetTime()));
        bui::propGraph("Level", level, 60, 1.0f, nullptr);
        bui::propCheck("Mute microphone", &state.muteMicrophone);
        bui::propCheck("Show microphone overlay", &state.microphoneOverlay);
    }
    bui::endPanel();
    if (bui::beginPanel("Talking", true)) {
        bui::propExpand("Mic Mode", &state.talkMode, talkModes, 3);
        bui::hint("Hold or toggle to talk also lets you interrupt her mid-sentence.");
        ImGui::BeginDisabled(state.talkMode == 0);
        if (bui::propShortcut("Push to Talk", state.shortcuts[10].c_str(), state.recording == 10)) state.recording = 10;
        ImGui::EndDisabled();
    }
    bui::endPanel();
}

void tabAnimation() {
    std::vector<const char*> names(clipCount);
    for (int i = 0; i < clipCount; ++i) names[i] = clips[i].name;
    if (bui::beginPanel("Playback", true, nullptr, Icon::Animation)) {
        if (bui::propEnum("Clip", &state.clip, names.data(), clipCount)) state.time = 0.0f;
        bui::propFloat("Speed", &state.playbackSpeed, 0.1f, 2.0f, "%.2fx", false);
        bui::propCheck("Loop", &state.looping);
    }
    bui::endPanel();
    if (bui::beginPanel("While She Talks", true, &state.animateReplies)) {
        bui::propCheck("Wait for loop end", &state.waitForLoopEnd);
        static constexpr const char* transitions[]{"Smooth", "Softer"};
        bui::propExpand("Transition", &state.replyTransition, transitions, 2);
        bui::propInt("Transition Motion", &state.transitionMotion, 0, 100, "%d%%");
    }
    bui::endPanel();
    if (bui::beginPanel("Animation Roles", true)) {
        bui::propEnum("Idle Clip", &state.idleRole, names.data(), clipCount);
        bui::propEnum("Thinking Clip", &state.thinkingRole, names.data(), clipCount);
    }
    bui::endPanel();
    renderSettingsPanels(state.settings, {"Hair motion"});
}

void tabDesktop() {
    if (bui::beginPanel("Live Mode", true, nullptr, Icon::Live)) {
        if (!bui::measuring() && !bui::searching()) {
            if (bui::button("Go Live", {ImGui::GetContentRegionAvail().x, px(26)}, true, Icon::Live)) report("Going live");
            ImGui::Dummy({0, px(2)});
        }
        bui::propShortcut("Return to Studio", state.shortcuts[8].c_str(), state.recording == 8);
        bui::propCheck("Start with Windows", &state.startWithWindows);
    }
    bui::endPanel();
    if (bui::beginPanel("Corner Peek", true, &state.cornerPeek)) {
        static constexpr const char* corners[]{"Top Left", "Top Right", "Bottom Left", "Bottom Right"};
        static constexpr const char* activations[]{"Toggle Shortcut", "Hold Shortcut", "Always On"};
        bui::propEnum("Corner", &state.corner, corners, 4);
        bui::propInt("Size", &state.peekSize, 200, 900, "%d px");
        bui::propEnum("Activation", &state.activation, activations, 3);
        if (bui::propShortcut("Peek Shortcut", state.shortcuts[9].c_str(), state.recording == 9)) state.recording = 9;
        bui::propCheck("Listen while peeking", &state.listenWithPeek);
        if (bui::beginPanel("Gradient", false)) {
            bui::propColor("Center", state.centerColor);
            bui::propColor("Edge", state.edgeColor);
            bui::propFloat("Opacity", &state.peekOpacity, 0.0f, 1.0f, "%.2f");
            bui::propFloat("Feather", &state.feather, 0.0f, 1.0f, "%.2f");
            bui::propFloat("Size", &state.gradientSize, 0.5f, 2.0f, "%.2f", false);
            bui::propFloat("Alpha Falloff", &state.alphaFalloff, 0.25f, 4.0f, "%.2f", false);
            bui::propFloat("Color Falloff", &state.colorFalloff, 0.25f, 4.0f, "%.2f", false);
        }
        bui::endPanel();
        if (bui::beginPanel("Portrait", false)) {
            bui::propFloat("Zoom", &state.portraitZoom, 0.5f, 3.0f, "%.2fx", false);
            bui::propFloat("Height", &state.portraitHeight, -1.0f, 1.0f, "%.2f", false);
            bui::propFloat("Bottom Fade", &state.bottomFade, 0.0f, 1.0f, "%.2f");
        }
        bui::endPanel();
    }
    bui::endPanel();
    if (bui::beginPanel("Thought Bubble", false, &state.thoughtBubble)) {
        static constexpr const char* styles[]{"Microphone", "Thought"};
        bui::propExpand("Style", &state.thoughtStyle, styles, 2);
        bui::propInt("Width", &state.thoughtWidth, 30, 100, "%d%%");
        bui::propInt("Text Size", &state.thoughtText, 10, 32, "%d px");
        bui::propInt("Padding", &state.thoughtPadding, 0, 40, "%d px");
        bui::propInt("Rounding", &state.thoughtRounding, 0, 40, "%d px");
        bui::propFloat("Opacity", &state.thoughtOpacity, 0.0f, 1.0f, "%.2f");
        bui::propColor("Background", state.thoughtBackground);
        bui::propColor("Text", state.thoughtTextColor);
        bui::propColor("Border", state.thoughtBorder);
        bui::propCheck(state.thoughtStyle == 0 ? "Show activity dots" : "Show thought dots", &state.thoughtTail);
    }
    bui::endPanel();
}

void tabShortcuts() {
    static constexpr const char* studio[]{"Show or Hide Panels", "Performance Overlay", "Show or Hide Timeline",
                                          "Reload Settings & Shaders", "Frame Model", "Pause or Resume",
                                          "Next Animation", "Exit Studio"};
    if (bui::beginPanel("Studio", true, nullptr, Icon::Keyboard)) {
        for (int i = 0; i < 8; ++i)
            if (bui::propShortcut(studio[i], state.shortcuts[i].c_str(), state.recording == i)) state.recording = i;
    }
    bui::endPanel();
    if (bui::beginPanel("Desktop", true)) {
        if (bui::propShortcut("Open Studio", state.shortcuts[8].c_str(), state.recording == 8)) state.recording = 8;
        if (bui::propShortcut("Corner Peek", state.shortcuts[9].c_str(), state.recording == 9)) state.recording = 9;
        if (bui::propShortcut("Push to Talk", state.shortcuts[10].c_str(), state.recording == 10)) state.recording = 10;
        bui::propNote("Click a shortcut, then press the new key combination. Escape cancels.");
    }
    bui::endPanel();
}

void tabDiagnostics() {
    if (bui::beginPanel("Performance", true, nullptr, Icon::Diagnostics)) {
        std::array<float, 120> ordered{};
        for (int i = 0; i < 120; ++i) ordered[i] = state.frameTimes[(state.frameIndex + i) % 120];
        char overlay[64];
        const float framerate = ImGui::GetIO().Framerate;
        std::snprintf(overlay, sizeof(overlay), "%.1f fps   %.2f ms", framerate, 1000.0f / std::max(1.0f, framerate));
        bui::propGraph("Frame Time", ordered.data(), 120, 33.3f, overlay);
        bui::propCheck("Performance overlay", &state.perfOverlay);
        bui::propCheck("VSync", &state.settings.vsync);
    }
    bui::endPanel();
    if (bui::beginPanel("GPU", true)) {
        bui::propInfo("Renderer", state.gpu.c_str());
        bui::propInfo("Memory", "3,412 / 8,192 MB free");
        char line[64];
        std::snprintf(line, sizeof(line), "%zu", model.avatar ? model.avatar->triangleCount() : std::size_t{48210});
        bui::propInfo("Triangles", line);
        std::snprintf(line, sizeof(line), "%d / %d requested", model.renderer ? model.renderer->actualSamples() : 4, state.settings.aa.msaa);
        bui::propInfo("MSAA", line);
        std::snprintf(line, sizeof(line), "%d px", model.renderer ? model.renderer->actualShadowResolution() : 2048);
        bui::propInfo("Shadow Map", line);
    }
    bui::endPanel();
    if (bui::beginPanel("Shaders", true)) {
        bui::propInfo("Status", "All shaders compiled");
        bui::propInfo("Folder", "shaders/");
        if (bui::propButtons("Reload Shaders")) report("All shaders compiled");
    }
    bui::endPanel();
}

void propertiesEditor(const char* areaName) {
    bui::beginHeader();
    editorSwitch(areaName);
    ImGui::SameLine();
    const float width = ImGui::GetWindowWidth() - px(38) - px(5) - px(36);
    bui::searchField("##search", state.propertySearch, sizeof(state.propertySearch), "Search", std::max(px(60), width));
    ImGui::SameLine();
    if (bui::toolButton("##pin", Icon::Pin, state.pinned, "Pin\nKeep showing this tab when the selection changes.")) state.pinned = !state.pinned;
    bui::endHeader();

    bui::beginBody("##properties", theme::region, {0, 0}, false);
    auto* window = ImGui::GetCurrentWindow();
    auto* list = window->DrawList;
    const ImVec2 origin = window->Pos;
    const float stripWidth = px(34);
    const float height = window->Size.y;
    list->AddRectFilled(origin, origin + ImVec2(stripWidth, height), bui::color(theme::navBar), px(6), ImDrawFlags_RoundCornersBottomLeft);
    float y = origin.y + px(6);
    for (int i = 0; i < TabCount; ++i) {
        const ImRect bb({origin.x + px(4), y}, {origin.x + stripWidth, y + px(28)});
        ImGui::SetCursorScreenPos(bb.Min);
        ImGui::PushID(i);
        ImGui::InvisibleButton("##tab", bb.GetSize());
        const bool hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked()) state.tab = i;
        bui::hint(tabs[i].name);
        ImGui::PopID();
        const bool active = state.tab == i;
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
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        auto* panelList = ImGui::GetWindowDrawList();
        bui::drawIcon(panelList, tabs[state.tab].icon, pos + ImVec2(px(9), px(11)), px(14), bui::color(tabs[state.tab].tint));
        const float tx = pos.x + px(22);
        panelList->AddText({tx, pos.y + px(3)}, bui::color(theme::text), characters[state.character]);
        const float nx = tx + ImGui::CalcTextSize(characters[state.character]).x + px(8);
        bui::drawIcon(panelList, Icon::ChevronRight, {nx + px(3), pos.y + px(11)}, px(9), bui::color(theme::textDim));
        panelList->AddText({nx + px(12), pos.y + px(3)}, bui::color(theme::textDim), tabs[state.tab].name);
        ImGui::Dummy({0, px(24)});
    }
    bui::setSearch(state.propertySearch);
    switch (state.tab) {
    case TabRender: tabRender(); break;
    case TabLighting: renderSettingsPanels(state.settings, {"Lighting"}); break;
    case TabLook: renderSettingsPanels(state.settings, {"Style"}); break;
    case TabCharacter: tabCharacter(); break;
    case TabVoice: tabVoice(); break;
    case TabMicrophone: tabMicrophone(); break;
    case TabAnimation: tabAnimation(); break;
    case TabDesktop: tabDesktop(); break;
    case TabShortcuts: tabShortcuts(); break;
    case TabDiagnostics: tabDiagnostics(); break;
    default: break;
    }
    bui::setSearch("");
    ImGui::Dummy({0, px(20)});
    ImGui::EndChild();
    bui::endBody();
}

// ---------------------------------------------------------------------------------------------
// Timeline

void timelineEditor(const char* areaName) {
    const int frames = frameCount();
    bui::beginHeader();
    editorSwitch(areaName);
    ImGui::SameLine();
    if (bui::pulldown("Playback")) {
        if (bui::menuItem("Play", "Space", state.playing)) state.playing = !state.playing;
        if (bui::menuItem("Loop", nullptr, state.looping)) state.looping = !state.looping;
        if (bui::menuItem("Next Animation", "Tab")) {
            state.clip = (state.clip + 1) % clipCount;
            state.time = 0.0f;
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (bui::pulldown("View")) {
        if (bui::menuItem("Show Seconds", "Ctrl T")) {}
        if (bui::menuItem("Frame All", "Home")) {}
        ImGui::EndPopup();
    }
    ImGui::SameLine(0, px(8));
    if (bui::dropdown("##clip", clips[state.clip].name, px(170), Icon::Action)) {
        for (int i = 0; i < clipCount; ++i)
            if (bui::option(clips[i].name, state.clip == i)) {
                state.clip = i;
                state.time = 0.0f;
            }
        bui::endDropdown();
    }
    ImGui::SameLine();
    if (bui::toolButton("##loop", Icon::Loop, state.looping, "Loop\nRepeat the clip when it reaches the end.")) state.looping = !state.looping;

    // Transport, centered.
    const float transportWidth = 6 * px(22) + 5 * px(2);
    const float center = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() * 0.5f;
    ImGui::SameLine();
    if (center - transportWidth * 0.5f > ImGui::GetCursorScreenPos().x)
        ImGui::SetCursorScreenPos({center - transportWidth * 0.5f, ImGui::GetCursorScreenPos().y});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {px(2), 0});
    if (bui::toolButton("##start", Icon::JumpStart, false, "Jump to Start  (Shift Left)")) state.time = 0.0f;
    ImGui::SameLine();
    if (bui::toolButton("##prev", Icon::PrevKey, false, "Previous Keyframe")) state.time = std::max(0.0f, state.time - 10.0f / fps);
    ImGui::SameLine();
    if (bui::toolButton("##reverse", Icon::PlayReverse, false, "Step Back")) state.time = std::max(0.0f, state.time - 1.0f / fps);
    ImGui::SameLine();
    if (bui::toolButton("##play", state.playing ? Icon::Pause : Icon::Play, state.playing, "Play / Pause  (Space)")) state.playing = !state.playing;
    ImGui::SameLine();
    if (bui::toolButton("##next", Icon::NextKey, false, "Next Keyframe")) state.time = std::min(clips[state.clip].seconds, state.time + 10.0f / fps);
    ImGui::SameLine();
    if (bui::toolButton("##end", Icon::JumpEnd, false, "Jump to End  (Shift Right)")) state.time = clips[state.clip].seconds;
    ImGui::PopStyleVar();

    // Frame fields, right-aligned.
    const float fieldsWidth = px(64) + px(8) + px(36) + px(56) + px(4) + px(30) + px(56);
    ImGui::SameLine();
    alignRight(fieldsWidth);
    int frame = static_cast<int>(state.time * fps) + 1;
    if (bui::intField("##frame", &frame, 1, frames, px(64))) state.time = (frame - 1) / fps;
    ImGui::SameLine(0, px(8));
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImVec4(0.65f, 0.65f, 0.65f, 1), "Start");
    ImGui::SameLine();
    static int start = 1;
    bui::intField("##start_field", &start, 1, frames, px(56));
    ImGui::SameLine(0, px(4));
    ImGui::TextColored(ImVec4(0.65f, 0.65f, 0.65f, 1), "End");
    ImGui::SameLine();
    int end = frames;
    bui::intField("##end_field", &end, 1, frames, px(56));
    bui::endHeader();

    // Body: scrub strip, frame grid, keyframes and playhead.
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
    for (int candidate : {1, 2, 5, 10, 20, 50, 100}) {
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
    // Summary row of keyframes, like Blender's timeline keyframe display.
    const float rowY = body.Min.y + scrub + px(26);
    list->AddRectFilled({body.Min.x, rowY - px(10)}, {body.Max.x, rowY + px(10)}, bui::color(0x00000018));
    const int keyStep = 6 + (state.clip * 3) % 7;
    for (int f = 1; f <= frames; f += keyStep) {
        const float x = frameX(static_cast<float>(f));
        const float r = px(5);
        const bool near = std::abs(static_cast<float>(f) - (state.time * fps + 1)) < keyStep * 0.5f;
        const ImVec2 dia[]{{x, rowY - r}, {x + r, rowY}, {x, rowY + r}, {x - r, rowY}};
        list->AddConvexPolyFilled(dia, 4, bui::color(near ? theme::keyframeSelected : theme::keyframe));
        list->AddPolyline(dia, 4, bui::color(0x000000aa), ImDrawFlags_Closed, px(1));
    }
    // Reply transition markers.
    const float markerY = body.Max.y - px(16);
    list->AddLine({body.Min.x, markerY - px(10)}, {body.Max.x, markerY - px(10)}, bui::color(0xffffff0a));
    for (float m : {0.33f, 0.78f}) {
        const float x = track.Min.x + track.GetWidth() * m;
        list->AddTriangleFilled({x - px(5), markerY - px(4)}, {x + px(5), markerY - px(4)}, {x, markerY + px(3)}, bui::color(0xffffffaa));
        list->AddText({x + px(8), markerY - px(10)}, bui::color(theme::textDim), m < 0.5f ? "Blink" : "Loop Sync");
    }

    // Scrubbing anywhere in the body.
    ImGui::SetCursorScreenPos(body.Min);
    ImGui::InvisibleButton("##scrub", ImMax(body.GetSize(), ImVec2(1, 1)));
    if (ImGui::IsItemActive()) {
        const float f = 1.0f + (ImGui::GetIO().MousePos.x - track.Min.x) / std::max(1.0f, track.GetWidth()) * (frames - 1);
        state.time = std::clamp((std::round(f) - 1.0f) / fps, 0.0f, clips[state.clip].seconds);
    }

    // Playhead.
    const float currentFrame = state.time * fps + 1.0f;
    const float px0 = frameX(currentFrame);
    list->AddLine({px0, body.Min.y + scrub}, {px0, body.Max.y}, bui::color(theme::selection), px(2));
    char label[16];
    std::snprintf(label, sizeof(label), "%d", static_cast<int>(currentFrame));
    const ImVec2 size = ImGui::CalcTextSize(label);
    const ImRect head({px0 - size.x * 0.5f - px(7), body.Min.y + px(3)}, {px0 + size.x * 0.5f + px(7), body.Min.y + scrub - px(3)});
    list->AddRectFilled(head.Min, head.Max, bui::color(theme::selection), px(4));
    list->AddText({head.Min.x + px(7), head.GetCenter().y - size.y * 0.5f}, bui::color(0xffffffff), label);
    bui::endBody();
}

// ---------------------------------------------------------------------------------------------
// Clip library and text editor

void clipLibraryEditor(const char* areaName) {
    bui::beginHeader();
    editorSwitch(areaName);
    ImGui::SameLine();
    bui::searchField("##clipsearch", state.clipFilter, sizeof(state.clipFilter), "Search clips",
                     std::max(px(60), ImGui::GetWindowWidth() - px(52)));
    bui::endHeader();
    bui::beginBody("##clips", theme::outliner, {0, px(3)});
    for (int i = 0; i < clipCount; ++i) {
        std::string lower(clips[i].name), needle(state.clipFilter);
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.find(needle) == std::string::npos) continue;
        const float h = px(38);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        ImGui::PushID(i);
        ImGui::InvisibleButton("##clip", {w, h});
        const bool hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked()) {
            state.clip = i;
            state.time = 0.0f;
            select(SelClip);
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) state.playing = true;
        ImGui::PopID();
        auto* list = ImGui::GetWindowDrawList();
        const bool active = state.clip == i;
        if (active) list->AddRectFilled(pos, pos + ImVec2(w, h), bui::color(theme::outlinerActive));
        else if (hovered) list->AddRectFilled(pos, pos + ImVec2(w, h), bui::color(0xffffff0f));
        list->AddRectFilled(pos + ImVec2(px(8), px(6)), pos + ImVec2(px(34), h - px(6)), bui::color(active ? 0x4772b366 : 0xffffff10), px(4));
        bui::drawIcon(list, Icon::Action, pos + ImVec2(px(21), h * 0.5f), px(12), bui::color(active ? 0xffffffff : theme::textDim));
        list->AddText(pos + ImVec2(px(44), px(4)), bui::color(theme::text), clips[i].name);
        char detail[48];
        std::snprintf(detail, sizeof(detail), "%.1f s  ·  %d frames", clips[i].seconds, static_cast<int>(clips[i].seconds * fps));
        list->AddText(pos + ImVec2(px(44), px(20)), bui::color(theme::textMuted), detail);
        const char* role = i == state.idleRole ? "IDLE" : i == state.thinkingRole ? "THINKING" : nullptr;
        if (role) {
            const ImVec2 size = ImGui::CalcTextSize(role);
            const ImVec2 at(pos.x + w - size.x - px(20), pos.y + (h - px(16)) * 0.5f);
            list->AddRectFilled(at, at + ImVec2(size.x + px(10), px(16)), bui::color(i == state.idleRole ? 0x2e5a8cff : 0x6a4a8cff), px(8));
            list->AddText(at + ImVec2(px(5), (px(16) - size.y) * 0.5f), bui::color(0xffffffff), role);
        }
    }
    bui::endBody();
}

void textEditor(const char* areaName) {
    bui::beginHeader();
    editorSwitch(areaName);
    ImGui::SameLine();
    if (bui::pulldown("Text")) {
        if (bui::menuItem("Save", "Ctrl S")) report("Saved personality");
        if (bui::menuItem("Revert")) report("Reverted personality");
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (bui::pulldown("Edit")) {
        bui::menuItem("Undo", "Ctrl Z");
        bui::menuItem("Redo", "Ctrl Shift Z");
        ImGui::Separator();
        bui::menuItem("Select All", "Ctrl A");
        ImGui::EndPopup();
    }
    ImGui::SameLine(0, px(8));
    static int file = 0;
    static constexpr const char* files[]{"Personality", "Operating Prompt"};
    if (bui::dropdown("##file", files[file], px(160), Icon::TextEditor)) {
        for (int i = 0; i < 2; ++i)
            if (bui::option(files[i], file == i)) file = i;
        bui::endDropdown();
    }
    ImGui::SameLine();
    alignRight(px(64));
    if (bui::button("Save", {px(64), 0}, true)) report("Saved personality");
    bui::endHeader();

    bui::beginBody("##text", 0x1d1d1dff, {0, 0}, false);
    auto* window = ImGui::GetCurrentWindow();
    const float gutter = px(14);
    window->DrawList->AddRectFilled(window->Pos, window->Pos + ImVec2(gutter, window->Size.y), bui::color(0x252525ff), px(6),
                                    ImDrawFlags_RoundCornersBottomLeft);
    ImGui::SetCursorScreenPos(window->Pos + ImVec2(gutter, 0));
    ImGui::PushFont(bui::mono(), 0.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {px(12), px(10)});
    ImGui::InputTextMultiline("##editor", state.prompt.data(), state.prompt.size(), {window->Size.x - gutter, window->Size.y},
                              ImGuiInputTextFlags_WordWrap);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PopFont();
    bui::endBody();
}

// ---------------------------------------------------------------------------------------------
// Top bar and status bar

void topBar(float height) {
    auto& io = ImGui::GetIO();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({io.DisplaySize.x, height});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(IM_COL32(0x18, 0x18, 0x18, 0xff)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::Begin("##topbar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    auto* list = ImGui::GetWindowDrawList();
    const float rowY = (height - px(22)) * 0.5f;
    bui::drawIcon(list, Icon::Logo, {px(18), height * 0.5f}, px(15), bui::color(0xff7eb3ff));
    ImGui::SetCursorScreenPos({px(32), rowY});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {px(2), 0});
    if (bui::pulldown("File")) {
        bui::menuItem("Open Model...", "Ctrl O");
        bui::menuItem("Save Character", "Ctrl S");
        bui::menuItem("Reload Settings", "F5");
        ImGui::Separator();
        bui::menuItem("Quit", "Ctrl Q");
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (bui::pulldown("Edit")) {
        if (bui::menuItem("Shortcuts...", nullptr, false, true, Icon::Keyboard)) state.tab = TabShortcuts;
        if (bui::menuItem("Desktop Settings...", nullptr, false, true, Icon::Desktop)) state.tab = TabDesktop;
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (bui::pulldown("Window")) {
        for (int i = 0; i < 4; ++i)
            if (bui::menuItem(workspaces[i], nullptr, state.workspace == i)) state.workspace = i;
        ImGui::Separator();
        if (bui::menuItem("Reset Layout")) state.resetLayout = true;
        if (bui::menuItem("Performance Overlay", "F2", state.perfOverlay)) state.perfOverlay = !state.perfOverlay;
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (bui::pulldown("Help")) {
        bui::menuItem("Studio Basics");
        bui::menuItem("About WaifuAI");
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();

    // Workspace tabs.
    ImGui::SameLine(0, px(18));
    float x = ImGui::GetCursorScreenPos().x;
    for (int i = 0; i < 4; ++i) {
        const ImVec2 size(ImGui::CalcTextSize(workspaces[i]).x + px(22), height - px(5));
        const ImRect bb({x, px(5)}, {x + size.x, height});
        ImGui::SetCursorScreenPos(bb.Min);
        ImGui::PushID(i);
        ImGui::InvisibleButton("##workspace", bb.GetSize());
        ImGui::PopID();
        const bool hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked()) state.workspace = i;
        const bool active = state.workspace == i;
        if (active) list->AddRectFilled(bb.Min, bb.Max, bui::color(theme::header), px(5), ImDrawFlags_RoundCornersTop);
        else if (hovered) list->AddRectFilled(bb.Min, bb.Max, bui::color(0xffffff0c), px(5), ImDrawFlags_RoundCornersTop);
        const ImVec2 t = ImGui::CalcTextSize(workspaces[i]);
        list->AddText({bb.GetCenter().x - t.x * 0.5f, bb.GetCenter().y - t.y * 0.5f},
                      bui::color(active ? 0xffffffff : hovered ? theme::text : theme::textDim), workspaces[i]);
        x += size.x + px(1);
    }

    // Right side: character switcher and Go Live.
    const float liveWidth = px(92), characterWidth = px(130);
    const float right = io.DisplaySize.x - px(8);
    if (right - liveWidth - characterWidth - px(6) > x + px(10)) {
        ImGui::SetCursorScreenPos({right - liveWidth - characterWidth - px(6), rowY});
        if (bui::dropdown("##character", characters[state.character], characterWidth, Icon::Character)) {
            for (int i = 0; i < static_cast<int>(characters.size()); ++i)
                if (bui::option(characters[i], state.character == i)) {
                    state.character = i;
                    report(std::string("Switched to ") + characters[i]);
                }
            ImGui::Separator();
            bui::option("New Character...", false, Icon::Plus);
            bui::endDropdown();
        }
        ImGui::SameLine(0, px(6));
        if (bui::button("Go Live", {liveWidth, 0}, true, Icon::Live)) report("Going live. Ctrl+Shift+F4 returns to Studio.");
        bui::hint("Go Live\nPut her on your desktop. Ctrl+Shift+F4 returns to Studio.");
    }
    ImGui::End();
}

void mouseGlyph(ImDrawList* list, ImVec2 pos, int button) {
    const float w = px(9), h = px(13);
    list->AddRect(pos, pos + ImVec2(w, h), bui::color(theme::textDim), px(4), 0, px(1));
    if (button == 0) list->AddRectFilled(pos, pos + ImVec2(w * 0.5f, h * 0.45f), bui::color(theme::text), px(4), ImDrawFlags_RoundCornersTopLeft);
    if (button == 2) list->AddRectFilled(pos + ImVec2(w * 0.5f, 0), pos + ImVec2(w, h * 0.45f), bui::color(theme::text), px(4), ImDrawFlags_RoundCornersTopRight);
    if (button == 1) list->AddRectFilled(pos + ImVec2(w * 0.5f - px(1), px(2)), pos + ImVec2(w * 0.5f + px(1), px(6)), bui::color(theme::text));
}

void statusBar(float height) {
    auto& io = ImGui::GetIO();
    ImGui::SetNextWindowPos({0, io.DisplaySize.y - height});
    ImGui::SetNextWindowSize({io.DisplaySize.x, height});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(IM_COL32(0x1f, 0x1f, 0x1f, 0xff)));
    ImGui::Begin("##statusbar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
                 ImGuiWindowFlags_NoInputs);
    ImGui::PopStyleColor();
    auto* list = ImGui::GetWindowDrawList();
    const float y = io.DisplaySize.y - height;
    const float textY = y + (height - ImGui::GetTextLineHeight()) * 0.5f;
    struct Hint {
        int button;
        const char* text;
    };
    std::vector<Hint> hints;
    switch (state.hovered) {
    case Editor::Viewport: hints = {{0, "Select"}, {1, "Orbit View"}, {2, "Orbit View"}, {-1, "Wheel  Zoom"}, {-1, "F  Frame Model"}}; break;
    case Editor::Properties: hints = {{0, "Drag to Change"}, {-1, "Ctrl Click  Type Value"}, {-1, "Shift Drag  Precise"}}; break;
    case Editor::Outliner: hints = {{0, "Select"}, {-1, "Click Eye  Hide in Viewport"}}; break;
    case Editor::Timeline: hints = {{0, "Scrub"}, {-1, "Space  Play / Pause"}, {-1, "Tab  Next Animation"}}; break;
    case Editor::ClipLibrary: hints = {{0, "Choose Clip"}, {-1, "Double Click  Play"}}; break;
    case Editor::TextEditor: hints = {{-1, "Ctrl S  Save Personality"}}; break;
    default: break;
    }
    float x = px(10);
    for (const auto& h : hints) {
        if (h.button >= 0) {
            mouseGlyph(list, {x, y + (height - px(13)) * 0.5f}, h.button);
            x += px(14);
        }
        list->AddText({x, textY}, bui::color(theme::textDim), h.text);
        x += ImGui::CalcTextSize(h.text).x + px(18);
    }

    // Report message, then voice status.
    const double age = ImGui::GetTime() - state.reportTime;
    if (age < 4.0) {
        const float alpha = static_cast<float>(std::min(1.0, (4.0 - age) * 2.0));
        x += px(10);
        bui::drawIcon(list, Icon::Check, {x + px(6), y + height * 0.5f}, px(12), bui::color(theme::live, alpha));
        list->AddText({x + px(16), textY}, bui::color(theme::text, alpha), state.report.c_str());
    }
    char right[160];
    const std::size_t triangles = model.avatar ? model.avatar->triangleCount() : 48210;
    std::snprintf(right, sizeof(right), "%s  |  %zu tris  |  %.0f fps  |  WaifuAI 0.1.0", characters[state.character], triangles, io.Framerate);
    const float rw = ImGui::CalcTextSize(right).x;
    list->AddText({io.DisplaySize.x - rw - px(12), textY}, bui::color(theme::textMuted), right);
    const char* voice = "Voice: Listening";
    const float vw = ImGui::CalcTextSize(voice).x;
    const float vx = io.DisplaySize.x - rw - px(36) - vw;
    if (vx > x + px(20)) {
        const float pulse = 0.6f + 0.4f * std::sin(static_cast<float>(ImGui::GetTime()) * 3.0f);
        list->AddCircleFilled({vx - px(9), y + height * 0.5f}, px(4), bui::color(theme::live, pulse));
        list->AddText({vx, textY}, bui::color(theme::textDim), voice);
    }
    ImGui::End();
}

// ---------------------------------------------------------------------------------------------

void handleShortcuts() {
    auto& io = ImGui::GetIO();
    if (state.recording >= 0) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            state.recording = -1;
            return;
        }
        for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END; ++key) {
            const auto k = static_cast<ImGuiKey>(key);
            if (k == ImGuiKey_LeftCtrl || k == ImGuiKey_RightCtrl || k == ImGuiKey_LeftShift || k == ImGuiKey_RightShift ||
                k == ImGuiKey_LeftAlt || k == ImGuiKey_RightAlt || k == ImGuiKey_LeftSuper || k == ImGuiKey_RightSuper ||
                (k >= ImGuiKey_MouseLeft && k <= ImGuiKey_MouseWheelY) || k >= ImGuiKey_ReservedForModCtrl)
                continue;
            if (!ImGui::IsKeyPressed(k, false)) continue;
            std::string name;
            if (io.KeyCtrl) name += "Ctrl+";
            if (io.KeyShift) name += "Shift+";
            if (io.KeyAlt) name += "Alt+";
            name += ImGui::GetKeyName(k);
            state.shortcuts[state.recording] = name;
            report("Shortcut set to " + name);
            state.recording = -1;
            break;
        }
        return;
    }
    if (io.WantTextInput) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) state.playing = !state.playing;
    if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
        state.clip = (state.clip + 1) % clipCount;
        state.time = 0.0f;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) state.perfOverlay = !state.perfOverlay;
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_PageDown)) state.workspace = (state.workspace + 1) % 4;
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_PageUp)) state.workspace = (state.workspace + 3) % 4;
}

void loadPrompt() {
#ifdef WAIFU_PROTOTYPE_PROMPT
    std::ifstream file(WAIFU_PROTOTYPE_PROMPT, std::ios::binary);
    if (file) {
        std::stringstream text;
        text << file.rdbuf();
        const std::string content = text.str();
        std::snprintf(state.prompt.data(), state.prompt.size(), "%s", content.c_str());
        return;
    }
#endif
    std::snprintf(state.prompt.data(), state.prompt.size(), "You are Cissia, a cheerful desktop companion.\n");
}

void drawFrame(float topHeight, float statusHeight) {
    auto& io = ImGui::GetIO();
    // Animation and camera easing.
    if (state.playing) {
        state.time += io.DeltaTime * state.playbackSpeed;
        if (state.time > clips[state.clip].seconds) state.time = state.looping ? 0.0f : clips[state.clip].seconds;
    }
    if (state.animatingView) {
        const float t = 1.0f - std::exp(-12.0f * io.DeltaTime);
        state.yaw += (state.goalYaw - state.yaw) * t;
        state.pitch += (state.goalPitch - state.pitch) * t;
        if (std::abs(state.goalYaw - state.yaw) < 0.001f && std::abs(state.goalPitch - state.pitch) < 0.001f) state.animatingView = false;
    }
    state.frameTimes[state.frameIndex] = io.DeltaTime * 1000.0f;
    state.frameIndex = (state.frameIndex + 1) % 120;
    handleShortcuts();

    topBar(topHeight);
    statusBar(statusHeight);

    // Host window that holds the active workspace's dock layout.
    const ImVec2 hostPos(0, topHeight);
    const ImVec2 hostSize(io.DisplaySize.x, io.DisplaySize.y - topHeight - statusHeight);
    ImGui::SetNextWindowPos(hostPos);
    ImGui::SetNextWindowSize(hostSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {px(3), px(3)});
    ImGui::Begin("##workspace_host", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
                 ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    const ImVec2 dockSize = ImGui::GetContentRegionAvail();
    for (int i = 0; i < 4; ++i) {
        const ImGuiID id = workspaceLayouts[i].dock;
        if (i == state.workspace) {
            if (state.resetLayout || !ImGui::DockBuilderGetNode(id)) buildDock(i, dockSize);
            ImGui::DockSpace(id, dockSize, ImGuiDockNodeFlags_NoDockingOverCentralNode);
        } else if (ImGui::DockBuilderGetNode(id)) {
            ImGui::DockSpace(id, dockSize, ImGuiDockNodeFlags_KeepAliveOnly);
        }
    }
    state.resetLayout = false;
    ImGui::End();

    for (const auto& area : workspaceLayouts[state.workspace].areas) {
        if (bui::beginArea(area.name)) {
            const Editor editor = state.areaEditors[area.name];
            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) state.hovered = editor;
            switch (editor) {
            case Editor::Viewport: viewportEditor(area.name); break;
            case Editor::Outliner: outlinerEditor(area.name); break;
            case Editor::Properties: propertiesEditor(area.name); break;
            case Editor::Timeline: timelineEditor(area.name); break;
            case Editor::TextEditor: textEditor(area.name); break;
            case Editor::ClipLibrary: clipLibraryEditor(area.name); break;
            default: break;
            }
        }
        bui::endArea();
    }
}

void saveScreenshot(GLFWwindow* window, const std::string& path) {
    int width = 0, height = 0;
    glfwGetFramebufferSize(window, &width, &height);
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    stbi_flip_vertically_on_write(1);
    stbi_write_png(path.c_str(), width, height, 4, pixels.data(), width * 4);
}

// Fills the clip list from the loaded model, leaving out facial-expression clips like Studio does.
int findClip(const std::string& name) {
    for (int i = 0; i < clipCount; ++i)
        if (name == clips[i].name) return i;
    return -1;
}

void useAvatar(std::unique_ptr<waifu::Avatar> avatar, const std::filesystem::path& path) {
    std::vector<std::pair<std::string, float>> list;
    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < avatar->clipCount(); ++i) {
        const std::string name(avatar->clipName(i));
        if (name.find("_Facial_") != std::string::npos) continue;
        list.emplace_back(name, std::max(avatar->clipDuration(i), 1.0f / fps));
        indices.push_back(i);
    }
    model.avatar = std::move(avatar);
    model.bounds = model.avatar->bounds();
    model.radius = glm::length(model.bounds.max - model.bounds.min) * 0.5f;
    if (!(model.radius > 0.0f) || !std::isfinite(model.radius)) model.radius = 1.0f;
    const auto u8 = path.filename().u8string();
    model.path.assign(u8.begin(), u8.end());
    if (list.empty()) setMockClips();
    else setClips(list, indices);
    state.clip = 0;
    state.time = 0.0f;
    model.previewTime = 0.0f;
    frameModel();
    state.yaw = state.goalYaw;
    state.pitch = state.goalPitch;
    state.animatingView = false;
}

// Loads a saved character: its model, render settings, animation roles and personality.
void loadCharacter(int index) {
    model.loaded = index;
    if (index < 0 || index >= static_cast<int>(model.entries.size())) return;
    const auto& entry = model.entries[index];
    try {
        const waifu::CharacterProfile profile = model.library->load(entry.id);
        useAvatar(std::make_unique<waifu::Avatar>(profile.model), profile.model);
        state.settings = profile.rendering;
        state.view = std::clamp(profile.renderView, 0, 4);
        state.looping = profile.looping;
        if (const int clip = findClip(profile.clip); clip >= 0) state.clip = clip;
        if (const int idle = findClip(profile.idle); idle >= 0) state.idleRole = idle;
        if (const int thinking = findClip(profile.thinking); thinking >= 0) state.thinkingRole = thinking;
        if (const auto text = waifu::readPersonality(model.library->personalityPath(entry.id)))
            std::snprintf(state.prompt.data(), state.prompt.size(), "%s", text->c_str());
        std::snprintf(state.characterName, sizeof(state.characterName), "%s", entry.name.c_str());
        state.activeRow = entry.name;
        report("Loaded " + entry.name);
    } catch (const std::exception& error) {
        report(std::string("Could not load ") + entry.name + ": " + error.what());
        std::fprintf(stderr, "Could not load %s: %s\n", entry.name.c_str(), error.what());
    }
}

// Finds the saved characters the real app uses (%LOCALAPPDATA%\WaifuAI\characters) and picks the active one.
void openLibrary(const std::string& wanted) {
    const auto environment = [](const wchar_t* name) -> std::filesystem::path {
#ifdef _WIN32
        wchar_t* value = nullptr;
        std::size_t length = 0;
        std::filesystem::path result;
        if (_wdupenv_s(&value, &length, name) == 0 && value) result = value;
        std::free(value);
        return result;
#else
        const std::wstring wide(name);
        const char* value = std::getenv(std::string(wide.begin(), wide.end()).c_str());
        return value ? std::filesystem::path(value) : std::filesystem::path();
#endif
    };
    std::filesystem::path directory = environment(L"WAIFU_CHARACTER_DIRECTORY");
    if (directory.empty()) {
        if (const auto local = environment(L"LOCALAPPDATA"); !local.empty()) directory = local / "WaifuAI" / "characters";
    }
    if (directory.empty() || !std::filesystem::is_directory(directory)) return;
    try {
        model.library = std::make_unique<waifu::CharacterLibrary>(directory);
        model.entries = model.library->entries();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Could not read characters: %s\n", error.what());
        return;
    }
    if (model.entries.empty()) return;
    std::vector<std::string> names;
    for (const auto& entry : model.entries) names.push_back(entry.name);
    setCharacters(names);
    const std::string active = wanted.empty() ? model.library->lastSelected() : wanted;
    state.character = 0;
    for (int i = 0; i < static_cast<int>(model.entries.size()); ++i)
        if (model.entries[i].id == active || model.entries[i].name == active) state.character = i;
}

// Draws the loaded model into the viewport area with the real renderer, before ImGui draws over it.
void renderViewport(GLFWwindow* window, int framebufferWidth, int framebufferHeight) {
    if (!model.avatar || !model.renderer || !model.viewportVisible) return;
    int windowWidth = 0, windowHeight = 0;
    glfwGetWindowSize(window, &windowWidth, &windowHeight);
    if (!windowWidth || !windowHeight) return;
    const float sx = static_cast<float>(framebufferWidth) / windowWidth;
    const float sy = static_cast<float>(framebufferHeight) / windowHeight;
    const ImRect& r = model.viewport;
    const int left = std::clamp(static_cast<int>(std::lround(r.Min.x * sx)), 0, framebufferWidth);
    const int right = std::clamp(static_cast<int>(std::lround(r.Max.x * sx)), 0, framebufferWidth);
    const int top = std::clamp(static_cast<int>(std::lround(r.Min.y * sy)), 0, framebufferHeight);
    const int bottom = std::clamp(static_cast<int>(std::lround(r.Max.y * sy)), 0, framebufferHeight);
    const int width = right - left, height = bottom - top;
    if (width <= 0 || height <= 0) return;

    // Same orbit camera as the overlays, converted to the model's Y-up space.
    const glm::vec3 offset{std::cos(state.pitch) * std::cos(state.yaw), std::cos(state.pitch) * std::sin(state.yaw), std::sin(state.pitch)};
    const glm::vec3 target = toYup(state.target) + model.avatar->groundMotion();
    const glm::vec3 eye = target + toYup(offset) * state.distance;
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    glm::mat4 projection;
    if (state.ortho) {
        const float h = state.distance * 0.42f;
        projection = glm::ortho(-h * aspect, h * aspect, -h, h, -model.radius * 20.0f, model.radius * 20.0f);
    } else {
        projection = glm::perspective(glm::radians(40.0f), aspect, model.radius * 0.005f, state.distance + model.radius * 16.0f);
    }
    const waifu::SceneCamera camera{glm::lookAt(eye, target, {0, 1, 0}), projection, eye, model.radius, state.distance};
    model.renderer->draw(*model.avatar, camera, width, height, state.settings, static_cast<waifu::RenderView>(state.view),
                         {left, framebufferHeight - bottom});
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, framebufferWidth, framebufferHeight);
}

// Poses the model for the current clip and time, with hair motion when the clip has it.
void poseModel(float elapsed) {
    if (!model.avatar || clipCount == 0) return;
    const std::size_t clip = clips[std::clamp(state.clip, 0, clipCount - 1)].index;
    if (model.avatar->hasHairMotion(clip)) {
        if (state.settings.hair.preview && state.playing && elapsed <= 0.15f) model.previewTime += elapsed;
        else if (!state.settings.hair.preview) model.previewTime = 0.0f;
        model.avatar->advancePose(clip, state.time, elapsed, model.previewTime, state.settings.hair);
    } else {
        model.avatar->pose(clip, state.time);
    }
}

// Scripted input for --selftest: real ImGui mouse and key events at the 1600x900, 100% layout.
// Returns the number of the last frame it needs, and fills `failures` once checks run.
struct SelfTest {
    int failures = 0;
    float strengthBefore = 0.0f;

    void check(bool ok, const char* what) {
        std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
        if (!ok) ++failures;
    }

    void click(ImGuiIO& io, int frame, int at, float x, float y) {
        if (frame == at) io.AddMousePosEvent(x, y);
        if (frame == at + 1) io.AddMouseButtonEvent(0, true);
        if (frame == at + 2) io.AddMouseButtonEvent(0, false);
    }

    // Called before NewFrame.
    void input(ImGuiIO& io, int frame) {
        // A: click the AO Samples field without dragging, type 40, press Enter.
        click(io, frame, 5, 1502, 288);
        if (frame == 10) io.AddInputCharactersUTF8("40");
        if (frame == 11) io.AddKeyEvent(ImGuiKey_Enter, true);
        if (frame == 12) io.AddKeyEvent(ImGuiKey_Enter, false);
        // B: drag the AO Strength number field to the right.
        if (frame == 15) {
            strengthBefore = state.settings.ao.strength;
            io.AddMousePosEvent(1502, 396);
        }
        if (frame == 16) io.AddMouseButtonEvent(0, true);
        for (int i = 0; i < 6; ++i)
            if (frame == 17 + i) io.AddMousePosEvent(1502.0f + (i + 1) * 12.0f, 396);
        if (frame == 23) io.AddMouseButtonEvent(0, false);
        // D: collapse the Preview panel (the tab switched to Render with the camera).
        click(io, frame, 31, 1400, 107);
        // E: open a viewport header menu and leave it open for the screenshot.
        click(io, frame, 36, 110, 47);
    }

    // Called after the frame is drawn.
    void verify(int frame) {
        if (frame == 14) check(state.settings.ao.samples == 40, "Click a number field, type 40, Enter sets AO samples to 40");
        if (frame == 25)
            check(state.settings.ao.strength > strengthBefore + 0.05f, "Dragging a number field increases AO strength");
        if (frame == 35) std::printf("INFO  Clicked the Preview panel header; the screenshot should show it collapsed\n");
        if (frame == 42) check(ImGui::IsPopupOpen(0u, ImGuiPopupFlags_AnyPopupId), "A viewport header menu opens");
    }
};

} // namespace

int main(int argc, char** argv) {
    std::string screenshot;
    int width = 1600, height = 900, frames = 8;
    float scaleOverride = 0.0f;
    int startTab = -1;
    std::string searchText;
    bool selftest = false;
    bool noModel = false;
    std::string characterArg, modelArg;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (arg == "--screenshot") screenshot = next();
        else if (arg == "--size") {
            const std::string size = next();
            const auto x = size.find('x');
            if (x != std::string::npos) {
                width = std::atoi(size.c_str());
                height = std::atoi(size.c_str() + x + 1);
            }
        }
        else if (arg == "--workspace") state.workspace = std::clamp(std::atoi(next().c_str()), 0, 3);
        else if (arg == "--tab") startTab = std::clamp(std::atoi(next().c_str()), 0, TabCount - 1);
        else if (arg == "--scale") scaleOverride = static_cast<float>(std::atof(next().c_str()));
        else if (arg == "--frames") frames = std::max(2, std::atoi(next().c_str()));
        else if (arg == "--search") searchText = next();
        else if (arg == "--selftest") selftest = true;
        else if (arg == "--no-model") noModel = true;
        else if (arg == "--character") characterArg = next();
        else if (arg == "--model") modelArg = next();
        else if (arg == "--help") {
            std::puts("studio_ui_prototype [--size WxH] [--workspace 0-3] [--tab 0-9] [--scale s] [--search text] [--screenshot out.png]");
            return 0;
        }
    }

    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
    if (selftest) {
        // The scripted clicks assume this exact layout.
        width = 1600;
        height = 900;
        scaleOverride = 1.0f;
        frames = 45;
        state.workspace = 0;
        startTab = TabRender;
        searchText.clear();
        noModel = true;  // The scripted clicks assume the placeholder scene.
        if (screenshot.empty()) screenshot = "selftest.png";
    }
    if (!screenshot.empty()) glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(width, height, "WaifuAI Studio (UI prototype)", nullptr, nullptr);
    if (!window) return 1;
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);
    if (!gladLoadGL(glfwGetProcAddress)) return 1;
    if (const auto* renderer = glGetString(GL_RENDERER)) state.gpu = reinterpret_cast<const char*>(renderer);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    float scale = scaleOverride;
    if (scale <= 0.0f) {
        float sx = 1.0f, sy = 1.0f;
        glfwGetWindowContentScale(window, &sx, &sy);
        scale = std::max(1.0f, sx);
    }
    bui::setup(scale);
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 330 core");

    glEnable(GL_DEPTH_TEST);
    loadPrompt();
    buildLayouts();
    setMockClips();
    setCharacters(characterNames);
    std::unique_ptr<waifu::Renderer> renderer;
    if (!noModel) {
        try {
            renderer = std::make_unique<waifu::Renderer>();
            model.renderer = renderer.get();
            if (!modelArg.empty()) {
                const std::filesystem::path path(std::u8string(modelArg.begin(), modelArg.end()));
                useAvatar(std::make_unique<waifu::Avatar>(path), path);
            } else {
                openLibrary(characterArg);
                if (model.library && !model.entries.empty()) loadCharacter(state.character);
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "Model view unavailable: %s\n", error.what());
            report(std::string("Model view unavailable: ") + error.what());
        }
    }
    if (startTab >= 0) state.tab = startTab;
    if (!searchText.empty()) std::snprintf(state.propertySearch, sizeof(state.propertySearch), "%s", searchText.c_str());
    if (!screenshot.empty()) state.playing = false;

    int frame = 0;
    SelfTest test;
    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        if (selftest) test.input(io, frame);
        // Switching characters loads the new model between frames, where the GL context is free.
        if (model.library && state.character != model.loaded) loadCharacter(state.character);
        model.viewportVisible = false;
        ImGui::NewFrame();
        drawFrame(px(30), px(24));
        if (selftest) test.verify(frame);
        poseModel(io.DeltaTime);
        ImGui::Render();
        static bool vsync = true;
        if (state.settings.vsync != vsync) {
            vsync = state.settings.vsync;
            glfwSwapInterval(vsync ? 1 : 0);
        }
        int fbWidth = 0, fbHeight = 0;
        glfwGetFramebufferSize(window, &fbWidth, &fbHeight);
        glViewport(0, 0, fbWidth, fbHeight);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0x0a / 255.0f, 0x0a / 255.0f, 0x0a / 255.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        renderViewport(window, fbWidth, fbHeight);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        if (!screenshot.empty() && ++frame >= frames) {
            saveScreenshot(window, screenshot);
            break;
        }
        glfwSwapBuffers(window);
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    // GL resources go before the context.
    model.avatar.reset();
    model.renderer = nullptr;
    renderer.reset();
    glfwDestroyWindow(window);
    glfwTerminate();
    if (selftest) {
        std::printf("%s: %d failure(s)\n", test.failures ? "SELFTEST FAILED" : "SELFTEST PASSED", test.failures);
        return test.failures ? 1 : 0;
    }
    return 0;
}
