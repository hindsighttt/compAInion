#include "mac/audio.hpp"

#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>

#include <dlfcn.h>

namespace waifu::mac {

std::string defaultOutput() {
    AudioObjectPropertyAddress address{kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, &device) != noErr ||
        device == kAudioObjectUnknown) return {};
    CFStringRef uid = nullptr;
    size = sizeof(uid);
    address.mSelector = kAudioDevicePropertyDeviceUID;
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &uid) != noErr || !uid) return {};
    return [(__bridge_transfer NSString*)uid UTF8String] ?: "";
}

AudioCapture audioCapture() {
    // macOS has no public way to ask. Without the permission a tap gives silence and no error, and an app that is
    // muted while it is tapped would go quiet altogether, so this has to be known first.
    using Preflight = int (*)(CFStringRef, CFDictionaryRef);
    static const auto preflight = [] {
        void* library = dlopen("/System/Library/PrivateFrameworks/TCC.framework/TCC", RTLD_LAZY | RTLD_LOCAL);
        return library ? reinterpret_cast<Preflight>(dlsym(library, "TCCAccessPreflight")) : nullptr;
    }();
    if (!preflight) return AudioCapture::Unknown;
    switch (preflight(CFSTR("kTCCServiceAudioCapture"), nullptr)) {
    case 0: return AudioCapture::Allowed;
    case 1: return AudioCapture::Refused;
    case 2: return AudioCapture::NotAsked;
    default: return AudioCapture::Unknown;
    }
}

} // namespace waifu::mac
