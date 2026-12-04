#pragma once

#include <filesystem>
#include <memory>

namespace waifu {

class Avatar;
struct RenderSettings;

// Feeds the phone app, which draws the character itself with ports of this renderer and its shaders
// (tools/remote_stage). Sent to the phone app bridge (tools/remote_bridge.py), which passes
// WAIFU_REMOTE_VIEW=<port>:<key> to the viewer; without it, fromEnvironment() returns null and nothing changes.
//
// Once per connection or character: the shader folder (D), the scene manifest (M); the render settings (S)
// whenever they change; and while a phone watches, the pose (P) at the rate it asks for. A one-shot "snapshot"
// command renders a PNG here (J) together with its pose, so the phone's drawing can be checked against this one.
// Sending happens on a worker thread, so a slow network never holds up the desktop.
class RemoteView {
public:
    static std::unique_ptr<RemoteView> fromEnvironment();
    ~RemoteView();
    RemoteView(const RemoteView&) = delete;
    RemoteView& operator=(const RemoteView&) = delete;

    // Call once per frame, after the avatar is posed, with the GL context current.
    void update(const Avatar& avatar, const RenderSettings& settings, const std::filesystem::path& shaders,
                double now);

private:
    struct Impl;
    explicit RemoteView(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace waifu
