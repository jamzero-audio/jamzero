#pragma once

#include <memory>

#include "audionode/domain/device.hpp"
#include "audionode/ui/backend.hpp"

namespace audionode::testing {

// Device state used by the UI tests: a connected guitar node with four presets and two rooms
inline domain::DeviceState makeUiDeviceState() {
    domain::DeviceState s;
    s.name = "Guitar Node";
    s.mode = domain::DeviceMode::Guitar;
    s.presets = {{"clean", "Clean"}, {"crunch", "Crunch"}, {"lead", "Lead"}, {"ambient", "Ambient"}};
    s.presetIndex = 0;
    s.rooms = {{"studio", "Studio"}, {"garage", "Garage"}};
    s.roomIndex = 0;
    s.connection = domain::ConnectionState::Connected;
    s.volumeDb = -12.0f;
    return s;
}

// An audio-interface node listening to two remote players, no guitar chain
inline domain::DeviceState makeUiAudioState() {
    domain::DeviceState s = makeUiDeviceState();
    s.name = "Audio Node";
    s.mode = domain::DeviceMode::Audio;
    s.presets.clear();
    s.presetIndex = -1;
    s.streams = {{1, "Drums", -6.0f, false}, {2, "Bass", 0.0f, false}};
    return s;
}

// UI backend over a plain domain::Device, with health and failures under the test's control
class DeviceBackend final : public ui::IUiBackend {
public:
    explicit DeviceBackend(domain::DeviceState state = makeUiDeviceState(), domain::DeviceCapabilities caps = {})
        : device_(std::move(state), caps) {}

    std::shared_ptr<const domain::DeviceState> state() override { return device_.snapshot(); }
    domain::DeviceCapabilities capabilities() override { return device_.capabilities(); }
    ui::HealthInfo health() override { return health_; }
    ui::DeviceInfo info() override { return info_; }
    domain::CommandStatus submit(const domain::Command& command) override {
        ++submitted;
        last = command;
        if (forcedStatus) return *forcedStatus;
        return device_.apply(command);
    }

    domain::Device& device() { return device_; }

    ui::HealthInfo health_{true, 0, 0, 0.0, 2, 2};
    ui::DeviceInfo info_{"0.1.0-test", "ESP32-P4 + ES8388 shield", "10.0.0.1:9000", 48000, 64};
    std::optional<domain::CommandStatus> forcedStatus;
    int submitted = 0;
    domain::Command last;

private:
    domain::Device device_;
};

}  // namespace audionode::testing
