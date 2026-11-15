#include "device_buffer.hpp"

#ifdef __APPLE__
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <vector>

namespace audionode::uisim {

namespace {

constexpr AudioObjectPropertyScope kGlobal = kAudioObjectPropertyScopeGlobal;
constexpr AudioObjectPropertyElement kMain = 0;  // kAudioObjectPropertyElementMain (named Master before macOS 12)

// Finds a device by its display name, or the default input/output device when the name is empty; 0 if absent
AudioDeviceID findDevice(const std::string& name, bool input) {
    if (name.empty()) {
        AudioObjectPropertyAddress address = {input ? kAudioHardwarePropertyDefaultInputDevice : kAudioHardwarePropertyDefaultOutputDevice,
                                              kGlobal, kMain};
        AudioDeviceID id = 0;
        UInt32 size = sizeof(id);
        return AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, &id) == noErr ? id : 0;
    }
    AudioObjectPropertyAddress devices = {kAudioHardwarePropertyDevices, kGlobal, kMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &devices, 0, nullptr, &size) != noErr) return 0;
    std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &devices, 0, nullptr, &size, ids.data()) != noErr) return 0;
    for (AudioDeviceID id : ids) {
        AudioObjectPropertyAddress nameAddress = {kAudioObjectPropertyName, kGlobal, kMain};
        CFStringRef cfName = nullptr;
        UInt32 nameSize = sizeof(cfName);
        if (AudioObjectGetPropertyData(id, &nameAddress, 0, nullptr, &nameSize, &cfName) != noErr || !cfName) continue;
        char buffer[256] = {};
        const bool ok = CFStringGetCString(cfName, buffer, sizeof(buffer), kCFStringEncodingUTF8);
        CFRelease(cfName);
        if (ok && name == buffer) return id;
    }
    return 0;
}

}  // namespace

uint32_t requestDeviceBufferFrames(const std::string& deviceName, bool input, uint32_t frames) {
    const AudioDeviceID device = findDevice(deviceName, input);
    if (device == 0) return 0;
    const AudioObjectPropertyScope scope = input ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput;

    // Stay inside what the device accepts
    AudioObjectPropertyAddress range = {kAudioDevicePropertyBufferFrameSizeRange, scope, kMain};
    AudioValueRange limits = {};
    UInt32 size = sizeof(limits);
    if (AudioObjectGetPropertyData(device, &range, 0, nullptr, &size, &limits) == noErr) {
        frames = static_cast<uint32_t>(std::min<double>(std::max<double>(frames, limits.mMinimum), limits.mMaximum));
    }
    AudioObjectPropertyAddress property = {kAudioDevicePropertyBufferFrameSize, scope, kMain};
    UInt32 value = frames;
    AudioObjectSetPropertyData(device, &property, 0, nullptr, sizeof(value), &value);

    UInt32 applied = 0;
    size = sizeof(applied);
    return AudioObjectGetPropertyData(device, &property, 0, nullptr, &size, &applied) == noErr ? applied : 0;
}

}  // namespace audionode::uisim

#else

namespace audionode::uisim {

uint32_t requestDeviceBufferFrames(const std::string&, bool, uint32_t) { return 0; }

}  // namespace audionode::uisim

#endif
