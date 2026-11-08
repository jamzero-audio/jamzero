#pragma once

#include "audionode/device/es8388.hpp"
#include "audionode/device/platform.hpp"

namespace audionode::device {

enum class InputMode { Instrument, Line };

struct AudioShieldConfig {
    Es8388Config codec;
    InputMode inputMode = InputMode::Line;  // the hardware boots in line mode (LINE_MODE is pulled up)
    uint32_t inputSettleMs = 700;           // the input bias settles to 1 % in 696 ms after power-up (ngspice report)
    uint32_t switchSettleMs = 5;            // analog switch and bias recovery after a mode change
};

// The audio shield as the firmware uses it: codec + input mode pin, with safe startup and click-free changes.
// All calls belong to the control task; none may run from the audio thread.
class AudioShield {
public:
    AudioShield(II2cBus& bus, IBoardPins& pins, IDelay& delay) : codec_(bus, delay), pins_(pins), delay_(delay) {}

    // Brings the codec up silent, waits for the input bias, then fades the converters in; false if the codec does not answer
    bool begin(const AudioShieldConfig& config);

    // Changes the input mode; the ADC is faded out around the 16 dB level jump of the attenuator
    bool setInputMode(InputMode mode);
    bool setInputGainDb(float db) { return codec_.setAdcPgaDb(db); }
    bool setOutputVolumeDb(float db) { return codec_.setOutputVolumeDb(db); }
    bool setOutputMuted(bool muted) { return codec_.setDacMuted(muted); }

    // Fades out and powers the codec down
    void shutdown();

    InputMode inputMode() const { return mode_; }
    bool running() const { return running_; }
    Es8388& codec() { return codec_; }

private:
    Es8388 codec_;
    IBoardPins& pins_;
    IDelay& delay_;
    InputMode mode_ = InputMode::Line;
    uint32_t switchSettleMs_ = 5;
    bool running_ = false;
};

}  // namespace audionode::device
