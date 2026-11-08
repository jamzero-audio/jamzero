#pragma once

#include <string>

#include "audionode/device/audio_shield.hpp"
#include "audionode/device/i2s_audio_device.hpp"
#include "audionode/host/shield_board.hpp"

namespace audionode::host {

struct ShieldRigConfig {
    ShieldBoardConfig board;
    device::AudioShieldConfig shield;
};

// The real firmware stack (AudioShield + ES8388 driver + I2S adapter) wired to the board model: what a node in the simulator
// uses instead of a virtual audio device. input()/output() are what the node runtime reads and writes every block.
class ShieldRig {
public:
    ShieldRig(const ShieldRigConfig& config, IAudioInput& jack, IAudioOutput* analogOut);

    // Starts the I2S port and runs the shield startup sequence; false (with a reason) if the codec does not come up
    bool begin(std::string* error = nullptr);

    IAudioInput& input() { return device_.input(); }
    IAudioOutput& output() { return device_.output(); }
    ShieldBoard& board() { return board_; }
    device::AudioShield& shield() { return shield_; }
    device::I2sAudioDevice& device() { return device_; }

private:
    ShieldRigConfig config_;
    ShieldBoard board_;
    device::AudioShield shield_;
    device::I2sAudioDevice device_;
};

}  // namespace audionode::host
