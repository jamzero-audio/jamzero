#pragma once

#include <array>
#include <cstdint>

#include "audionode/device/es8388.hpp"

namespace audionode::host {

// What the model noticed about how the codec was driven
struct Es8388Events {
    uint32_t sequenceViolations = 0;  // clock/format registers written while the digital paths were running (user guide 10.1)
    uint32_t outputClicks = 0;        // output gain or mute changed by more than 6 dB while audio was playing
    uint32_t inputClicks = 0;         // input gain or mute changed by more than 6 dB while audio was captured
    uint32_t inputUnsettled = 0;      // ADC faded in before the input bias had settled
    uint32_t registerWrites = 0;
};

// Register-level behavioral model of the ES8388 as the shield uses it: register file, power/mute/clock state and the gains
// they imply. It does not process audio itself; the board model asks it what the converters are doing.
class Es8388Model {
public:
    static constexpr double kSilenceDb = -96.0;  // digital volume floor
    static constexpr double kInputSettleMs = 696.0;  // 1 % settling of the input bias after power-up (ngspice report)

    Es8388Model();

    // Register access over I2C
    bool write(uint8_t reg, uint8_t value);
    bool read(uint8_t reg, uint8_t& value) const;
    uint8_t reg(uint8_t r) const { return regs_[r]; }

    // Clock of the control plane in ms since power-up (the board model advances it)
    void setControlTimeMs(double ms) { nowMs_ = ms; }

    // Tells the model whether audio is currently flowing, so that gain steps can be judged audible or not
    void setSignalPresent(bool input, bool output) {
        inputPresent_ = input;
        outputPresent_ = output;
    }

    // MCLK = 256 x LRCK slave mode with 24-bit I2S: what the P4 provides
    bool clocksAndFormatsValid() const;
    bool analogReady() const;

    bool adcRunning(int ch) const;
    bool dacRunning(int ch) const;
    double pgaDb(int ch) const;
    double adcVolumeDb(int ch) const;
    double dacVolumeDb(int ch) const;
    double outputVolumeDb(int ch) const;

    const Es8388Events& events() const { return events_; }

private:
    bool digitalRunning() const;
    double adcGainDb() const;
    double outputGainDb() const;
    void judgeGainSteps(bool configWrite);

    std::array<uint8_t, device::es8388::kRegisterCount> regs_{};
    Es8388Events events_;
    double nowMs_ = 0.0;
    bool inputPresent_ = false;
    bool outputPresent_ = false;
    double lastAdcGainDb_ = kSilenceDb;
    double lastOutGainDb_ = kSilenceDb;
};

}  // namespace audionode::host
