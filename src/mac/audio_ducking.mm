// Lowers other apps while she speaks. macOS has no volume per app, so this taps what they play, which mutes them, and
// plays it itself at the wanted volume. A tap ends with the process that made it, so a crash can't leave anything quiet.

#include "app_ducking.hpp"
#include "mac/audio.hpp"

#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace waifu {
namespace {

constexpr auto tick = std::chrono::milliseconds(60);
// Playback gaps between sentences must not make other apps pump up and down.
constexpr auto releaseDelay = std::chrono::milliseconds(700);
// A jump in volume clicks when it is made in the samples themselves.
constexpr float fadeSeconds = 0.05f;
// How long to wait for an answer when macOS asks for the permission. It keeps its question open after that.
constexpr auto answerLimit = std::chrono::seconds(60);
// A stuck driver must not hold up Exit.
constexpr auto closeLimit = std::chrono::milliseconds(500);

AudioObjectPropertyAddress property(AudioObjectPropertySelector selector,
                                    AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    return {selector, scope, kAudioObjectPropertyElementMain};
}

// The processes that keep their volume: this one, which plays her voice, and macOS' own alert sounds.
NSArray<NSNumber*>* sparedProcesses() {
    NSMutableArray<NSNumber*>* spared = [NSMutableArray array];
    auto address = property(kAudioHardwarePropertyTranslatePIDToProcessObject);
    pid_t own = getpid();
    AudioObjectID process = kAudioObjectUnknown;
    UInt32 size = sizeof(process);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(own), &own, &size, &process) != noErr ||
        process == kAudioObjectUnknown) return nil; // She would be played twice, over and over.
    [spared addObject:@(process)];

    address = property(kAudioHardwarePropertyProcessObjectList);
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, nullptr, &size) != noErr) return spared;
    std::vector<AudioObjectID> processes(size / sizeof(AudioObjectID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, processes.data()) != noErr) return spared;
    processes.resize(size / sizeof(AudioObjectID));
    for (const auto candidate : processes) {
        CFStringRef bundle = nullptr;
        size = sizeof(bundle);
        address = property(kAudioProcessPropertyBundleID);
        if (AudioObjectGetPropertyData(candidate, &address, 0, nullptr, &size, &bundle) != noErr || !bundle) continue;
        if ([(__bridge_transfer NSString*)bundle isEqualToString:@"com.apple.systemsoundserverd"]) [spared addObject:@(candidate)];
    }
    return spared;
}

// A tap on an output device, and the private device that reads it.
class API_AVAILABLE(macos(14.2)) Tap {
public:
    ~Tap() { close(); }

    bool open(CATapDescription* description, NSString* output, AudioDeviceIOProc render, void* data) {
        description.name = @"compAInion";
        description.privateTap = YES;
        if (AudioHardwareCreateProcessTap(description, &tap_) != noErr) {
            tap_ = kAudioObjectUnknown;
            return false;
        }
        NSMutableDictionary* device = [@{
            @kAudioAggregateDeviceUIDKey: NSUUID.UUID.UUIDString,
            @kAudioAggregateDeviceNameKey: @"compAInion",
            @kAudioAggregateDeviceIsPrivateKey: @YES,
            @kAudioAggregateDeviceTapListKey: @[@{
                @kAudioSubTapUIDKey: description.UUID.UUIDString,
                @kAudioSubTapDriftCompensationKey: @YES,
            }],
        } mutableCopy];
        if (output) {
            device[@kAudioAggregateDeviceMainSubDeviceKey] = output;
            device[@kAudioAggregateDeviceSubDeviceListKey] = @[@{@kAudioSubDeviceUIDKey: output}];
        }
        if (AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)device, &device_) != noErr) {
            device_ = kAudioObjectUnknown;
            return false;
        }
        if (AudioDeviceCreateIOProcID(device_, render, data, &render_) != noErr) {
            render_ = nullptr;
            return false;
        }
        leaveMicrophone();
        return true;
    }

    bool start() { return AudioDeviceStart(device_, render_) == noErr; }

    double sampleRate() const {
        auto address = property(kAudioDevicePropertyNominalSampleRate);
        Float64 rate = 0;
        UInt32 size = sizeof(rate);
        return AudioObjectGetPropertyData(device_, &address, 0, nullptr, &size, &rate) == noErr && rate > 0 ? rate : 48000;
    }

    void close() {
        if (render_) {
            AudioDeviceStop(device_, render_);
            AudioDeviceDestroyIOProcID(device_, render_);
        }
        if (device_ != kAudioObjectUnknown) AudioHardwareDestroyAggregateDevice(device_);
        if (tap_ != kAudioObjectUnknown) AudioHardwareDestroyProcessTap(tap_);
        render_ = nullptr;
        device_ = tap_ = kAudioObjectUnknown;
    }

private:
    // A headset's microphone comes along with its speakers. Only the tap, which is last, is read.
    void leaveMicrophone() {
        auto address = property(kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput);
        UInt32 size = 0;
        if (AudioObjectGetPropertyDataSize(device_, &address, 0, nullptr, &size) != noErr) return;
        const auto count = size / sizeof(AudioStreamID);
        if (count < 2) return;
        std::vector<std::byte> bytes(offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + count * sizeof(UInt32));
        auto* usage = reinterpret_cast<AudioHardwareIOProcStreamUsage*>(bytes.data());
        usage->mIOProc = reinterpret_cast<void*>(render_);
        usage->mNumberStreams = static_cast<UInt32>(count);
        for (std::size_t i = 0; i < count; ++i) usage->mStreamIsOn[i] = i + 1 == count;
        address = property(kAudioDevicePropertyIOProcStreamUsage, kAudioObjectPropertyScopeInput);
        AudioObjectSetPropertyData(device_, &address, 0, nullptr, static_cast<UInt32>(bytes.size()), usage);
    }

    AudioObjectID tap_ = kAudioObjectUnknown, device_ = kAudioObjectUnknown;
    AudioDeviceIOProcID render_ = nullptr;
};

} // namespace

struct AppDucker::Impl {
    std::mutex mutex;
    std::condition_variable wake, closed;
    bool stop = false, finished = false;
    std::atomic<bool> wanted{false};
    std::atomic<float> level{0.25f};
    std::thread worker;

    // Shared with the audio thread.
    std::atomic<float> target{1.0f}, reached{1.0f};
    std::atomic<float> gainStep{0.001f};
    float gain = 1.0f; // The audio thread's own while a tap runs.

    static OSStatus render(AudioObjectID, const AudioTimeStamp*, const AudioBufferList* input, const AudioTimeStamp*,
                           AudioBufferList* output, const AudioTimeStamp*, void* data) {
        auto& self = *static_cast<Impl*>(data);
        for (UInt32 i = 0; i < output->mNumberBuffers; ++i)
            if (output->mBuffers[i].mData) std::memset(output->mBuffers[i].mData, 0, output->mBuffers[i].mDataByteSize);
        if (!input->mNumberBuffers || !output->mNumberBuffers) return noErr;
        const auto& from = input->mBuffers[input->mNumberBuffers - 1];
        const auto& to = output->mBuffers[0];
        if (!from.mData || !to.mData || !from.mNumberChannels || !to.mNumberChannels) return noErr;
        const auto* source = static_cast<const float*>(from.mData);
        auto* samples = static_cast<float*>(to.mData);
        const auto frames = std::min(from.mDataByteSize / (sizeof(float) * from.mNumberChannels),
                                     to.mDataByteSize / (sizeof(float) * to.mNumberChannels));
        const auto channels = std::min(from.mNumberChannels, to.mNumberChannels);
        const float target = self.target.load(std::memory_order_relaxed), step = self.gainStep.load(std::memory_order_relaxed);
        for (std::size_t frame = 0; frame < frames; ++frame) {
            self.gain += std::clamp(target - self.gain, -step, step);
            for (UInt32 channel = 0; channel < channels; ++channel)
                samples[frame * to.mNumberChannels + channel] = source[frame * from.mNumberChannels + channel] * self.gain;
        }
        self.reached.store(self.gain, std::memory_order_relaxed);
        return noErr;
    }

    // Only so that macOS asks for the permission: nothing is muted, and what arrives is dropped.
    static OSStatus ignore(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                           AudioBufferList* output, const AudioTimeStamp*, void*) {
        for (UInt32 i = 0; output && i < output->mNumberBuffers; ++i)
            if (output->mBuffers[i].mData) std::memset(output->mBuffers[i].mData, 0, output->mBuffers[i].mDataByteSize);
        return noErr;
    }

    API_AVAILABLE(macos(14.2)) void run() {
        std::optional<Tap> tap, question;
        std::string device;
        bool asked = false, reported = false;
        const auto report = [&](const char* reason) {
            if (!std::exchange(reported, true)) std::cerr << "Other apps keep their volume while she talks: " << reason << std::endl;
        };
        auto lastWanted = std::chrono::steady_clock::now();
        auto retryAt = lastWanted, askedAt = lastWanted;
        std::unique_lock lock(mutex);
        while (!stop) {
            wake.wait_for(lock, tick);
            if (stop) break;
            lock.unlock(); // Core Audio can take its time.
            @autoreleasepool {
                const auto now = std::chrono::steady_clock::now();
                if (wanted.load()) {
                    lastWanted = now;
                    target.store(std::clamp(level.load(), 0.0f, 1.0f)); // Follow the slider.
                } else if (tap && now - lastWanted >= releaseDelay) {
                    target.store(1.0f);
                    if (reached.load() >= 0.999f || now - lastWanted >= releaseDelay * 2) tap.reset();
                }
                if (question && (now - askedAt > answerLimit || mac::audioCapture() != mac::AudioCapture::NotAsked)) question.reset();
                if (tap && mac::defaultOutput() != device) tap.reset(); // Opened again below, on the new one.
                if (wanted.load() && !tap && now >= retryAt) {
                    const auto permission = mac::audioCapture();
                    if (permission == mac::AudioCapture::Allowed) {
                        device = mac::defaultOutput();
                        NSArray<NSNumber*>* spared = device.empty() ? nil : sparedProcesses();
                        if (spared) {
                            NSString* output = [NSString stringWithUTF8String:device.c_str()];
                            auto* description = [[CATapDescription alloc] initExcludingProcesses:spared andDeviceUID:output withStream:0];
                            description.muteBehavior = CATapMutedWhenTapped;
                            gain = 1.0f;
                            reached.store(1.0f);
                            tap.emplace();
                            bool open = tap->open(description, output, render, this);
                            if (open) {
                                gainStep.store(static_cast<float>(1.0 / (fadeSeconds * tap->sampleRate())));
                                open = tap->start();
                            }
                            if (!open) {
                                tap.reset();
                                report("macOS could not tap their sound.");
                            }
                        }
                        if (!tap) retryAt = now + std::chrono::seconds(5);
                    } else if (permission == mac::AudioCapture::NotAsked && !asked) {
                        asked = true;
                        askedAt = now;
                        auto* description = [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:@[]];
                        description.muteBehavior = CATapUnmuted;
                        question.emplace();
                        if (!question->open(description, nil, ignore, nullptr) || !question->start()) question.reset();
                    } else if (permission != mac::AudioCapture::NotAsked) {
                        report("compAInion may not record system audio. Allow it in System Settings, Privacy & Security, "
                               "Screen & System Audio Recording.");
                        retryAt = now + std::chrono::seconds(5);
                    }
                }
            }
            lock.lock();
        }
        lock.unlock();
        tap.reset(); // Their own sound comes back at once.
        question.reset();
    }
};

AppDucker::AppDucker(std::filesystem::path) : impl_(std::make_shared<Impl>()) {
    if (@available(macOS 14.2, *)) {
        impl_->worker = std::thread([impl = impl_] {
            impl->run();
            const std::lock_guard lock(impl->mutex);
            impl->finished = true;
            impl->closed.notify_all();
        });
    } else {
        std::cerr << "Other apps keep their volume while she talks: that needs macOS 14.2 or newer." << std::endl;
    }
}

AppDucker::~AppDucker() {
    if (!impl_->worker.joinable()) return;
    std::unique_lock lock(impl_->mutex);
    impl_->stop = true;
    impl_->wake.notify_all();
    const bool finished = impl_->closed.wait_for(lock, closeLimit, [&] { return impl_->finished; });
    lock.unlock();
    if (finished) impl_->worker.join();
    else impl_->worker.detach(); // It keeps its own state alive until it returns.
}

void AppDucker::set(bool wanted, float level) {
    impl_->wanted.store(wanted, std::memory_order_relaxed);
    impl_->level.store(level, std::memory_order_relaxed);
}

} // namespace waifu
