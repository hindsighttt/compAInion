#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace waifu {

using ApprovalColor = std::array<float, 4>; // Red, green, blue and opacity.

// The interface's colors, as chosen in Appearance.
struct ApprovalLook {
    ApprovalColor accent{1.0f, 0.478f, 0.659f, 1.0f}, onAccent{0.106f, 0.043f, 0.071f, 1.0f};
    ApprovalColor frame{0.0f, 0.0f, 0.0f, 1.0f}, surface{0.078f, 0.075f, 0.078f, 1.0f}, panel{0.114f, 0.106f, 0.114f, 1.0f};
    ApprovalColor text{0.98f, 0.973f, 0.976f, 1.0f}, dim{0.655f, 0.627f, 0.643f, 1.0f};
    ApprovalColor control{0.98f, 0.973f, 0.976f, 0.08f}, controlHover{0.98f, 0.973f, 0.976f, 0.14f};
    bool operator==(const ApprovalLook&) const = default;
};

// What is on screen around the prompt.
struct ApprovalScene {
    struct Area {
        long left = 0, top = 0, right = 0, bottom = 0;
    };
    bool live = false;       // She stands on the desktop, or is about to appear there.
    std::optional<Area> her; // Where, in screen pixels.
    void* studio = nullptr;  // Studio's window.
    ApprovalLook look;
    bool captureHidden = false;
};

// Asks whether she may do something, in a window of its own. tools/approvals.py writes the question into the voice
// folder and reads the answer there. Only a click on the button, or that button chosen with the keyboard, allows it.
// The window runs on its own thread, so a model that is being loaded can't hold it up.
class ApprovalPrompt {
public:
    static constexpr const wchar_t* windowClass = L"compAInionApproval"; // tools/approvals.py looks for it.

    ApprovalPrompt(std::filesystem::path folder, std::filesystem::path fonts);
    ~ApprovalPrompt();
    void update(ApprovalScene scene);

    // The window's contents for a request, off screen: bottom-up premultiplied pixels. For tests and pictures.
    struct Pose {
        float scroll = 0.0f;
        int hovered = -1; // 0 = don't allow, 1 = allow.
    };
    struct Picture {
        int width = 0, height = 0;
        std::vector<std::uint8_t> pixels;
        std::array<ApprovalScene::Area, 2> buttons; // Don't allow, allow.
        float scrollable = 0.0f; // How far the details can be scrolled.
    };
    [[nodiscard]] static std::optional<Picture> draw(std::string_view request, const std::filesystem::path& fonts,
                                                     float scale, const Pose& pose);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace waifu
