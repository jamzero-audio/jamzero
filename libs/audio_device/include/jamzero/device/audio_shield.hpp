#pragma once

#include "jamzero/device/es8388.hpp"
#include "jamzero/device/platform.hpp"

namespace jamzero::device {

enum class InputMode { Instrument, Line };

struct AudioShieldConfig {
    Es8388Config codec;
    InputMode inputMode = InputMode::Line;  // the hardware boots in line mode (LINE_MODE is pulled up)
    uint32_t inputSettleMs = 700;           // the input bias settles to 1 % in 696 ms after power-up (ngspice report)
    uint32_t switchSettleMs = 5;            // analog switch and bias recovery after a mode change
    // Instrument mode adds this PGA gain and takes it back with the ADC's digital volume: the same level, 3 dB less of the
    // converter's own noise (measured on the board: -86.8 dBFS RMS at 0 dB, -85.7 at +9). +3 keeps a hot guitar's peaks
    // (-3 dBFS measured with a treble booster) under full scale; +6 and +9 clipped them.
    float instrumentPgaDb = 3.0f;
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
    // Line mode's PGA (instrument mode adds `instrumentPgaDb` on top)
    bool setInputGainDb(float db);
    bool setOutputVolumeDb(float db) { return codec_.setOutputVolumeDb(db); }
    bool setOutputMuted(bool muted) { return codec_.setDacMuted(muted); }

    // Applies the PGA and ADC volume of `mode` (the ADC must be muted: the level steps)
    bool applyInputGain(InputMode mode);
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
    float basePgaDb_ = 0.0f, baseAdcVolumeDb_ = 0.0f, instrumentPgaDb_ = 0.0f;
    bool running_ = false;
};

}  // namespace jamzero::device
