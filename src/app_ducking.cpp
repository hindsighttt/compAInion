#ifdef _WIN32 // On macOS, mac/audio_ducking.mm.
#include "app_ducking.hpp"

#include <windows.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace waifu {
namespace {
using Microsoft::WRL::ComPtr;

constexpr auto tick = std::chrono::milliseconds(60);
// Playback gaps between sentences must not make other apps pump up and down.
constexpr auto releaseDelay = std::chrono::milliseconds(700);

std::string narrow(const wchar_t* text) {
    if (!text || !*text) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string out(size > 1 ? size - 1 : 0, '\0');
    if (size > 1) WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    return out;
}
} // namespace

struct AppDucker::Impl {
    struct Held {
        ComPtr<ISimpleAudioVolume> volume;
        float original;
    };

    std::filesystem::path recoveryFile;
    std::mutex mutex;
    std::condition_variable wake;
    bool stop = false;
    std::atomic<bool> wanted{false};
    std::atomic<float> level{0.25f};
    std::thread worker;
    std::map<std::string, Held> held;

    // Visits the audio sessions of the default output device that belong to other processes.
    template <class Visit>
    void forEachSession(IMMDeviceEnumerator* devices, Visit&& visit) {
        ComPtr<IMMDevice> device;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> sessions;
        if (FAILED(devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &device)) ||
            FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &manager)) ||
            FAILED(manager->GetSessionEnumerator(&sessions))) return;
        int count = 0;
        sessions->GetCount(&count);
        for (int i = 0; i < count; ++i) {
            ComPtr<IAudioSessionControl> control;
            ComPtr<IAudioSessionControl2> control2;
            ComPtr<ISimpleAudioVolume> volume;
            if (FAILED(sessions->GetSession(i, &control)) || FAILED(control.As(&control2)) ||
                FAILED(control.As(&volume))) continue;
            DWORD pid = 0;
            if (FAILED(control2->GetProcessId(&pid)) || pid == GetCurrentProcessId()) continue;
            if (control2->IsSystemSoundsSession() == S_OK) continue;
            LPWSTR id = nullptr;
            if (FAILED(control2->GetSessionInstanceIdentifier(&id)) || !id) continue;
            const auto key = narrow(id);
            CoTaskMemFree(id);
            visit(key, volume);
        }
    }

    void saveRecovery() {
        if (recoveryFile.empty()) return;
        if (held.empty()) {
            std::error_code ignored;
            std::filesystem::remove(recoveryFile, ignored);
            return;
        }
        std::ofstream out(recoveryFile);
        for (const auto& [key, entry] : held) out << entry.original << '\t' << key << '\n';
    }

    void restore() {
        for (auto& [key, entry] : held) entry.volume->SetMasterVolume(entry.original, nullptr);
        held.clear();
        saveRecovery();
    }

    void duck(IMMDeviceEnumerator* devices) {
        const float keep = std::clamp(level.load(), 0.0f, 1.0f);
        // Follow the slider: sessions already lowered get the new amount too.
        for (auto& [key, entry] : held) entry.volume->SetMasterVolume(entry.original * keep, nullptr);
        bool added = false;
        forEachSession(devices, [&](const std::string& key, const ComPtr<ISimpleAudioVolume>& volume) {
            if (held.contains(key)) return;
            float original = 1.0f;
            if (FAILED(volume->GetMasterVolume(&original))) return;
            held.emplace(key, Held{volume, original});
            volume->SetMasterVolume(original * keep, nullptr);
            added = true;
        });
        if (added) saveRecovery();
    }

    // After a crash the previous run's originals are still on disk: put those apps back first.
    void recover(IMMDeviceEnumerator* devices) {
        if (recoveryFile.empty()) return;
        std::map<std::string, float> saved;
        {
            std::ifstream in(recoveryFile);
            float volume;
            std::string key;
            while (in >> volume && in.get() == '\t' && std::getline(in, key)) saved[key] = volume;
        }
        if (saved.empty()) return;
        forEachSession(devices, [&](const std::string& key, const ComPtr<ISimpleAudioVolume>& volume) {
            if (const auto found = saved.find(key); found != saved.end()) volume->SetMasterVolume(found->second, nullptr);
        });
        std::error_code ignored;
        std::filesystem::remove(recoveryFile, ignored);
    }

    void run() {
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        ComPtr<IMMDeviceEnumerator> devices;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices)))) {
            recover(devices.Get());
            auto lastWanted = std::chrono::steady_clock::now();
            std::unique_lock lock(mutex);
            while (!stop) {
                wake.wait_for(lock, tick);
                if (stop) break;
                const auto now = std::chrono::steady_clock::now();
                if (wanted.load()) {
                    lastWanted = now;
                    duck(devices.Get());
                } else if (!held.empty() && now - lastWanted >= releaseDelay) {
                    restore();
                }
            }
            restore();
        }
        devices.Reset();
        if (com) CoUninitialize();
    }
};

AppDucker::AppDucker(std::filesystem::path recoveryFile) : impl_(std::make_unique<Impl>()) {
    impl_->recoveryFile = std::move(recoveryFile);
    impl_->worker = std::thread([impl = impl_.get()] { impl->run(); });
}

AppDucker::~AppDucker() {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stop = true;
    }
    impl_->wake.notify_all();
    if (impl_->worker.joinable()) impl_->worker.join();
}

void AppDucker::set(bool wanted, float level) {
    impl_->wanted.store(wanted, std::memory_order_relaxed);
    impl_->level.store(level, std::memory_order_relaxed);
}

} // namespace waifu
#endif
