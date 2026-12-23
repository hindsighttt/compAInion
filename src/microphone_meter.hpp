#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace waifu {

// The wave in the microphone overlay. Loudness is shown relative to how loud this microphone usually is, so a
// quiet one fills the meter too, and it moves by elapsed time rather than by frame.
class MicrophoneMeter {
public:
    static constexpr int columns = 32;

    // A new recording. What was learned about the microphone is kept.
    void clear() {
        history_.fill(0.0f);
        target_ = smoothed_ = phase_ = 0.0f;
    }

    // The loudness (RMS) of the newest block of sound, about 32 ms long.
    void add(float rms) {
        rms = std::max(rms, 0.0f);
        if (rms > 0.00001f) { // Digital silence says nothing about the room.
            // Falls to the quietest moments quickly and rises slowly, so it settles on the noise between words.
            if (noise_ < 0.0f) noise_ = std::min(rms, 0.002f);
            else noise_ += (rms - noise_) * (rms < noise_ ? 0.3f : 0.006f);
            if (rms > loud_) loud_ += (rms - loud_) * 0.35f;
            else if (rms > noise_ * 3.0f) loud_ += (rms - loud_) * 0.05f; // Only speech lowers it, not pauses.
        }
        const float noise = std::max(noise_, 0.0f);
        const float quiet = noise * 1.5f;
        // The lower limits keep room noise from being shown as speech.
        const float full = std::max({loud_, noise * 6.0f, 0.004f});
        target_ = std::sqrt(std::clamp((rms - quiet) / (full - quiet), 0.0f, 1.0f));
    }

    void silence() { target_ = 0.0f; }

    void advance(float seconds) {
        // After a stall the wave carries on from where it was instead of leaping.
        for (seconds = std::clamp(seconds, 0.0f, 0.1f); seconds > 0.0f;) {
            const float step = std::min(seconds, (1.0f - phase_) / columnsPerSecond);
            smoothed_ += (target_ - smoothed_) * (1.0f - std::exp(-step / 0.038f));
            phase_ += step * columnsPerSecond;
            seconds -= step;
            if (phase_ > 0.9999f) {
                phase_ = 0.0f;
                std::move(history_.begin() + 1, history_.end(), history_.begin());
                history_.back() = smoothed_;
            }
        }
    }

    // The dots stay in place and the wave slides through them. A cubic B-spline keeps a peak the same height
    // while it passes between two columns.
    [[nodiscard]] float level(int column) const {
        const float t = phase_, u = 1.0f - t;
        const auto* h = history_.data() + column;
        return (h[0] * u * u * u + h[1] * (3.0f * t * t * t - 6.0f * t * t + 4.0f) +
                h[2] * (3.0f * u * u * u - 6.0f * u * u + 4.0f) + h[3] * t * t * t) / 6.0f;
    }

private:
    static constexpr float columnsPerSecond = 30.0f;

    std::array<float, static_cast<std::size_t>(columns) + 3> history_{};
    float target_{}, smoothed_{}, phase_{};
    float noise_ = -1.0f;
    float loud_ = 0.01f;
};

} // namespace waifu
