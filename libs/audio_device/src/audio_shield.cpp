#include "jamzero/device/audio_shield.hpp"

namespace jamzero::device {

bool AudioShield::begin(const AudioShieldConfig& config) {
    running_ = false;
    mode_ = config.inputMode;
    basePgaDb_ = config.codec.adcPgaDb;
    baseAdcVolumeDb_ = config.codec.adcVolumeDb;
    instrumentPgaDb_ = config.instrumentPgaDb;
    pins_.setLineMode(mode_ == InputMode::Line);
    if (!codec_.begin(config.codec) || !codec_.verify()) return false;
    if (!applyInputGain(mode_)) return false;  // the ADC is still silent here

    // The converters stay silent until the input bias has settled, otherwise its slow settling is recorded
    delay_.delayMs(config.inputSettleMs);
    running_ = codec_.unmute();
    switchSettleMs_ = config.switchSettleMs;
    return running_;
}

bool AudioShield::setInputMode(InputMode mode) {
    if (!running_) return false;
    if (mode == mode_) return true;
    bool ok = codec_.setAdcMuted(true);
    pins_.setLineMode(mode == InputMode::Line);
    mode_ = mode;
    ok &= applyInputGain(mode);
    delay_.delayMs(switchSettleMs_);
    ok &= codec_.setAdcMuted(false);
    return ok;
}

bool AudioShield::applyInputGain(InputMode mode) {
    const float extra = mode == InputMode::Instrument ? instrumentPgaDb_ : 0.0f;
    bool ok = codec_.setAdcPgaDb(basePgaDb_ + extra);
    ok &= codec_.setAdcVolumeDb(baseAdcVolumeDb_ - extra);
    return ok;
}

bool AudioShield::setInputGainDb(float db) {
    basePgaDb_ = db;
    return codec_.setAdcPgaDb(db + (mode_ == InputMode::Instrument ? instrumentPgaDb_ : 0.0f));
}

void AudioShield::shutdown() {
    codec_.powerDown();
    running_ = false;
}

}  // namespace jamzero::device
