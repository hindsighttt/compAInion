#pragma once

#include "shortcut.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

struct GLFWwindow;

namespace waifu {

// Keeps the shortcut's key from also reaching the app in front. Belongs to the thread that calls update.
class ReservedHotkey {
public:
    ReservedHotkey() = default;
    ~ReservedHotkey();
    ReservedHotkey(const ReservedHotkey&) = delete;
    ReservedHotkey& operator=(const ReservedHotkey&) = delete;
    void update(Shortcut shortcut); // Unknown releases it

private:
    Shortcut shortcut_;
    void* layout_{};
    bool registered_{};
};

enum class PeekActivation { ToggleShortcut = 0, HoldAndHover = 1, HoldShortcut = 2 };

struct ThoughtBubbleSettings {
    static constexpr int interTypeface = 3;
    static constexpr int maxOffsetX = 320;
    static constexpr int maxRaise = 240;
    static constexpr int maxLower = 640;
    bool microphoneStyle = true;
    bool enabled{};
    bool tail = true;
    int widthPercent = 72;
    int textSize = 17;
    int padding = 12;
    int rounding = 18;
    int gap = 6;
    int borderWidth = 1;
    int typeface = 0;
    float opacity = 0.94f;
    std::array<float, 3> background{0.09f, 0.11f, 0.16f};
    std::array<float, 3> text{0.96f, 0.97f, 1.0f};
    std::array<float, 3> border{0.53f, 0.63f, 0.84f};
    // Moves the bubble from its default spot centered above the portrait, in overlay pixels. Positive x moves
    // it right. Positive y raises it and adds room above the portrait; negative y lowers it over her.
    int offsetX = 0;
    int offsetY = 0;
    bool operator==(const ThoughtBubbleSettings&) const = default;
};

// Card mode: a rounded graphite card holding her portrait, styled like the microphone overlay. It can be dragged
// anywhere in Live and either stays on top or appears like the corner peek and hides when it is not needed.
struct CardSettings {
    static constexpr int minSize = 160;
    static constexpr int maxSize = 560;
    bool enabled = false;
    bool peek = false; // False: always on top. True: shown with the peek shortcut or a reply, hidden otherwise.
    int size = 300;
    int rounding = 34;
    int padding = 8; // Frame thickness around the portrait.
    bool graphite = true; // The microphone overlay's graphite frame. Off uses the frame and border colors.
    bool shadow = true;
    bool innerOutline = true;
    int borderWidth = 1;
    float opacity = 1.0f;
    float backdropOpacity = 1.0f;
    std::array<float, 3> frame{0.04f, 0.04f, 0.05f};
    std::array<float, 3> border{0.25f, 0.25f, 0.25f};
    std::array<float, 3> backdrop{0.0f, 0.0f, 0.0f};
    bool operator==(const CardSettings&) const = default;
};

struct CornerPeekSettings {
    bool cornerPeek = false;
    CardSettings card;
    // Whether the portrait appears and hides on demand (corner peek, or card mode set to peek).
    [[nodiscard]] bool peekMode() const { return cornerPeek || (card.enabled && card.peek); }
    int corner = 3; // Top left, top right, bottom left, bottom right.
    Shortcut peek{GLFW_KEY_F8, GLFW_MOD_CONTROL | GLFW_MOD_SHIFT};
    int size = 440;
    std::array<float, 3> centerColor{0.58f, 0.82f, 0.97f};
    std::array<float, 3> edgeColor{0.34f, 0.59f, 0.85f};
    float opacity = 0.66f;
    float feather = 0.72f;
    PeekActivation activation = PeekActivation::ToggleShortcut;
    bool listenWithPeek = false;
    float gradientSize = 1.0f;
    float portraitZoom = 1.0f;
    float portraitHeight = 0.0f;
    float portraitBottomFade = 0.15f;
    // Shapes the fading edge of the gradient. Below 1 the fade spreads inward, above 1 it hugs the rim.
    float gradientAlphaFalloff = 1.0f;
    // Shapes the center-to-edge color blend. Below 1 reaches the edge color sooner, above 1 holds the center color longer.
    float gradientColorFalloff = 1.0f;
    ThoughtBubbleSettings thoughtBubble;
    bool operator==(const CornerPeekSettings&) const = default;

    [[nodiscard]] static std::optional<CornerPeekSettings> load(const std::filesystem::path& path);
    void save(const std::filesystem::path& path) const;
};

struct DesktopPresentation : CornerPeekSettings {
    Shortcut openStudio{GLFW_KEY_F4, GLFW_MOD_CONTROL | GLFW_MOD_SHIFT};
    std::array<Shortcut, studioActions.size()> studio = defaultStudioShortcuts;
    bool operator==(const DesktopPresentation&) const = default;

    [[nodiscard]] static DesktopPresentation load(const std::filesystem::path& path);
    void save(const std::filesystem::path& path) const;
};

class DesktopOverlay {
public:
    enum class Action { None, OpenStudio, Exit, CopyDictation };
    struct Surface {
        int width;
        int height;
        void* pixels;
        float pixelScale = 1.0f; // How many of these pixels one in the settings is.
    };
    struct CornerLayout {
        int workWidth;
        int workHeight;
        int x;
        int y;
        int size;
        int headroom{};
    };

    DesktopOverlay();
    ~DesktopOverlay();
    void open(GLFWwindow* studioWindow, const DesktopPresentation& presentation);
    void close(); // Ends Live. The tray icon stays.
    // Adds the tray icon, which stays until destruction. Calling again keeps its tooltip on the Studio shortcut.
    void showTray(const DesktopPresentation& presentation);
    void setDictationAvailable(bool available);
    // Called before the tray menu opens and repeatedly while it is open: the caller's loop is stopped then.
    void whileMenuOpen(std::function<void()> work);
    [[nodiscard]] Action takeAction();
    // Mouse input on her in Live mode. Dragging and scrolling are handled by the overlay itself; rotation
    // (right-drag, in screen pixels) and a double-click reset are passed on for the camera.
    struct ViewInput {
        float rotateX = 0.0f;
        float rotateY = 0.0f;
        bool reset = false;
    };
    [[nodiscard]] ViewInput takeViewInput();
    // Where she stands on screen (bottom center, in screen pixels) and her size, for saving between sessions.
    struct Placement {
        long x = 0;
        long y = 0;
        float scale = 1.0f;
        bool operator==(const Placement&) const = default;
    };
    [[nodiscard]] std::optional<Placement> placement() const;
    void restorePlacement(Placement placement);
    // The part of the screen her window covers, in screen pixels, while she can be seen there.
    struct Area {
        long left, top, right, bottom;
    };
    [[nodiscard]] std::optional<Area> onScreen() const;
    // Keeps compAInion's windows (the Live overlay and Studio) out of screen captures while hidden is true, so
    // her own screenshots show what is behind her. Other apps' captures are unaffected otherwise.
    void setCaptureHidden(GLFWwindow* studioWindow, bool hidden);
    [[nodiscard]] Surface surface(float elapsed, bool replying = false);
    [[nodiscard]] std::optional<bool> cornerListening() const;
    void present(std::string_view thought = {});
    [[nodiscard]] static CornerLayout previewLayout(GLFWwindow* studioWindow, const DesktopPresentation& presentation);
    static void composeCornerBackground(Surface surface, const DesktopPresentation& presentation);
    // Room around the card for its shadow, in pixels on each side. The card surface is size + 2 * margin square.
    [[nodiscard]] static int cardMargin(const CardSettings& card);
    // Frames the rendered portrait in the card: backdrop, graphite or custom frame, rounded clip, shadow.
    static void composeCard(Surface surface, const CardSettings& card);
    static void composeThoughtBubble(Surface surface, int portraitSize, const ThoughtBubbleSettings& settings,
                                     std::string_view thought);
    // Where composeThoughtBubble draws the bubble body, in pixels from the top left of the overlay.
    struct BubbleBounds {
        int left;
        int top;
        int width;
        int height;
    };
    [[nodiscard]] static std::optional<BubbleBounds> thoughtBubbleBounds(int width, int height, int portraitSize,
                                                                         const ThoughtBubbleSettings& settings);
    // Limits the offset to spots that keep the whole bubble inside an overlay with this portrait size.
    static void clampThoughtOffset(ThoughtBubbleSettings& settings, int portraitSize);
    [[nodiscard]] static bool globalShortcutDown(Shortcut shortcut);
    // A key or mouse button that is not part of the shortcut is down.
    [[nodiscard]] static bool otherKeyDown(Shortcut shortcut);
    // Presses a key that does nothing, so releasing a held Alt is not taken as a call for the menu bar.
    static void maskAltRelease();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The level meter shown while she listens or the user dictates. It draws on a thread of its own; update only
// says whether it may show, and throws if drawing failed.
class MicrophoneOverlay {
public:
    explicit MicrophoneOverlay(std::filesystem::path levelFile);
    ~MicrophoneOverlay();
    void update(bool enabled, GLFWwindow* studioWindow);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// What the user is saying, as captions near the bottom of the screen while they talk. The voice process keeps
// the text in a file; the overlay never takes the mouse.
class TranscriptOverlay {
public:
    static constexpr int maxLines = 3;

    explicit TranscriptOverlay(std::filesystem::path textFile);
    ~TranscriptOverlay();
    // onDesktop: Studio is closed, so words she can't say out loud are shown here. aboveMeter leaves room for the
    // microphone overlay underneath.
    void update(double now, bool enabled, bool onDesktop, bool aboveMeter, GLFWwindow* studioWindow);
    // Reads the file and returns whether there is something to show. update does this itself. A message from the
    // app shows even when not enabled.
    bool advance(double now, bool enabled, bool onDesktop = false);
    [[nodiscard]] bool showing() const;
    void setCaptureHidden(bool hidden);
    // Draws the captions for this text off screen. Returns bottom-up premultiplied pixels and the line count.
    struct Picture {
        int width = 0;
        int height = 0;
        int lines = 0;
        std::vector<std::uint8_t> pixels;
    };
    [[nodiscard]] static Picture draw(std::string_view text, float scale);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// A yes-or-no question near the bottom of the screen. It never takes the keyboard from the app in front, and goes
// away by itself when it is left alone.
class QuestionOverlay {
public:
    enum class Answer { None, Yes, No, Ignored };

    QuestionOverlay();
    ~QuestionOverlay();
    // Shows the question, or hides it when empty. While hold is true it waits out of sight.
    Answer update(double now, std::string_view question, bool hold, bool aboveMeter, GLFWwindow* studioWindow);
    void setCaptureHidden(bool hidden);
    [[nodiscard]] static TranscriptOverlay::Picture draw(std::string_view question, float scale);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace waifu
