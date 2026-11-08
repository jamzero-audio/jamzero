#include "audionode/device/audio_shield.hpp"

namespace audionode::device {

bool AudioShield::begin(const AudioShieldConfig& config) {
    running_ = false;
    mode_ = config.inputMode;
    pins_.setLineMode(mode_ == InputMode::Line);
    if (!codec_.begin(config.codec) || !codec_.verify()) return false;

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
    delay_.delayMs(switchSettleMs_);
    ok &= codec_.setAdcMuted(false);
    return ok;
}

void AudioShield::shutdown() {
    codec_.powerDown();
    running_ = false;
}

}  // namespace audionode::device
