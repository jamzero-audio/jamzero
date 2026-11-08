#pragma once

#include <cstdint>

namespace audionode::device {

// I2C master as the codec driver sees it (7-bit device address, 8-bit register)
class II2cBus {
public:
    virtual ~II2cBus() = default;
    virtual bool writeRegister(uint8_t address, uint8_t reg, uint8_t value) = 0;
    virtual bool readRegister(uint8_t address, uint8_t reg, uint8_t& value) = 0;
};

// Control lines of the shield that are plain GPIOs
class IBoardPins {
public:
    virtual ~IBoardPins() = default;
    // LINE_MODE (GPIO20): true = line input through the -16.3 dB attenuator, false = instrument input
    virtual void setLineMode(bool line) = 0;
};

// Blocking delay for control-plane sequences (never called from the audio thread)
class IDelay {
public:
    virtual ~IDelay() = default;
    virtual void delayMs(uint32_t ms) = 0;
};

}  // namespace audionode::device
