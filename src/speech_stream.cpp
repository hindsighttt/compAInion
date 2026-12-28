#include "speech_stream.hpp"

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#else
#include "mac/audio.hpp"

#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <miniaudio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>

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
constexpr auto deviceCheckInterval = std::chrono::seconds(1);
#ifdef _WIN32
constexpr std::array playbackBackends{ma_backend_wasapi, ma_backend_dsound, ma_backend_winmm};
#else
constexpr std::array playbackBackends{ma_backend_coreaudio};
#endif
constexpr unsigned blockFrames = 256;
constexpr unsigned capacity = 24;

struct Block {
    std::int16_t viseme;
    std::array<std::int16_t, blockFrames> pcm;
};
static_assert(sizeof(Block) == 514);
} // namespace

struct SpeechStream::Impl {
#ifdef _WIN32
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
#else
    int input = STDIN_FILENO;
    std::string openedOutput; // Which output device is playing. The device worker's own.
    // Whether the device worker is done, for the destructor, which can't wait for a thread with a time limit.
    std::mutex finishedMutex;
    std::condition_variable finishedWake;
    bool finished = false;
#endif
    ma_device device{};
    unsigned sampleRate = 16000;
    // The device worker uses this to detect a stalled callback after sleep or device removal.
    std::atomic<unsigned> heartbeat{0};
    std::atomic<bool> outputReady{false};
    bool reportedOutputReady = false;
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
    std::uint32_t partialBytes = 0;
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
        // WASAPI's endpoint notification and device teardown can wait on one another.
        // The worker checks for default output changes and reopens the stream itself.
#ifdef _WIN32
        config.wasapi.noAutoStreamRouting = MA_TRUE;
#else
        // Naming the device keeps miniaudio from following the default one by itself here too.
        openedOutput = mac::defaultOutput();
        ma_device_id output{};
        if (openedOutput.empty() || openedOutput.size() >= sizeof(output.coreaudio)) return false;
        std::memcpy(output.coreaudio, openedOutput.c_str(), openedOutput.size() + 1);
        config.playback.pDeviceID = &output;
#endif
        // Keep retrying for a real output if Windows temporarily has no playback device.
        if (ma_device_init_ex(playbackBackends.data(), static_cast<ma_uint32>(playbackBackends.size()),
                              nullptr, &config, &device) != MA_SUCCESS) return false;
        if (ma_device_start(&device) != MA_SUCCESS) {
            ma_device_uninit(&device);
            return false;
        }
        return true;
    }

#ifdef _WIN32
    bool defaultOutputChanged(IMMDeviceEnumerator* devices) {
        if (!devices || ma_device_get_context(&device)->backend != ma_backend_wasapi) return false;
        Microsoft::WRL::ComPtr<IMMDevice> endpoint;
        if (FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint))) return false;
        LPWSTR id = nullptr;
        if (FAILED(endpoint->GetId(&id))) return false;
        const bool changed = std::wcscmp(id, device.playback.id.wasapi) != 0;
        CoTaskMemFree(id);
        return changed;
    }
#endif

    // Windows audio calls can block while endpoints are being reset. Keep them off the UI thread.
    void runDevice(std::stop_token stop) {
#ifdef _WIN32
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> devices;
        if (com) CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices));
        const auto outputChanged = [&] { return defaultOutputChanged(devices.Get()); };
#else
        const auto outputChanged = [&] { return mac::defaultOutput() != openedOutput; };
#endif
        std::mutex mutex;
        std::condition_variable_any wake;
        std::unique_lock lock(mutex);
        bool deviceOpen = false;
        unsigned seenHeartbeat = heartbeat.load(std::memory_order_relaxed);
        while (!stop.stop_requested()) {
            const auto beat = heartbeat.load(std::memory_order_relaxed);
            if (deviceOpen && (beat == seenHeartbeat || ma_device_get_state(&device) != ma_device_state_started ||
                               outputChanged())) {
                outputReady.store(false, std::memory_order_relaxed);
                ma_device_uninit(&device);
                deviceOpen = false;
            }
            seenHeartbeat = beat;
            if (!deviceOpen && !stop.stop_requested()) {
                deviceOpen = open();
                outputReady.store(deviceOpen, std::memory_order_relaxed);
            }
            wake.wait_for(lock, stop, deviceCheckInterval, [] { return false; });
        }
        if (deviceOpen) ma_device_uninit(&device);
#ifdef _WIN32
        devices.Reset();
        if (com) CoUninitialize();
#else
        const std::lock_guard done(finishedMutex);
        finished = true;
        finishedWake.notify_all();
#endif
    }
};

SpeechStream::SpeechStream(unsigned sampleRate) : impl_(std::make_shared<Impl>()) {
#ifdef _WIN32
    const bool piped = GetFileType(impl_->input) == FILE_TYPE_PIPE;
#else
    struct stat kind{};
    const bool piped = fstat(impl_->input, &kind) == 0 && (S_ISFIFO(kind.st_mode) || S_ISSOCK(kind.st_mode)); // Node uses sockets.
#endif
    if (!piped) throw std::runtime_error("Launch speech playback through play_lipsync.mjs");
    impl_->sampleRate = sampleRate;
    impl_->gainStep = 100.0f / static_cast<float>(sampleRate);
    impl_->fadeStep = 1.0f / (interruptFadeSeconds * static_cast<float>(sampleRate));
    // Keep similar buffer durations at either input rate.
    impl_->queueLimit = std::min(capacity, (sampleRate * 128 + 1000 * blockFrames - 1) / (1000 * blockFrames));
    impl_->prebuffer = (sampleRate * 32 + 1000 * blockFrames - 1) / (1000 * blockFrames);
    deviceWorker_ = std::jthread([stream = impl_](std::stop_token stop) { stream->runDevice(stop); });
}

SpeechStream::~SpeechStream() {
    deviceWorker_.request_stop();
    // A stuck driver must not hold up Exit. The worker keeps the callback state alive until it returns.
#ifdef _WIN32
    if (WaitForSingleObject(deviceWorker_.native_handle(), 500) != WAIT_OBJECT_0) deviceWorker_.detach();
#else
    std::unique_lock lock(impl_->finishedMutex);
    if (!impl_->finishedWake.wait_for(lock, std::chrono::milliseconds(500), [this] { return impl_->finished; })) deviceWorker_.detach();
#endif
}

void SpeechStream::poll() {
    auto& stream = *impl_;
    const bool ready = stream.outputReady.load(std::memory_order_relaxed);
    if (ready != stream.reportedOutputReady) {
        stream.reportedOutputReady = ready;
        std::cerr << (ready ? "Audio output ready" : "Audio output stopped; reopening the playback device") << std::endl;
    }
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
        auto* bytes = reinterpret_cast<char*>(&stream.incoming);
#ifdef _WIN32
        DWORD available{};
        if (!PeekNamedPipe(stream.input, nullptr, 0, nullptr, &available, nullptr)) {
            stream.ended.store(true, std::memory_order_release);
            return;
        }
        if (!available) return;
        DWORD received{};
        const DWORD count = std::min(available, static_cast<DWORD>(sizeof(Block)) - stream.partialBytes);
        if (!ReadFile(stream.input, bytes + stream.partialBytes, count, &received, nullptr) || !received) {
            stream.ended.store(true, std::memory_order_release);
            return;
        }
#else
        pollfd waiting{stream.input, POLLIN, 0};
        const int ready = ::poll(&waiting, 1, 0);
        if (ready == 0 || (ready < 0 && errno == EINTR)) return;
        // Ready also means closed: then there is nothing left to read.
        const auto received = ready < 0 ? -1 : ::read(stream.input, bytes + stream.partialBytes, sizeof(Block) - stream.partialBytes);
        if (received < 0 && (errno == EINTR || errno == EAGAIN)) return;
        if (received <= 0) {
            stream.ended.store(true, std::memory_order_release);
            return;
        }
#endif
        stream.partialBytes += static_cast<std::uint32_t>(received);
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

int SpeechStream::viseme() const {
    return impl_->outputReady.load(std::memory_order_relaxed) ? impl_->currentViseme.load(std::memory_order_relaxed) : silence;
}

bool SpeechStream::playing() const {
    return impl_->outputReady.load(std::memory_order_relaxed) && impl_->playing.load(std::memory_order_relaxed);
}

int SpeechStream::emotion() const {
    return impl_->outputReady.load(std::memory_order_relaxed) ? impl_->currentEmotion.load(std::memory_order_relaxed) : 0;
}

void SpeechStream::setVolume(float volume) { impl_->volume.store(volume, std::memory_order_relaxed); }

} // namespace waifu
