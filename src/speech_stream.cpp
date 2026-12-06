#include "speech_stream.hpp"

#define NOMINMAX
#include <windows.h>
#include <miniaudio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace waifu {
namespace {
constexpr int silence = 14;
constexpr int endOfTurn = -1;
// Sent by play_lipsync.mjs after it stops a reply the user talked over.
constexpr int interruptAck = -2;
// Emotion cues: viseme field -100 - emotion. They take no playback time and switch at that point in the audio.
constexpr int emotionBase = -100;
constexpr int emotionCount = 7;
constexpr float interruptFadeSeconds = 0.07f;
constexpr auto discardTimeout = std::chrono::seconds(2);
constexpr unsigned blockFrames = 256;
constexpr unsigned capacity = 24;

struct Block {
    std::int16_t viseme;
    std::array<std::int16_t, blockFrames> pcm;
};
static_assert(sizeof(Block) == 514);
} // namespace

struct SpeechStream::Impl {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    ma_device device{};
    bool deviceOpen = false;
    unsigned sampleRate = 16000;
    // Bumped by every audio callback. If it stops moving while audio is queued, the device died
    // (sleep, lock screen, headset or driver reset) and is reopened.
    std::atomic<unsigned> heartbeat{0};
    unsigned seenHeartbeat = 0;
    std::chrono::steady_clock::time_point heartbeatChangedAt = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point lastReopen{};
    std::array<Block, capacity> queue{};
    std::atomic<unsigned> read{0}, written{0};
    std::atomic<unsigned> drainAt{0}, completedTurns{0};
    std::atomic<bool> playbackStarted{false};
    std::atomic<bool> playing{false};
    unsigned reportedTurns = 0;
    std::atomic<int> currentViseme{silence};
    std::atomic<int> currentEmotion{0};
    std::atomic<float> volume{1.0f};
    float gain = 1.0f;
    float gainStep = 0.0f;
    std::atomic<bool> ended{false};
    // Interruption: the audio thread fades out, then drops everything queued.
    std::atomic<bool> fading{false};
    float fadeStep = 0.0f;
    // Until Node acknowledges, audio still arriving through the pipe belongs to the stopped reply.
    bool discarding = false;
    std::chrono::steady_clock::time_point discardSince{};
    Block incoming{};
    unsigned offset = 0;
    DWORD partialBytes = 0;
    bool buffering = true;
    unsigned queueLimit = 8;
    unsigned prebuffer = 2;

    static void render(ma_device* device, void* output, const void*, ma_uint32 frames) {
        auto& self = *static_cast<Impl*>(device->pUserData);
        self.heartbeat.fetch_add(1, std::memory_order_relaxed);
        auto* pcm = static_cast<std::int16_t*>(output);
        const auto gainTarget = self.volume.load(std::memory_order_relaxed);
        auto next = self.read.load(std::memory_order_relaxed);
        const auto end = self.written.load(std::memory_order_acquire);
        if (self.fading.load(std::memory_order_acquire)) {
            // Keep the voice moving while it fades so the cut sounds like stopping, not a click.
            while (frames && self.gain > 0.0f && next != end && !self.buffering) {
                const auto& block = self.queue[next % capacity];
                const auto count = std::min(frames, blockFrames - self.offset);
                unsigned i = 0;
                for (; i < count && self.gain > 0.0f; ++i) {
                    self.gain = std::max(0.0f, self.gain - self.fadeStep);
                    pcm[i] = static_cast<std::int16_t>(block.viseme == endOfTurn ? 0 : block.pcm[self.offset + i] * self.gain);
                }
                frames -= i;
                pcm += i;
                self.offset += i;
                if (self.offset == blockFrames) {
                    self.offset = 0;
                    ++next;
                }
            }
            if (frames || self.gain <= 0.0f || next == end || self.buffering) {
                self.offset = 0;
                self.read.store(end, std::memory_order_release);
                self.playing.store(false, std::memory_order_relaxed);
                self.buffering = true;
                self.currentViseme.store(silence, std::memory_order_relaxed);
                self.currentEmotion.store(0, std::memory_order_relaxed);
                self.fading.store(false, std::memory_order_release);
                self.gain = gainTarget;
                std::fill_n(pcm, frames, 0);
                return;
            }
            self.read.store(next, std::memory_order_release);
            return;
        }
        const auto drainDistance = self.drainAt.load(std::memory_order_acquire) - next;
        if (end - next >= self.prebuffer || (drainDistance && drainDistance <= end - next) ||
            self.ended.load(std::memory_order_acquire)) self.buffering = false;
        while (frames && !self.buffering && next != end) {
            const auto& block = self.queue[next % capacity];
            if (block.viseme <= emotionBase) {
                self.currentEmotion.store(emotionBase - block.viseme, std::memory_order_relaxed);
                self.read.store(++next, std::memory_order_release);
                continue;
            }
            const auto count = std::min(frames, blockFrames - self.offset);
            const bool marker = block.viseme == endOfTurn;
            if (!marker && !self.playing.load(std::memory_order_relaxed))
                self.playbackStarted.store(true, std::memory_order_release);
            self.playing.store(!marker, std::memory_order_relaxed);
            self.currentViseme.store(marker ? silence : block.viseme, std::memory_order_relaxed);
            for (unsigned i = 0; i < count; ++i) {
                self.gain += std::clamp(gainTarget - self.gain, -self.gainStep, self.gainStep);
                pcm[i] = static_cast<std::int16_t>(block.pcm[self.offset + i] * self.gain);
            }
            frames -= count;
            pcm += count;
            self.offset += count;
            if (self.offset == blockFrames) {
                self.offset = 0;
                if (marker) self.completedTurns.fetch_add(1, std::memory_order_release);
                self.read.store(++next, std::memory_order_release);
            }
        }
        if (frames) {
            // If already silent, the next reply can start at the current volume.
            self.gain = gainTarget;
            std::fill_n(pcm, frames, 0);
            self.buffering = true;
            self.playing.store(false, std::memory_order_relaxed);
            self.currentViseme.store(silence, std::memory_order_relaxed);
        }
    }

    // Opens the default output device again. Queued audio and fade state live outside the device, so
    // playback simply resumes. Returns false when Windows has no usable output yet.
    bool open() {
        auto config = ma_device_config_init(ma_device_type_playback);
        config.playback.format = ma_format_s16;
        config.playback.channels = 1;
        config.sampleRate = sampleRate;
        config.periodSizeInMilliseconds = 16;
        config.periods = 2;
        config.performanceProfile = ma_performance_profile_low_latency;
        config.dataCallback = render;
        config.pUserData = this;
        if (ma_device_init(nullptr, &config, &device) != MA_SUCCESS) return false;
        if (ma_device_start(&device) != MA_SUCCESS) {
            ma_device_uninit(&device);
            return false;
        }
        deviceOpen = true;
        heartbeatChangedAt = std::chrono::steady_clock::now();
        return true;
    }

    void close() {
        if (!deviceOpen) return;
        ma_device_uninit(&device);
        deviceOpen = false;
    }

    // Called from poll(): reopen the device if its callback has gone quiet.
    void watchDevice() {
        const auto now = std::chrono::steady_clock::now();
        const auto beat = heartbeat.load(std::memory_order_relaxed);
        if (beat != seenHeartbeat) {
            seenHeartbeat = beat;
            heartbeatChangedAt = now;
        }
        const bool alive = deviceOpen && ma_device_get_state(&device) == ma_device_state_started &&
                           now - heartbeatChangedAt < std::chrono::seconds(1);
        if (alive || now - lastReopen < std::chrono::seconds(1)) return;
        lastReopen = now;
        std::cerr << "Audio output stopped; reopening the playback device" << std::endl;
        close();
        open();
    }
};

SpeechStream::SpeechStream(unsigned sampleRate) : impl_(std::make_unique<Impl>()) {
    if (GetFileType(impl_->input) != FILE_TYPE_PIPE) throw std::runtime_error("Launch speech playback through play_lipsync.mjs");
    impl_->sampleRate = sampleRate;
    impl_->gainStep = 100.0f / static_cast<float>(sampleRate);
    impl_->fadeStep = 1.0f / (interruptFadeSeconds * static_cast<float>(sampleRate));
    // Keep similar buffer durations at either input rate.
    impl_->queueLimit = std::min(capacity, (sampleRate * 128 + 1000 * blockFrames - 1) / (1000 * blockFrames));
    impl_->prebuffer = (sampleRate * 32 + 1000 * blockFrames - 1) / (1000 * blockFrames);
    if (!impl_->open()) throw std::runtime_error("Could not open the audio playback device");
}

SpeechStream::~SpeechStream() { impl_->close(); }

void SpeechStream::poll() {
    auto& stream = *impl_;
    stream.watchDevice();
    if (stream.playbackStarted.exchange(false, std::memory_order_acq_rel)) {
        std::cout << "Speech playback started" << std::endl;
    }
    const auto completed = stream.completedTurns.load(std::memory_order_acquire);
    while (stream.reportedTurns != completed) {
        ++stream.reportedTurns;
        std::cout << "Speech playback drained" << std::endl;
    }
    if (stream.ended.load(std::memory_order_relaxed)) return;
    if (stream.discarding && std::chrono::steady_clock::now() - stream.discardSince > discardTimeout) {
        stream.discarding = false; // Never let a missed acknowledgement silence later replies.
    }
    auto next = stream.written.load(std::memory_order_relaxed);
    while (stream.discarding || next - stream.read.load(std::memory_order_acquire) < stream.queueLimit) {
        DWORD available{};
        if (!PeekNamedPipe(stream.input, nullptr, 0, nullptr, &available, nullptr)) {
            stream.ended.store(true, std::memory_order_release);
            return;
        }
        if (!available) return;
        auto* bytes = reinterpret_cast<char*>(&stream.incoming);
        DWORD received{};
        const DWORD count = std::min(available, static_cast<DWORD>(sizeof(Block)) - stream.partialBytes);
        if (!ReadFile(stream.input, bytes + stream.partialBytes, count, &received, nullptr) || !received) {
            stream.ended.store(true, std::memory_order_release);
            return;
        }
        stream.partialBytes += received;
        if (stream.partialBytes != sizeof(Block)) continue;
        stream.partialBytes = 0;
        auto& block = stream.incoming;
        if (block.viseme == interruptAck) {
            // Everything before the acknowledgement belongs to the stopped reply.
            if (!stream.discarding && stream.written.load(std::memory_order_relaxed) != stream.read.load(std::memory_order_acquire)) {
                stream.fading.store(true, std::memory_order_release);
            }
            stream.discarding = false;
            continue;
        }
        if (stream.discarding) continue;
        if (block.viseme == endOfTurn) {
            block.pcm.fill(0);
            stream.drainAt.store(next + 1, std::memory_order_release);
        } else if (block.viseme <= emotionBase && block.viseme > emotionBase - emotionCount) {
            // Kept as-is: the audio thread applies it when playback reaches it.
        } else if (block.viseme < 0 || block.viseme > silence) {
            block.viseme = silence;
        }
        stream.queue[next % capacity] = block;
        stream.written.store(++next, std::memory_order_release);
    }
}

void SpeechStream::interrupt() {
    auto& stream = *impl_;
    const bool queued = stream.written.load(std::memory_order_relaxed) != stream.read.load(std::memory_order_acquire);
    if (!queued) return;
    stream.fading.store(true, std::memory_order_release);
    stream.discarding = true;
    stream.discardSince = std::chrono::steady_clock::now();
}

int SpeechStream::viseme() const { return impl_->currentViseme.load(std::memory_order_relaxed); }

bool SpeechStream::playing() const { return impl_->playing.load(std::memory_order_relaxed); }

int SpeechStream::emotion() const { return impl_->currentEmotion.load(std::memory_order_relaxed); }

void SpeechStream::setVolume(float volume) { impl_->volume.store(volume, std::memory_order_relaxed); }

} // namespace waifu
