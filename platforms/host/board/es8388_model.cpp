#include "audionode/host/es8388_model.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::host {

namespace es = device::es8388;

namespace {
constexpr double kClickThresholdDb = 6.0;

bool isClockOrFormatRegister(uint8_t r) {
    return r == es::kMasterMode || r == es::kDacControl21 || r == es::kAdcControl4 || r == es::kAdcControl5 ||
           r == es::kDacControl1 || r == es::kDacControl2;
}

double digitalDb(uint8_t code) { return code >= es::kVolumeOff ? Es8388Model::kSilenceDb : -0.5 * code; }
}  // namespace

Es8388Model::Es8388Model() {
    // Approximate reset state: everything stopped, powered down and muted; the driver writes what it relies on
    regs_.fill(0x00);
    regs_[es::kControl1] = 0x06;
    regs_[es::kControl2] = 0x1C;
    regs_[es::kChipPower] = 0xC3;
    regs_[es::kAdcPower] = 0xFC;
    regs_[es::kDacPower] = 0xC0;
    regs_[es::kMasterMode] = 0x80;  // master until told otherwise
    regs_[es::kDacControl3] = 0x02;
}

bool Es8388Model::write(uint8_t r, uint8_t value) {
    if (r >= es::kRegisterCount) return false;
    ++events_.registerWrites;
    if (isClockOrFormatRegister(r) && digitalRunning()) ++events_.sequenceViolations;
    regs_[r] = value;
    judgeGainSteps(true);
    return true;
}

bool Es8388Model::read(uint8_t r, uint8_t& value) const {
    if (r >= es::kRegisterCount) return false;
    value = regs_[r];
    return true;
}

bool Es8388Model::digitalRunning() const {
    return (regs_[es::kChipPower] & 0xA0) == 0 || (regs_[es::kChipPower] & 0x50) == 0;
}

bool Es8388Model::analogReady() const { return (regs_[es::kControl1] & 0x04) != 0 && (regs_[es::kControl2] & 0x40) != 0; }

bool Es8388Model::clocksAndFormatsValid() const {
    if (regs_[es::kMasterMode] & 0x80) return false;                    // the codec would drive BCLK/LRCK against the P4
    if (!(regs_[es::kDacControl21] & 0x80)) return false;               // ADC and DAC must share LRCK
    if ((regs_[es::kAdcControl5] & 0x1F) != es::kRatio256) return false;
    if ((regs_[es::kDacControl2] & 0x1F) != es::kRatio256) return false;
    const uint8_t adcWl = (regs_[es::kAdcControl4] >> 2) & 0x07;
    const uint8_t dacWl = (regs_[es::kDacControl1] >> 3) & 0x07;
    const bool wordOk = (adcWl == 0 || adcWl == 4) && (dacWl == 0 || dacWl == 4);  // 24 or 32 bit
    const bool i2s = (regs_[es::kAdcControl4] & 0x03) == 0 && ((regs_[es::kDacControl1] >> 1) & 0x03) == 0;
    return wordOk && i2s;
}

bool Es8388Model::adcRunning(int ch) const {
    const uint8_t power = regs_[es::kAdcPower];
    const uint8_t adcBit = ch == 0 ? 0x20 : 0x10;
    const uint8_t inputBit = ch == 0 ? 0x80 : 0x40;
    return clocksAndFormatsValid() && analogReady() && (regs_[es::kChipPower] & 0xA0) == 0 && !(power & adcBit) && !(power & inputBit);
}

bool Es8388Model::dacRunning(int ch) const {
    const uint8_t power = regs_[es::kDacPower];
    const uint8_t dacBit = ch == 0 ? 0x80 : 0x40;
    const uint8_t outBit = ch == 0 ? 0x20 : 0x10;
    const uint8_t mixer = regs_[ch == 0 ? es::kLeftMixer : es::kRightMixer];
    return clocksAndFormatsValid() && analogReady() && (regs_[es::kChipPower] & 0x50) == 0 && !(power & dacBit) && (power & outBit) &&
           (mixer & 0x80) && !(regs_[es::kDacControl3] & es::kDacMuteBit);
}

double Es8388Model::pgaDb(int ch) const {
    const uint8_t code = ch == 0 ? (regs_[es::kAdcControl1] >> 4) : (regs_[es::kAdcControl1] & 0x0F);
    return 3.0 * std::min<uint8_t>(code, 8);
}

double Es8388Model::adcVolumeDb(int ch) const { return digitalDb(regs_[ch == 0 ? es::kAdcVolumeL : es::kAdcVolumeR]); }

double Es8388Model::dacVolumeDb(int ch) const { return digitalDb(regs_[ch == 0 ? es::kDacVolumeL : es::kDacVolumeR]); }

double Es8388Model::outputVolumeDb(int ch) const {
    const uint8_t code = std::min<uint8_t>(regs_[ch == 0 ? es::kLout1Volume : es::kRout1Volume] & 0x3F, 0x21);
    return -45.0 + 1.5 * code;
}

double Es8388Model::adcGainDb() const {
    const double volume = adcRunning(0) ? adcVolumeDb(0) : kSilenceDb;
    return volume + pgaDb(0);
}

double Es8388Model::outputGainDb() const {
    const double volume = dacRunning(0) ? dacVolumeDb(0) : kSilenceDb;
    return volume + outputVolumeDb(0);
}

void Es8388Model::judgeGainSteps(bool) {
    const double adc = adcGainDb();
    if (inputPresent_ && std::fabs(adc - lastAdcGainDb_) > kClickThresholdDb) ++events_.inputClicks;
    // The ADC becoming audible before the input bias settled records the settling as a thump
    if (adcRunning(0) && adcVolumeDb(0) > -80.0 && lastAdcGainDb_ - pgaDb(0) <= -80.0 && nowMs_ < kInputSettleMs) ++events_.inputUnsettled;
    lastAdcGainDb_ = adc;

    const double out = outputGainDb();
    if (outputPresent_ && std::fabs(out - lastOutGainDb_) > kClickThresholdDb) ++events_.outputClicks;
    lastOutGainDb_ = out;
}

}  // namespace audionode::host
