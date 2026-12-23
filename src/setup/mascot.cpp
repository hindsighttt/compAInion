#include "mascot.hpp"

#include "ui/kit.hpp"

#include <algorithm>
#include <cmath>
#include <random>

namespace setup {
namespace {

struct Point { float x, y; };
Point operator-(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
float dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }

float toSegment(Point p, Point a, Point b) {
    const Point pa = p - a, ba = b - a;
    const float length = dot(ba, ba), t = length > 0 ? std::clamp(dot(pa, ba) / length, 0.0f, 1.0f) : 0;
    const Point d{pa.x - ba.x * t, pa.y - ba.y * t};
    return std::sqrt(dot(d, d));
}

// How gap a point is outside the bubble, on the logo's own 24 by 24 grid: a circle and its tail.
float bubble(Point p) {
    static constexpr std::array<Point, 4> tail{{{12, 12}, {3.2f, 17.5f}, {2, 22.5f}, {7.3f, 21.4f}}};
    const float circle = std::hypot(p.x - 12, p.y - 12) - 10.5f;
    if (p.x > 12 || p.y < 12) return circle;
    float distance = 1e9f;
    bool inside = true;
    for (std::size_t i = 0; i < tail.size(); ++i) {
        const Point a = tail[i], b = tail[(i + 1) % tail.size()];
        distance = std::min(distance, toSegment(p, a, b));
        inside = inside && (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x) <= 0;
    }
    return std::min(circle, inside ? -distance : distance);
}

} // namespace

// Start, bend and end of one eye around its middle, then its thickness. The right eye is mirrored.
Mascot::Eye Mascot::shape(Mood mood) {
    switch (mood) {
    case Mood::Happy: return {-2, 0.8f, 0, -2, 2, 0.8f, 1.5f};
    case Mood::Shut: return {-1.9f, -0.4f, 0, 1.9f, 1.9f, -0.4f, 1.4f};
    case Mood::Sad: return {-1.5f, 0.9f, 0, 0.1f, 1.5f, -0.8f, 1.8f};
    default: return {0, -1.75f, 0, 0, 0, 1.75f, 2.5f};
    }
}

void Mascot::update(const Pose& pose, float pointerX, float pointerY, bool still) {
    const float dt = ui::dt();
    const double now = ui::now();
    still_ = still;
    if (!started_) {
        started_ = true;
        fill_ = pose.fill;
        mood_ = pose.mood;
        eye_ = shape(pose.mood);
        blink_ = now + 2.2;
    }
    const auto ease = [&](float rate) { return still ? 1.0f : 1 - std::exp(-rate * dt); };
    size_ = ui::spring(ui::id(0u, "mascot size"), pose.size, 260, 30);
    top_ = ui::spring(ui::id(0u, "mascot top"), pose.top, 260, 30);
    if (pose.mood != mood_) { // A little hop whenever her mood changes.
        mood_ = pose.mood;
        speed_ += mood_ == Mood::Happy ? 4.2f : 1.8f;
    }
    for (int i = 0; i < 4; ++i) {
        speed_ += (-squash_ * 190 - speed_ * 11) * dt / 4;
        squash_ += speed_ * dt / 4;
    }
    const float dx = pointerX - windowWidth * 0.5f, dy = pointerY - (top_ + size_ * 0.5f), gap = std::max(std::hypot(dx, dy), 1.0f);
    const float reach = std::min(1.0f, gap / 180);
    x_ += ((pose.away ? 0 : dx / gap * reach) * 2.1f - x_) * ease(9);
    y_ += ((pose.away ? 0.6f : dy / gap * reach) * 1.7f - y_) * ease(9);
    fill_ += (pose.fill - fill_) * ease(7);
    static std::minstd_rand random{std::random_device{}()};
    if (now > blink_ + 0.17) blink_ = now + std::uniform_real_distribution(2.2, 5.4)(random);
    lid_ = !still && mood_ == Mood::Open && now > blink_ ? static_cast<float>(std::abs(std::cos((now - blink_) / 0.17 * 3.14159265))) : 1;
    const Eye wanted = shape(mood_);
    for (std::size_t i = 0; i < eye_.size(); ++i) eye_[i] += (wanted[i] - eye_[i]) * ease(16);
    time_ = still ? 0 : static_cast<float>(std::fmod(now, 1000.0));
}

void Mascot::paint(const Picture& picture) const {
    const float unit = size_ / 24, left = (windowWidth - size_) * 0.5f, pixel = 1 / (unit * picture.scale);
    const float s = still_ ? 0 : std::clamp(squash_, -0.16f, 0.16f);
    // Stands on the ground: squashing and hopping keep the lower edge in place.
    const float wide = 1 - s * 0.7f, tall = 1 + s, ground = 22.5f + std::sin(time_ * 2.1f) * 0.22f - std::max(0.0f, s) * 14;
    const float level = 23.4f - fill_ * 23, swell = 0.55f * std::clamp(std::min(fill_ * 12, (1 - fill_) * 12), 0.0f, 1.0f);

    // Each eye as a short line of points along its curve.
    constexpr int parts = 10;
    std::array<std::array<Point, parts + 1>, 2> eyes{};
    for (int i = 0; i < 2; ++i) {
        const float side = i ? -1.0f : 1.0f, cx = (i ? 15.15f : 8.85f) + x_, cy = 11.6f + y_;
        const auto at = [&](std::size_t n) { return Point{cx + eye_[n] * side, cy + eye_[n + 1] * lid_}; };
        const Point a = at(0), b = at(2), c = at(4);
        for (int k = 0; k <= parts; ++k) {
            const float t = static_cast<float>(k) / parts, u = 1 - t;
            eyes[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)] = {u * u * a.x + 2 * u * t * b.x + t * t * c.x, u * u * a.y + 2 * u * t * b.y + t * t * c.y};
        }
    }
    const ui::Color empty = ui::rgb(0x3a2430), full = ui::theme.a;
    const auto blend = [](float& to, float from, float amount) { to += (from - to) * amount; };
    const int x0 = std::max(0, static_cast<int>((left - 2 * unit) * picture.scale)), x1 = std::min(picture.width, static_cast<int>((left + size_ + 2 * unit) * picture.scale) + 1);
    const int y0 = std::max(0, static_cast<int>((top_ - 4 * unit) * picture.scale)), y1 = std::min(picture.height, static_cast<int>((top_ + size_ + unit) * picture.scale) + 1);
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const Point p{((static_cast<float>(x) + 0.5f) / picture.scale - left) / unit, ((static_cast<float>(y) + 0.5f) / picture.scale - top_) / unit};
            const Point q{(p.x - 12) / wide + 12, (p.y - ground) / tall + 22.5f};
            const float inside = std::clamp(0.5f - bubble(q) / pixel, 0.0f, 1.0f);
            if (inside <= 0) continue;
            const float wave = level + std::sin(q.x * 0.62f + time_ * 5.2f) * swell;
            const float filled = std::clamp(0.5f + (q.y - wave) / pixel, 0.0f, 1.0f);
            float r = empty.r, g = empty.g, b = empty.b;
            blend(r, full.r, filled);
            blend(g, full.g, filled);
            blend(b, full.b, filled);
            const Point middle{q.x - 12 - x_, q.y - 11.6f - y_};
            if (std::abs(middle.x) < 7 && std::abs(middle.y) < 4) {
                const auto& eye = eyes[middle.x > 0 ? 1 : 0];
                float distance = 1e9f;
                for (int k = 0; k < parts; ++k) distance = std::min(distance, toSegment(q, eye[static_cast<std::size_t>(k)], eye[static_cast<std::size_t>(k) + 1]));
                const float white = std::clamp(0.5f - (distance - eye_[6] * 0.5f) / pixel, 0.0f, 1.0f);
                blend(r, 1, white);
                blend(g, 1, white);
                blend(b, 1, white);
            }
            unsigned& to = picture.pixels[y * picture.width + x];
            const auto mix = [&](int shift, float value) {
                const float before = static_cast<float>((to >> shift) & 255);
                return static_cast<unsigned>(before + (value * 255 - before) * inside + 0.5f) << shift;
            };
            to = mix(16, r) | mix(8, g) | mix(0, b) | mix(24, 1);
        }
}

} // namespace setup
