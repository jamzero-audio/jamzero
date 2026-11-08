#include "audionode/device/es8388.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::device {

namespace {
constexpr uint8_t kDacControl3Unmuted = 0x32;  // user guide, "DAC unmute"
constexpr uint8_t kDacControl3Muted = kDacControl3Unmuted | es8388::kDacMuteBit;
constexpr uint8_t kRampStepCodes = 6;  // digital volume step per write while ramping: 3 dB
constexpr uint32_t kRampStepMs = 1;
}  // namespace

uint8_t Es8388::pgaCode(float db) {
    return static_cast<uint8_t>(std::lround(std::clamp(db, 0.0f, 24.0f) / 3.0f));
}

uint8_t Es8388::digitalVolumeCode(float db) {
    if (db <= -96.0f) return es8388::kVolumeOff;
    if (db >= 0.0f) return 0;
    return static_cast<uint8_t>(std::lround(-db * 2.0f));
}

uint8_t Es8388::outputVolumeCode(float db) {
    return static_cast<uint8_t>(std::lround((std::clamp(db, -45.0f, 4.5f) + 45.0f) / 1.5f));
}

bool Es8388::begin(const Es8388Config& config) {
    using namespace es8388;
    config_ = config;
    started_ = false;
    adcOn_ = dacOn_ = false;
    adcCode_ = dacCode_ = kVolumeOff;
    pgaCode_ = pgaCode(config.adcPgaDb);
    outCode_ = outputVolumeCode(config.outputVolumeDb);

    bool ok = true;
    // Silence first: DAC muted and at -96 dB before anything else moves
    ok &= write(kDacControl3, kDacControl3Muted);
    ok &= write(kDacVolumeL, kVolumeOff);
    ok &= write(kDacVolumeR, kVolumeOff);

    // Configuration with the digital paths stopped (user guide sequence, section 10.1)
    ok &= write(kChipPower, kChipStopped);
    ok &= write(kMasterMode, 0x00);  // I2S slave: the ESP32-P4 generates MCLK, BCLK and LRCK
    ok &= write(kDacControl21, 0x80);  // ADC and DAC share LRCK
    ok &= write(kControl1, 0x05);
    ok &= write(kControl2, 0x40);
    ok &= write(kAdcPower, 0x00);  // ADC and LIN/RIN powered
    ok &= write(kAdcControl1, static_cast<uint8_t>((pgaCode_ << 4) | pgaCode_));
    ok &= write(kAdcControl2, 0x00);  // LIN1/RIN1, single ended
    ok &= write(kAdcControl4, 0x00);  // I2S, 24 bit
    ok &= write(kAdcControl5, kRatio256);
    ok &= write(kAdcVolumeL, kVolumeOff);
    ok &= write(kAdcVolumeR, kVolumeOff);
    ok &= write(0x0F, 0x30);  // ADC unmute value of the guide; the volume registers keep it silent
    ok &= write(kDacPower, 0x30);  // both DACs and LOUT1/ROUT1 (LOUT2/ROUT2 are not wired on the shield)
    ok &= write(kDacControl1, 0x00);  // I2S, 24 bit
    ok &= write(kDacControl2, kRatio256);
    ok &= write(kDacMixerSelect, 0x00);
    ok &= write(kLeftMixer, 0xB8);  // DAC to output only: the analog input is not mixed into the headphones
    ok &= write(kLeftMixerGain, 0x38);
    ok &= write(kRightMixerGain, 0x38);
    ok &= write(kRightMixer, 0xB8);
    ok &= write(kLout1Volume, outCode_);
    ok &= write(kRout1Volume, outCode_);
    ok &= write(kLout2Volume, 0x00);
    ok &= write(kRout2Volume, 0x00);
    ok &= write(kChipPower, kChipRunning);  // start the state machine and the digital blocks
    started_ = ok;
    return ok;
}

bool Es8388::verify() {
    using namespace es8388;
    struct Expect {
        uint8_t reg;
        uint8_t value;
    };
    const Expect expected[] = {{kMasterMode, 0x00},  {kDacControl21, 0x80}, {kAdcControl4, 0x00},
                               {kAdcControl5, kRatio256}, {kDacControl1, 0x00}, {kDacControl2, kRatio256}};
    for (const auto& e : expected) {
        uint8_t value = 0;
        if (!bus_.readRegister(address_, e.reg, value) || value != e.value) return false;
    }
    return true;
}

bool Es8388::rampDigital(uint8_t regL, uint8_t regR, uint8_t& currentCode, uint8_t targetCode, bool audible) {
    bool ok = true;
    while (currentCode != targetCode) {
        // Codes grow towards silence: step towards the target in at most 3 dB
        if (currentCode > targetCode) currentCode = static_cast<uint8_t>(std::max<int>(targetCode, currentCode - kRampStepCodes));
        else currentCode = static_cast<uint8_t>(std::min<int>(targetCode, currentCode + kRampStepCodes));
        ok &= write(regL, currentCode);
        ok &= write(regR, currentCode);
        if (audible) delay_.delayMs(kRampStepMs);
    }
    return ok;
}

bool Es8388::rampOutput(uint8_t targetCode) {
    bool ok = true;
    const uint8_t stepCodes = 2;  // 3 dB
    if (!dacOn_) outCode_ = targetCode;  // nothing is heard: jump
    ok &= write(es8388::kLout1Volume, outCode_);
    ok &= write(es8388::kRout1Volume, outCode_);
    while (outCode_ != targetCode) {
        if (outCode_ < targetCode) outCode_ = static_cast<uint8_t>(std::min<int>(targetCode, outCode_ + stepCodes));
        else outCode_ = static_cast<uint8_t>(std::max<int>(targetCode, outCode_ - stepCodes));
        ok &= write(es8388::kLout1Volume, outCode_);
        ok &= write(es8388::kRout1Volume, outCode_);
        if (dacOn_) delay_.delayMs(kRampStepMs);
    }
    return ok;
}

bool Es8388::setDacMuted(bool muted) {
    if (!started_) return false;
    bool ok = true;
    if (muted) {
        ok &= rampDigital(es8388::kDacVolumeL, es8388::kDacVolumeR, dacCode_, es8388::kVolumeOff, dacOn_);
        dacOn_ = false;
        ok &= write(es8388::kDacControl3, kDacControl3Muted);
    } else {
        ok &= write(es8388::kDacControl3, kDacControl3Unmuted);  // DAC volume is still at -96 dB, nothing is heard yet
        dacOn_ = true;
        ok &= rampDigital(es8388::kDacVolumeL, es8388::kDacVolumeR, dacCode_, digitalVolumeCode(config_.dacVolumeDb), true);
    }
    return ok;
}

bool Es8388::setAdcMuted(bool muted) {
    if (!started_) return false;
    const bool wasOn = adcOn_;
    adcOn_ = !muted;
    return rampDigital(es8388::kAdcVolumeL, es8388::kAdcVolumeR, adcCode_,
                       muted ? es8388::kVolumeOff : digitalVolumeCode(config_.adcVolumeDb), muted ? wasOn : true);
}

bool Es8388::unmute() {
    bool ok = setDacMuted(false);
    ok &= setAdcMuted(false);
    return ok;
}

bool Es8388::mute() {
    bool ok = setDacMuted(true);
    ok &= setAdcMuted(true);
    return ok;
}

bool Es8388::setAdcPgaDb(float db) {
    if (!started_) return false;
    const uint8_t target = pgaCode(db);
    bool ok = true;
    // One 3 dB register step at a time so the level never jumps
    if (!adcOn_) pgaCode_ = target;
    ok &= write(es8388::kAdcControl1, static_cast<uint8_t>((pgaCode_ << 4) | pgaCode_));
    while (pgaCode_ != target) {
        pgaCode_ = static_cast<uint8_t>(pgaCode_ < target ? pgaCode_ + 1 : pgaCode_ - 1);
        ok &= write(es8388::kAdcControl1, static_cast<uint8_t>((pgaCode_ << 4) | pgaCode_));
        if (adcOn_) delay_.delayMs(kRampStepMs);
    }
    config_.adcPgaDb = db;
    return ok;
}

bool Es8388::setAdcVolumeDb(float db) {
    if (!started_) return false;
    config_.adcVolumeDb = db;
    if (!adcOn_) return true;
    return rampDigital(es8388::kAdcVolumeL, es8388::kAdcVolumeR, adcCode_, digitalVolumeCode(db), true);
}

bool Es8388::setDacVolumeDb(float db) {
    if (!started_) return false;
    config_.dacVolumeDb = db;
    if (!dacOn_) return true;
    return rampDigital(es8388::kDacVolumeL, es8388::kDacVolumeR, dacCode_, digitalVolumeCode(db), true);
}

bool Es8388::setOutputVolumeDb(float db) {
    if (!started_) return false;
    config_.outputVolumeDb = db;
    return rampOutput(outputVolumeCode(db));
}

bool Es8388::powerDown() {
    if (!started_) return true;
    bool ok = mute();
    ok &= write(es8388::kChipPower, es8388::kChipStopped);
    ok &= write(es8388::kDacPower, 0xC0);  // DACs and output drivers off
    ok &= write(es8388::kAdcPower, 0xFF);  // ADC and inputs off
    started_ = false;
    return ok;
}

}  // namespace audionode::device
