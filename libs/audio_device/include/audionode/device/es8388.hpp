#pragma once

#include <cstdint>

#include "audionode/device/platform.hpp"

namespace audionode::device {

// ES8388 register map (names follow the ES8388 user guide; values of the startup sequence come from its section 10)
namespace es8388 {
constexpr uint8_t kAddress = 0x10;  // CE pin low on the shield (the onboard ES8311 is at 0x18)

constexpr uint8_t kControl1 = 0x00;
constexpr uint8_t kControl2 = 0x01;
constexpr uint8_t kChipPower = 0x02;
constexpr uint8_t kAdcPower = 0x03;
constexpr uint8_t kDacPower = 0x04;
constexpr uint8_t kMasterMode = 0x08;
constexpr uint8_t kAdcControl1 = 0x09;  // PGA gain, left in the high nibble
constexpr uint8_t kAdcControl2 = 0x0A;  // input select
constexpr uint8_t kAdcControl4 = 0x0C;  // format and word length
constexpr uint8_t kAdcControl5 = 0x0D;  // MCLK/LRCK ratio
constexpr uint8_t kAdcVolumeL = 0x10;
constexpr uint8_t kAdcVolumeR = 0x11;
constexpr uint8_t kDacControl1 = 0x17;  // format and word length
constexpr uint8_t kDacControl2 = 0x18;  // MCLK/LRCK ratio
constexpr uint8_t kDacControl3 = 0x19;  // DAC mute is bit 2
constexpr uint8_t kDacVolumeL = 0x1A;
constexpr uint8_t kDacVolumeR = 0x1B;
constexpr uint8_t kDacMixerSelect = 0x26;
constexpr uint8_t kLeftMixer = 0x27;  // LD2LO is bit 7
constexpr uint8_t kLeftMixerGain = 0x28;
constexpr uint8_t kRightMixerGain = 0x29;
constexpr uint8_t kRightMixer = 0x2A;  // RD2RO is bit 7
constexpr uint8_t kDacControl21 = 0x2B;  // same LRCK for ADC and DAC
constexpr uint8_t kLout1Volume = 0x2E;
constexpr uint8_t kRout1Volume = 0x2F;
constexpr uint8_t kLout2Volume = 0x30;
constexpr uint8_t kRout2Volume = 0x31;
constexpr uint8_t kRegisterCount = 0x35;

constexpr uint8_t kChipStopped = 0xF3;  // state machine, DLL and digital blocks stopped: clocks/formats may change
constexpr uint8_t kChipRunning = 0x00;  // ADC and DAC digital paths running
constexpr uint8_t kDacMuteBit = 0x04;
constexpr uint8_t kRatio256 = 0x02;  // MCLK = 256 x LRCK
constexpr uint8_t kVolumeOff = 0xC0;  // digital volume register: -96 dB
}  // namespace es8388

struct Es8388Config {
    uint8_t address = es8388::kAddress;
    float adcPgaDb = 0.0f;       // analog gain before the ADC, 0..24 dB in 3 dB steps
    float adcVolumeDb = 0.0f;    // digital ADC volume, -96..0 dB
    float dacVolumeDb = 0.0f;    // digital DAC volume, -96..0 dB
    float outputVolumeDb = 0.0f; // LOUT1/ROUT1 driver, -45..+4.5 dB in 1.5 dB steps
};

// Driver of the ES8388 on the audio shield: I2S slave, 256 x fs, 24-bit I2S, LIN1/RIN1 in, LOUT1/ROUT1 out.
// Everything runs on the control task; all gain changes are ramped so that nothing clicks.
class Es8388 {
public:
    Es8388(II2cBus& bus, IDelay& delay, uint8_t address = es8388::kAddress) : bus_(bus), delay_(delay), address_(address) {}

    // Startup sequence of the user guide; returns with the ADC and the DAC silent (volumes at -96 dB, DAC muted)
    bool begin(const Es8388Config& config);

    // Reads back the registers that set clocks and formats and compares them with what begin() wrote
    bool verify();

    // Ramps the digital volumes from silence to the configured level / back to silence
    bool unmute();
    bool mute();
    bool setDacMuted(bool muted);
    bool setAdcMuted(bool muted);

    // Gain controls (values are clamped to the register range and rounded to the register step)
    bool setAdcPgaDb(float db);
    bool setAdcVolumeDb(float db);  // ramped
    bool setDacVolumeDb(float db);  // ramped
    bool setOutputVolumeDb(float db);  // ramped

    // Mutes, stops the digital paths, then powers down the converters and the output drivers
    bool powerDown();

    bool adcAudible() const { return adcOn_; }
    bool dacAudible() const { return dacOn_; }

    // Register encodings, exposed for the tests
    static uint8_t pgaCode(float db);
    static uint8_t digitalVolumeCode(float db);
    static uint8_t outputVolumeCode(float db);

private:
    bool write(uint8_t reg, uint8_t value) { return bus_.writeRegister(address_, reg, value); }
    bool rampDigital(uint8_t regL, uint8_t regR, uint8_t& currentCode, uint8_t targetCode, bool audible);
    bool rampOutput(uint8_t targetCode);

    II2cBus& bus_;
    IDelay& delay_;
    uint8_t address_;
    Es8388Config config_;
    uint8_t adcCode_ = es8388::kVolumeOff;
    uint8_t dacCode_ = es8388::kVolumeOff;
    uint8_t outCode_ = 0;
    uint8_t pgaCode_ = 0;
    bool adcOn_ = false;
    bool dacOn_ = false;
    bool started_ = false;
};

}  // namespace audionode::device
