// The overlays for talking: the microphone's level meter, live captions, and the question about a dictated word.

#include "microphone_meter.hpp"
#include "overlay_drawing.hpp"

#ifdef __APPLE__
#include "wide_text.hpp"
#else
#include <dwmapi.h>
#include <timeapi.h>
#include <windowsx.h>
#include "wide_text.hpp"

#define GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_NATIVE_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#endif

#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stop_token>
#include <thread>
#include <utility>

namespace waifu {
#ifdef __APPLE__
namespace {

// Clicks go through it. Like a topmost window it also shows over full-screen apps.
HWND createOverlay(const char* title, mac::OverlayWindow::Mouse mouse = {}) {
    return {new mac::OverlayWindow(title, std::move(mouse))};
}

} // namespace
#endif

// Draws on its own thread, in step with the display, so rendering the character does not make the wave stutter.
struct MicrophoneOverlay::Impl {
    using Clock = std::chrono::steady_clock;
    static constexpr int columns = MicrophoneMeter::columns;
    static constexpr float width = 166.0f, height = 42.0f;

    std::filesystem::path levelFile;

    // Shared with the thread that calls update.
    std::mutex mutex;
    std::condition_variable_any wake;
    bool enabled = false;
    HWND studio{};
    std::exception_ptr error;

    // The drawing thread's own.
    HWND window{};
    HMONITOR monitor{};
    LayeredBitmap bitmap;
    std::vector<OverlayPixel> shell;
    MicrophoneMeter meter;
    std::uint64_t lastSample{};
    Clock::time_point lastLevelAt{}, nextRead{};
    float dpiScale = 1.0f;
    float opacity = 0.0f;
    bool capturing = false;

    std::jthread thread; // Last, so it stops before anything it uses is gone.

    explicit Impl(std::filesystem::path file) : levelFile(std::move(file)) {
        thread = std::jthread([this](std::stop_token stop) {
            try {
                run(stop);
            } catch (...) {
                const std::lock_guard lock(mutex);
                error = std::current_exception();
            }
            if (window) DestroyWindow(window); // Only the thread that made a window can destroy it.
        });
    }

    void resize() {
        const LONG columnsWide = std::lround(width * dpiScale), rows = std::lround(height * dpiScale);
        if (bitmap.size.cx == columnsWide && bitmap.size.cy == rows) return;
        bitmap.resize(columnsWide, rows);
        shell.assign(static_cast<std::size_t>(columnsWide) * rows, {});
        for (LONG y = 0; y < rows; ++y) {
            const float dy = (static_cast<float>(y) + 0.5f) / dpiScale - height * 0.5f - 1.0f;
            for (LONG x = 0; x < columnsWide; ++x) {
                const float px = (static_cast<float>(x) + 0.5f) / dpiScale;
                const float dx = std::max(0.0f, std::abs(px - width * 0.5f) - 62.0f);
                paintGraphiteShell(shell[y * columnsWide + x], std::hypot(dx, dy) - 16.0f, dy, dpiScale);
            }
        }
    }

    void paint() {
        auto* pixels = static_cast<OverlayPixel*>(bitmap.pixels);
        std::copy(shell.begin(), shell.end(), pixels);
        const float scale = dpiScale;
        constexpr float spacing = 4.0f, rowSpacing = 3.6f;
        constexpr float first = (width - spacing * (columns - 1)) * 0.5f;
        for (int column = 0; column < columns; ++column) {
            const float progress = std::min(1.0f, static_cast<float>(std::min(column, columns - 1 - column)) / 7.0f);
            const float edge = progress * progress * (3.0f - 2.0f * progress);
            if (edge == 0.0f) continue;
            const float reach = 0.16f + 3.18f * meter.level(column) * edge;
            const float centerX = first + spacing * column;
            for (int row = -3; row <= 3; ++row) {
                const float centerY = height * 0.5f + 1.0f + rowSpacing * row;
                const float light = std::clamp(reach - static_cast<float>(std::abs(row)), 0.0f, 1.0f);
                const float shade = 152.0f + 96.0f * light;
                const float alpha = edge * (0.17f + 0.83f * light);
                const float radius = 0.87f + 0.44f * light;
                const float extent = radius + 0.5f / scale;
                const LONG left = std::max(0L, static_cast<LONG>((centerX - extent) * scale));
                const LONG right = std::min(bitmap.size.cx - 1, static_cast<LONG>((centerX + extent) * scale));
                const LONG low = std::max(0L, static_cast<LONG>((centerY - extent) * scale));
                const LONG high = std::min(bitmap.size.cy - 1, static_cast<LONG>((centerY + extent) * scale));
                for (LONG y = low; y <= high; ++y) {
                    for (LONG x = left; x <= right; ++x) {
                        const float distance = std::hypot((static_cast<float>(x) + 0.5f) / scale - centerX,
                                                          (static_cast<float>(y) + 0.5f) / scale - centerY);
                        composite(pixels[y * bitmap.size.cx + x], shade, shade, shade,
                                  alpha * coverage(distance - radius, scale));
                    }
                }
            }
        }
    }

    // Sharing deletion lets the voice process replace the file while it is being read.
    void readLevel(Clock::time_point now) {
        if (now < nextRead) return;
        nextRead = now + std::chrono::milliseconds(10);
#ifdef __APPLE__
        std::ifstream input(levelFile);
#else
        const auto file = CreateFileW(levelFile.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        char text[64]{};
        DWORD length{};
        const bool read = ReadFile(file, text, sizeof(text), &length, nullptr) != FALSE;
        CloseHandle(file);
        if (!read) return;
        std::istringstream input(std::string(text, length));
#endif
        std::uint64_t sequence{};
        float sample{};
        if (!(input >> sequence >> sample) || sequence == lastSample || !std::isfinite(sample)) return;
        lastSample = sequence;
        lastLevelAt = now;
        capturing = sample >= 0.0f;
        if (capturing) meter.add(sample);
    }

    void run(std::stop_token stop) {
        auto previous = Clock::now();
        while (!stop.stop_requested()) {
            bool wanted{};
            HWND studioWindow{};
            {
                std::unique_lock lock(mutex);
                // Nothing on screen: sleep until turned on, then look for sound at a relaxed pace.
                if (opacity == 0.0f) {
                    if (!wake.wait(lock, stop, [&] { return enabled; })) break;
                    wake.wait_for(lock, stop, std::chrono::milliseconds(20), [] { return false; });
                    if (stop.stop_requested()) break;
                }
                wanted = enabled;
                studioWindow = studio;
            }
#ifdef _WIN32
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
#endif
            const auto now = Clock::now();
            const float elapsed = std::min(std::chrono::duration<float>(now - previous).count(), 0.1f);
            previous = now;
            if (!frame(now, elapsed, wanted, studioWindow)) continue;
#ifdef __APPLE__
            std::this_thread::sleep_until(now + std::chrono::microseconds(8300)); // The fastest Mac screens draw every 8.3 ms.
#else
            // Wait for the desktop's next frame. If that does not wait, sleep so this never spins.
            if (FAILED(DwmFlush()) || Clock::now() - now < std::chrono::milliseconds(2)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }
#endif
        }
    }

    // Returns whether the overlay is on screen.
    bool frame(Clock::time_point now, float elapsed, bool wanted, HWND studioWindow) {
        if (wanted) readLevel(now);
        const bool visible = wanted && capturing && now - lastLevelAt < std::chrono::milliseconds(280);
        if (visible && opacity == 0.0f) {
            auto target = GetForegroundWindow();
            if (!target) target = studioWindow;
            monitor = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
            dpiScale = std::clamp(static_cast<float>(GetDpiForWindow(target)) / 96.0f, 1.0f, 3.0f);
            meter.clear();
            elapsed = 1.0f / 60.0f;
        }
        opacity = std::clamp(opacity + elapsed * (visible ? 11.4f : -7.8f), 0.0f, 1.0f);
        if (opacity == 0.0f) {
            if (window && IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
            return false;
        }
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) {
            monitor = MonitorFromWindow(studioWindow, MONITOR_DEFAULTTOPRIMARY);
            if (!GetMonitorInfoW(monitor, &info)) return true;
        }
        if (!window) {
#ifdef __APPLE__
            window = createOverlay("compAInion Microphone");
#else
            window = CreateWindowExW(overlayStyles, L"STATIC", L"compAInion Microphone", WS_POPUP,
                                     0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
#endif
            if (!window) fail("Could not create the microphone overlay");
        }
        if (!visible) meter.silence();
        meter.advance(elapsed);
        resize();
        paint();
        const auto& area = info.rcWork;
        const POINT position{area.left + (area.right - area.left - bitmap.size.cx) / 2,
                             area.bottom - bitmap.size.cy - std::lround(20.0f * dpiScale)};
        bitmap.present(window, position, static_cast<BYTE>(std::lround(opacity * 255.0f)));
        return true;
    }

    void update(bool enable, HWND studioWindow) {
        const std::lock_guard lock(mutex);
        if (error) std::rethrow_exception(std::exchange(error, nullptr));
        studio = studioWindow;
        if (std::exchange(enabled, enable) != enable) wake.notify_all();
    }
};

MicrophoneOverlay::MicrophoneOverlay(std::filesystem::path file) : impl_(std::make_unique<Impl>(std::move(file))) {}
MicrophoneOverlay::~MicrophoneOverlay() = default;
void MicrophoneOverlay::update(bool enabled, GLFWwindow* studioWindow) {
    impl_->update(enabled, glfwGetWin32Window(studioWindow));
}

struct TranscriptOverlay::Impl {
    static constexpr float width = 480.0f, paddingX = 20.0f, paddingY = 11.0f, lineHeight = 22.0f, fontSize = 16.0f;
    static constexpr float margin = 4.0f; // Room for the shadow around the box.
    static constexpr double finalSeconds = 1.5;
    static constexpr double noticeSeconds = 4.0;
    // Her own words appear at a pace to read along with, and stay a while after the last one.
    static constexpr double readWordSeconds = 0.25, replySeconds = 5.0;
    // The voice process refreshes a preview about once a second. Without news for this long it is gone or stuck.
    static constexpr double staleSeconds = 12.0;
    // New words appear one after another, but never lag this far behind the recognizer.
    static constexpr double wordSeconds = 0.07, revealSeconds = 0.42;
    static constexpr double fadeSeconds = 0.28; // How long each new word takes to fade in.

    std::filesystem::path textFile;
    HWND window{};
    HMONITOR monitor{};
    LayeredBitmap bitmap, mask;
    std::uint64_t lastSequence{};
    std::wstring target, painted;
    std::size_t shown = 0; // Characters of target on screen.
    std::vector<double> wordShownAt; // When each word on screen appeared. A corrected word keeps its time.
    double lastFrame{}, updatedAt{}, nextWord{}, revealBy{};
    float dpiScale = 1.0f, opacity = 0.0f;
    int lines = 1;
    double replyFor = 0; // How long her words take, or 0 when these aren't hers.
    bool active = false, final = false, notice = false, captureHidden = false, repaint = true, fading = false;

    explicit Impl(std::filesystem::path file) : textFile(std::move(file)) {
        // Text left over from a session that was cut off must not appear.
        std::ifstream input(textFile);
        input >> lastSequence;
    }

    ~Impl() {
        if (window) DestroyWindow(window);
    }

    // The end of the word that starts at or contains position.
    std::size_t wordEnd(std::size_t position) const {
        const auto start = target.find_first_not_of(L' ', position);
        if (start == std::wstring::npos) return target.size();
        return std::min(target.find(L' ', start), target.size());
    }

    void read(double now) {
        std::ifstream input(textFile, std::ios::binary);
        std::uint64_t sequence{};
        std::string kind, text;
        if (!(input >> sequence >> kind) || sequence == lastSequence) return;
        std::getline(input, text);
        // Every whole file ends its text line. Without that it is half written; read it again.
        if (!std::getline(input, text) || input.eof()) return;
        lastSequence = sequence;
        if (!text.empty() && text.back() == '\r') text.pop_back();
        const bool reply = kind == "reply";
        if (kind != "live" && kind != "final" && kind != "notice" && !reply) {
            // A final text and a message fade out by their own clocks.
            if (!final && !notice) active = false;
            return;
        }
        auto next = wide(text);
        if (next.empty()) return;
        if (!active || final || notice || kind == "notice" || reply) shown = 0, lines = 1, wordShownAt.clear();
        active = true;
        final = kind == "final";
        notice = kind == "notice" || reply;
        updatedAt = now;
        replyFor = reply ? readWordSeconds * static_cast<double>(1 + std::ranges::count(next, L' ')) : 0;
        if (next == target && shown) return;
        const bool waiting = shown < target.size();
        target = std::move(next);
        // Corrections replace the words already on screen at once, without cutting a word in half.
        if (shown) shown = shown >= target.size() ? target.size() : wordEnd(shown - 1);
        if (!waiting) revealBy = now + revealSeconds;
        if (reply) revealBy = now + replyFor;
    }

    void reveal(double now) {
        if (shown >= target.size() || now < nextWord) return;
        const double pace = replyFor > 0 ? readWordSeconds : wordSeconds;
        nextWord = now + pace;
        std::size_t words = 0;
        for (auto at = shown; at < target.size(); at = wordEnd(at)) ++words;
        const double steps = std::max(1.0, std::ceil((revealBy - now) / pace));
        for (auto count = static_cast<std::size_t>(std::ceil(static_cast<double>(words) / steps)); count && shown < target.size(); --count)
            shown = wordEnd(shown);
    }

    // Draws the last lines of text, wrapped from the start so lines never re-flow while words are added.
    void paint(const std::wstring& text, double now = 0.0) {
        // Every word fades in from the moment it appeared. Words without a time are solid.
        struct Word {
            std::size_t start, end;
            float strength;
        };
        std::vector<Word> words;
        fading = false;
        for (auto start = text.find_first_not_of(L' '); start != std::wstring::npos;) {
            const auto end = std::min(text.find(L' ', start), text.size());
            const auto index = words.size();
            const double age = index < wordShownAt.size() ? (now - wordShownAt[index]) / fadeSeconds : 1.0;
            fading |= age < 1.0;
            words.push_back({start, end, smoothstep(0.0f, 1.0f, static_cast<float>(age))});
            start = text.find_first_not_of(L' ', end);
        }
        const int inner = std::lround((width - 2 * paddingX) * dpiScale);
        const int line = std::lround(lineHeight * dpiScale);
        mask.resize(inner, line * maxLines);
        std::fill_n(static_cast<std::uint8_t*>(mask.pixels), static_cast<std::size_t>(inner) * line * maxLines * 4, std::uint8_t{0});
#ifdef __APPLE__
        const mac::OverlayFont font(ThoughtBubbleSettings::interTypeface, fontSize * dpiScale, true);
#else
        const auto font = CreateFontW(-std::lround(fontSize * dpiScale), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                      DEFAULT_PITCH, thoughtTypeface(ThoughtBubbleSettings::interTypeface));
        const auto previousFont = font ? SelectObject(mask.dc, font) : nullptr;
#endif
        std::vector<std::wstring_view> wrapped;
        for (std::wstring_view rest = text; !rest.empty();) {
#ifdef __APPLE__
            const auto fit = static_cast<int>(font.fit(rest.substr(0, 400), inner));
#else
            int fit = 0;
            SIZE extent{};
            const int candidate = static_cast<int>(std::min<std::size_t>(rest.size(), 400));
            GetTextExtentExPointW(mask.dc, rest.data(), candidate, inner, &fit, nullptr, &extent);
#endif
            auto end = static_cast<std::size_t>(std::max(fit, 1));
            if (end < rest.size() && rest[end] != L' ') {
                if (const auto space = rest.rfind(L' ', end); space != std::wstring_view::npos && space > 0) end = space;
            }
            wrapped.push_back(rest.substr(0, end));
            rest.remove_prefix(std::min(rest.find_first_not_of(L' ', end), rest.size()));
        }
        if (wrapped.size() > maxLines) wrapped.erase(wrapped.begin(), wrapped.end() - maxLines);
        // The box grows with the text but does not shrink when a correction is shorter.
        lines = std::max(lines, static_cast<int>(wrapped.size()));
#ifdef _WIN32
        SetBkMode(mask.dc, TRANSPARENT);
#endif
        // Left-aligned, so the words already on screen stay where they are when one is added.
        auto word = words.begin();
        for (std::size_t i = 0; i < wrapped.size(); ++i) {
            const auto lineStart = static_cast<std::size_t>(wrapped[i].data() - text.data());
            const auto lineEnd = lineStart + wrapped[i].size();
            while (word != words.end() && word->end <= lineStart) ++word;
            for (; word != words.end() && word->start < lineEnd; ++word) {
                // A word wider than the box continues on the next line.
                const auto start = std::max(word->start, lineStart), end = std::min(word->end, lineEnd);
#ifdef __APPLE__
                const auto before = font.width(wrapped[i].substr(0, start - lineStart));
                font.draw(mask, std::wstring_view(text).substr(start, end - start),
                          {before, static_cast<LONG>(i) * line, inner, static_cast<LONG>(i + 1) * line}, false,
                          static_cast<BYTE>(std::lround(255.0f * word->strength)));
#else
                SIZE before{};
                GetTextExtentPoint32W(mask.dc, wrapped[i].data(), static_cast<int>(start - lineStart), &before);
                const auto shade = static_cast<BYTE>(std::lround(255.0f * word->strength));
                SetTextColor(mask.dc, RGB(shade, shade, shade));
                RECT area{before.cx, static_cast<LONG>(i) * line, inner, static_cast<LONG>(i + 1) * line};
                DrawTextW(mask.dc, text.data() + start, static_cast<int>(end - start), &area,
                          DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_LEFT | DT_NOCLIP);
#endif
                if (word->end > lineEnd) break;
            }
        }
#ifdef _WIN32
        GdiFlush();
        if (previousFont) SelectObject(mask.dc, previousFont);
        if (font) DeleteObject(font);
#endif

        const float height = lines * lineHeight + 2 * paddingY;
        bitmap.resize(std::lround((width + 2 * margin) * dpiScale), std::lround((height + 2 * margin) * dpiScale));
        auto* pixels = static_cast<OverlayPixel*>(bitmap.pixels);
        const auto* glyphs = static_cast<const OverlayPixel*>(mask.pixels);
        const float radius = 16.0f;
        const int left = static_cast<int>(bitmap.size.cx - inner) / 2;
        const int top = std::lround((margin + paddingY) * dpiScale);
        for (LONG y = 0; y < bitmap.size.cy; ++y) {
            const float dy = (static_cast<float>(y) + 0.5f - bitmap.size.cy * 0.5f) / dpiScale;
            const int maskRow = static_cast<int>(mask.size.cy) - 1 - (static_cast<int>(bitmap.size.cy - 1 - y) - top);
            for (LONG x = 0; x < bitmap.size.cx; ++x) {
                auto& pixel = pixels[y * bitmap.size.cx + x];
                pixel = {};
                const float dx = (static_cast<float>(x) + 0.5f - bitmap.size.cx * 0.5f) / dpiScale;
                const float qx = std::abs(dx) - width * 0.5f + radius, qy = std::abs(dy) - height * 0.5f + radius;
                const float distance = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) +
                                       std::min(std::max(qx, qy), 0.0f) - radius;
                paintGraphiteShell(pixel, distance, dy * 42.0f / height, dpiScale);
                const int maskColumn = static_cast<int>(x) - left;
                if (maskRow < 0 || maskRow >= mask.size.cy || maskColumn < 0 || maskColumn >= inner) continue;
                if (const auto glyph = glyphs[maskRow * inner + maskColumn].g)
                    composite(pixel, 240, 240, 240, glyph / 255.0f);
            }
        }
    }

    // Gives the words that just appeared their start time.
    void timeWords(double now) {
        std::size_t count = 0;
        for (std::size_t at = 0; at < shown; at = wordEnd(at)) ++count;
        wordShownAt.resize(count, now);
    }

    bool advance(double now, bool enabled, bool onDesktop) {
        read(now); // Also while turned off, so old words do not appear when it is turned on.
        const double seconds = replyFor > 0 ? replyFor + replySeconds : notice ? noticeSeconds : final ? finalSeconds : staleSeconds;
        if ((replyFor > 0 ? !onDesktop : !enabled && !notice) || (active && now - updatedAt > seconds)) active = false;
        return active;
    }

    void update(double now, bool enabled, bool onDesktop, bool aboveMeter, GLFWwindow* studio) {
        const double elapsed = now - lastFrame;
        if (elapsed < 1.0 / 60.0) return;
        lastFrame = now;
        advance(now, enabled, onDesktop);
        if (active && opacity == 0.0f) {
            auto foreground = GetForegroundWindow();
            if (!foreground) foreground = glfwGetWin32Window(studio);
            monitor = MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST);
            dpiScale = std::clamp(static_cast<float>(GetDpiForWindow(foreground)) / 96.0f, 1.0f, 3.0f);
            repaint = true;
        }
        opacity = std::clamp(opacity + static_cast<float>(std::min(elapsed, 0.05)) * (active ? 7.0f : -3.6f), 0.0f, 1.0f);
        if (opacity == 0.0f) {
            if (window && IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
            return;
        }
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) {
            monitor = MonitorFromWindow(glfwGetWin32Window(studio), MONITOR_DEFAULTTOPRIMARY);
            if (!GetMonitorInfoW(monitor, &info)) return;
        }
        if (!window) {
#ifdef __APPLE__
            window = createOverlay("compAInion Transcript");
#else
            window = CreateWindowExW(overlayStyles, L"STATIC", L"compAInion Transcript", WS_POPUP,
                                     0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
#endif
            if (!window) fail("Could not create the transcript overlay");
            setCaptureHidden(captureHidden);
        }
        reveal(now);
        timeWords(now);
        if (auto text = target.substr(0, shown); repaint || fading || text != painted) {
            paint(text, now);
            painted = std::move(text);
            repaint = false;
        }
        const auto& area = info.rcWork;
        // The microphone overlay is 42 high and sits 20 above the edge.
        const POINT position{area.left + (area.right - area.left - bitmap.size.cx) / 2,
                             area.bottom - bitmap.size.cy - std::lround((aboveMeter ? 66.0f : 20.0f) * dpiScale)};
        bitmap.present(window, position, static_cast<BYTE>(std::lround(opacity * 255.0f)));
    }

    void setCaptureHidden(bool hidden) {
        captureHidden = hidden;
#ifdef _WIN32 // See mac/overlay_window.hpp.
        if (window) SetWindowDisplayAffinity(window, hidden ? excludeFromCapture : WDA_NONE);
#endif
    }
};

TranscriptOverlay::TranscriptOverlay(std::filesystem::path file) : impl_(std::make_unique<Impl>(std::move(file))) {}
TranscriptOverlay::~TranscriptOverlay() = default;
void TranscriptOverlay::update(double now, bool enabled, bool onDesktop, bool aboveMeter, GLFWwindow* studioWindow) {
    impl_->update(now, enabled, onDesktop, aboveMeter, studioWindow);
}
bool TranscriptOverlay::advance(double now, bool enabled, bool onDesktop) { return impl_->advance(now, enabled, onDesktop); }
bool TranscriptOverlay::showing() const { return impl_->opacity > 0.0f; }
void TranscriptOverlay::setCaptureHidden(bool hidden) { impl_->setCaptureHidden(hidden); }
TranscriptOverlay::Picture TranscriptOverlay::draw(std::string_view text, float scale) {
    Impl overlay{std::filesystem::path{}};
    overlay.dpiScale = scale;
    overlay.paint(wide(text));
    const auto& bitmap = overlay.bitmap;
    const auto* bytes = static_cast<const std::uint8_t*>(bitmap.pixels);
    return {static_cast<int>(bitmap.size.cx), static_cast<int>(bitmap.size.cy), overlay.lines,
            {bytes, bytes + static_cast<std::size_t>(bitmap.size.cx) * bitmap.size.cy * 4}};
}

struct QuestionOverlay::Impl {
    static constexpr float width = 400.0f, height = 102.0f, margin = 4.0f, padding = 18.0f;
    static constexpr float buttonWidth = 76.0f, buttonHeight = 30.0f, buttonGap = 8.0f, fontSize = 15.0f;
    static constexpr double waitSeconds = 15.0;
    // A click meant for the app underneath must not answer a question that just appeared.
    static constexpr double settleSeconds = 0.5;
#ifdef _WIN32
    static constexpr wchar_t windowClass[] = L"compAInionQuestion";
#endif

    HWND window{};
    HMONITOR monitor{};
    LayeredBitmap bitmap, mask;
    std::wstring question;
    double lastFrame{}, shownFor{};
    float dpiScale = 1.0f, opacity = 0.0f;
    int hovered = -1, pressed = -1; // 0 = No, 1 = Yes.
    bool captureHidden = false, repaint = true;
    Answer answer = Answer::None;

    ~Impl() {
        if (window) DestroyWindow(window);
    }

    // In pixels from the top left of the window.
    RECT button(int index) const {
        const float right = margin + width - padding - (index == 1 ? 0.0f : buttonWidth + buttonGap);
        const float bottom = margin + height - padding + 4.0f;
        return {std::lround((right - buttonWidth) * dpiScale), std::lround((bottom - buttonHeight) * dpiScale),
                std::lround(right * dpiScale), std::lround(bottom * dpiScale)};
    }

#ifdef __APPLE__
    int buttonAt(POINT point) const {
#else
    int buttonAt(LPARAM position) const {
        const POINT point{static_cast<short>(LOWORD(position)), static_cast<short>(HIWORD(position))};
#endif
        for (int index = 0; index < 2; ++index) {
            const auto area = button(index);
            if (PtInRect(&area, point)) return index;
        }
        return -1;
    }

#ifdef __APPLE__
    // As in message below. Returns whether it chose the cursor.
    bool mouse(const mac::OverlayMouse& event) {
        using Kind = mac::OverlayMouse::Kind;
        const int at = event.kind == Kind::Leave ? -1 : buttonAt({static_cast<LONG>(event.x), static_cast<LONG>(event.y)});
        switch (event.kind) {
        case Kind::Move:
        case Kind::Leave:
            if (event.kind == Kind::Leave) pressed = -1;
            if (std::exchange(hovered, at) != at) repaint = true;
            break;
        case Kind::LeftDown:
        case Kind::LeftDouble:
            pressed = shownFor >= settleSeconds ? at : -1;
            break;
        case Kind::LeftUp:
            if (const int index = std::exchange(pressed, -1); index >= 0 && index == at)
                answer = index == 1 ? Answer::Yes : Answer::No;
            break;
        case Kind::Cursor:
            window.overlay->setCursor(at >= 0 ? mac::OverlayCursor::Hand : mac::OverlayCursor::Arrow);
            return true;
        default: break;
        }
        return false;
    }
#else
    static LRESULT CALLBACK message(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!self) return DefWindowProcW(window, message, wparam, lparam);
        const auto hover = [&](int index) {
            if (std::exchange(self->hovered, index) != index) self->repaint = true;
        };
        switch (message) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            TrackMouseEvent(&track);
            hover(self->buttonAt(lparam));
            SetCursor(LoadCursorW(nullptr, self->hovered >= 0 ? IDC_HAND : IDC_ARROW));
            return 0;
        }
        case WM_MOUSELEAVE:
            self->pressed = -1;
            hover(-1);
            return 0;
        case WM_LBUTTONDOWN:
            self->pressed = self->shownFor >= settleSeconds ? self->buttonAt(lparam) : -1;
            return 0;
        case WM_LBUTTONUP:
            if (const int index = std::exchange(self->pressed, -1); index >= 0 && index == self->buttonAt(lparam))
                self->answer = index == 1 ? Answer::Yes : Answer::No;
            return 0;
        default: return DefWindowProcW(window, message, wparam, lparam);
        }
    }
#endif

    void paint() {
        const SIZE size{std::lround((width + 2 * margin) * dpiScale), std::lround((height + 2 * margin) * dpiScale)};
        bitmap.resize(size.cx, size.cy);
        mask.resize(size.cx, size.cy);
        std::fill_n(static_cast<std::uint8_t*>(mask.pixels), static_cast<std::size_t>(size.cx) * size.cy * 4, std::uint8_t{0});
#ifdef __APPLE__
        const mac::OverlayFont font(ThoughtBubbleSettings::interTypeface, fontSize * dpiScale, true);
#else
        const auto font = CreateFontW(-std::lround(fontSize * dpiScale), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                      DEFAULT_PITCH, thoughtTypeface(ThoughtBubbleSettings::interTypeface));
        const auto previousFont = font ? SelectObject(mask.dc, font) : nullptr;
#endif
#ifdef _WIN32
        SetBkMode(mask.dc, TRANSPARENT);
        SetTextColor(mask.dc, RGB(255, 255, 255));
#endif
        const std::array buttons{button(0), button(1)};
        RECT area{std::lround((margin + padding) * dpiScale), std::lround((margin + 13.0f) * dpiScale),
                  std::lround((margin + width - padding) * dpiScale), buttons[0].top - std::lround(5.0f * dpiScale)};
#ifdef __APPLE__
        font.drawWrapped(mask, question, area);
        font.draw(mask, L"No", buttons[0], true);
        font.draw(mask, L"Yes", buttons[1], true);
#else
        DrawTextW(mask.dc, question.data(), static_cast<int>(question.size()), &area,
                  DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL | DT_END_ELLIPSIS);
        constexpr std::array labels{L"No", L"Yes"};
        for (std::size_t index = 0; index < labels.size(); ++index) {
            auto label = buttons[index];
            DrawTextW(mask.dc, labels[index], -1, &label, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        }
        GdiFlush();
        if (previousFont) SelectObject(mask.dc, previousFont);
        if (font) DeleteObject(font);
#endif

        const auto box = [&](float x, float y, float halfWidth, float halfHeight, float radius) {
            const float qx = std::abs(x) - halfWidth + radius, qy = std::abs(y) - halfHeight + radius;
            return std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - radius;
        };
        auto* pixels = static_cast<OverlayPixel*>(bitmap.pixels);
        const auto* glyphs = static_cast<const OverlayPixel*>(mask.pixels);
        for (LONG row = 0; row < size.cy; ++row) {
            const LONG y = size.cy - 1 - row; // The rows are stored bottom first.
            for (LONG x = 0; x < size.cx; ++x) {
                const auto at = row * size.cx + x;
                auto& pixel = pixels[at];
                pixel = {};
                const float dx = (static_cast<float>(x) + 0.5f - size.cx * 0.5f) / dpiScale;
                const float dy = (static_cast<float>(row) + 0.5f - size.cy * 0.5f) / dpiScale;
                paintGraphiteShell(pixel, box(dx, dy, width * 0.5f, height * 0.5f, 16.0f), dy * 42.0f / height, dpiScale);
                float ink = 240.0f;
                for (int index = 0; index < 2; ++index) {
                    const auto& edge = buttons[static_cast<std::size_t>(index)];
                    const float distance = box((x + 0.5f - (edge.left + edge.right) * 0.5f) / dpiScale,
                                               (y + 0.5f - (edge.top + edge.bottom) * 0.5f) / dpiScale,
                                               buttonWidth * 0.5f, buttonHeight * 0.5f, 8.0f);
                    if (distance > 1.0f) continue;
                    const bool lit = hovered == index;
                    const float shade = index == 1 ? (lit ? 255.0f : 228.0f) : (lit ? 74.0f : 52.0f);
                    composite(pixel, shade, shade, shade, coverage(distance, dpiScale));
                    if (index == 1) ink = 18.0f;
                }
                if (const auto glyph = glyphs[at].g) composite(pixel, ink, ink, ink, glyph / 255.0f);
            }
        }
    }

    Answer update(double now, std::string_view text, bool hold, bool aboveMeter, GLFWwindow* studio) {
        const double elapsed = std::min(now - lastFrame, 0.05);
        if (elapsed < 1.0 / 60.0) return Answer::None;
        lastFrame = now;
        if (auto next = wide(text); !next.empty() && next != question) {
            question = std::move(next);
            shownFor = 0.0;
            answer = Answer::None;
            repaint = true;
        }
        const bool visible = !text.empty() && !hold;
        if (visible && opacity == 0.0f) {
            auto foreground = GetForegroundWindow();
            if (!foreground) foreground = glfwGetWin32Window(studio);
            monitor = MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST);
            dpiScale = std::clamp(static_cast<float>(GetDpiForWindow(foreground)) / 96.0f, 1.0f, 3.0f);
            repaint = true;
        }
        opacity = std::clamp(opacity + static_cast<float>(elapsed) * (visible ? 7.0f : -7.0f), 0.0f, 1.0f);
        if (opacity == 0.0f) {
            if (window && IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
            hovered = pressed = -1;
            if (text.empty()) question.clear(); // The same question later starts over.
            return Answer::None;
        }
        if (!window) {
#ifdef __APPLE__
            window = createOverlay("compAInion Question", [this](const mac::OverlayMouse& event) { return mouse(event); });
#else
            WNDCLASSW description{};
            description.lpfnWndProc = message;
            description.hInstance = GetModuleHandleW(nullptr);
            description.lpszClassName = windowClass;
            if (!RegisterClassW(&description) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
                fail("Could not register the question window");
            window = CreateWindowExW(overlayStyles & ~WS_EX_TRANSPARENT, windowClass, L"compAInion Question", WS_POPUP,
                                     0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), this);
            if (!window) fail("Could not create the question window");
#endif
            setCaptureHidden(captureHidden);
        }
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) {
            monitor = MonitorFromWindow(glfwGetWin32Window(studio), MONITOR_DEFAULTTOPRIMARY);
            if (!GetMonitorInfoW(monitor, &info)) return Answer::None;
        }
        if (std::exchange(repaint, false)) paint();
        const auto& area = info.rcWork;
        const POINT position{area.left + (area.right - area.left - bitmap.size.cx) / 2,
                             area.bottom - bitmap.size.cy - std::lround((aboveMeter ? 66.0f : 20.0f) * dpiScale)};
        bitmap.present(window, position, static_cast<BYTE>(std::lround(opacity * 255.0f)));
        if (!visible) {
            answer = Answer::None;
            return Answer::None;
        }
        if (hovered < 0) shownFor += elapsed;
        if (answer == Answer::None && shownFor >= waitSeconds) return Answer::Ignored;
        return std::exchange(answer, Answer::None);
    }

    void setCaptureHidden(bool hidden) {
        captureHidden = hidden;
#ifdef _WIN32 // See mac/overlay_window.hpp.
        if (window) SetWindowDisplayAffinity(window, hidden ? excludeFromCapture : WDA_NONE);
#endif
    }
};

QuestionOverlay::QuestionOverlay() : impl_(std::make_unique<Impl>()) {}
QuestionOverlay::~QuestionOverlay() = default;
QuestionOverlay::Answer QuestionOverlay::update(double now, std::string_view question, bool hold, bool aboveMeter,
                                                GLFWwindow* studioWindow) {
    return impl_->update(now, question, hold, aboveMeter, studioWindow);
}
void QuestionOverlay::setCaptureHidden(bool hidden) { impl_->setCaptureHidden(hidden); }
TranscriptOverlay::Picture QuestionOverlay::draw(std::string_view question, float scale) {
    Impl overlay;
    overlay.dpiScale = scale;
    overlay.question = wide(question);
    overlay.paint();
    const auto& bitmap = overlay.bitmap;
    const auto* bytes = static_cast<const std::uint8_t*>(bitmap.pixels);
    return {static_cast<int>(bitmap.size.cx), static_cast<int>(bitmap.size.cy), 1,
            {bytes, bytes + static_cast<std::size_t>(bitmap.size.cx) * bitmap.size.cy * 4}};
}

} // namespace waifu
