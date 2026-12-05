#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "jamzero/device/i2s_port.hpp"
#include "jamzero/device/platform.hpp"

// Opaque driver handles, so that this header does not pull the IDF driver headers into every file
struct i2c_master_bus_t;
struct i2c_master_dev_t;
struct i2s_channel_obj_t;

namespace jamzero::esp {

// Header pins used by the audio shield on the Waveshare ESP32-P4-ETH (GPIO9-13 belong to the onboard ES8311)
struct ShieldPins {
    static constexpr int kSda = 7;
    static constexpr int kScl = 8;
    static constexpr int kMclk = 14;
    static constexpr int kBclk = 15;
    static constexpr int kWs = 16;
    static constexpr int kDout = 17;  // P4 transmit to the codec DAC (DSDIN)
    static constexpr int kDin = 18;   // P4 receive from the codec ADC (ASDOUT)
    static constexpr int kLineMode = 20;
};

// I2C master on port 0 (shared with the onboard ES8311 and the touch controller); pull-ups are on the dev board
class EspI2cBus final : public device::II2cBus {
public:
    ~EspI2cBus() override;
    bool init(std::string* error);
    bool writeRegister(uint8_t address, uint8_t reg, uint8_t value) override;
    bool readRegister(uint8_t address, uint8_t reg, uint8_t& value) override;
    // Whether a device acknowledges this address (an I2C scan)
    bool probe(uint8_t address);
    // Writes `tx`, then reads `rxBytes` into `rx` when rxBytes > 0 (devices with 16-bit registers, such as the touch controller)
    bool transfer(uint8_t address, const uint8_t* tx, size_t txBytes, uint8_t* rx, size_t rxBytes);

private:
    i2c_master_dev_t* device(uint8_t address);

    i2c_master_bus_t* bus_ = nullptr;
    struct Slot {
        uint8_t address = 0;
        i2c_master_dev_t* handle = nullptr;
    } slots_[4];  // the codec, the display MCU, the touch controller
};

// LINE_MODE GPIO: boots high (line input), like the pull-up on the shield
class EspBoardPins final : public device::IBoardPins {
public:
    bool init();
    void setLineMode(bool line) override;
};

// FreeRTOS delay for the control task
class EspDelay final : public device::IDelay {
public:
    void delayMs(uint32_t ms) override;
};

// Full-duplex I2S master (MCLK = 256 x fs): stereo, 48 kHz, 32-bit slots, Philips format, DMA blocks of 64 frames.
// Needs the real shield: the emulator has no I2S peripheral.
class EspI2sPort final : public device::II2sPort {
public:
    explicit EspI2sPort(uint32_t sampleRate = 48000, uint32_t blockFrames = 64) : sampleRate_(sampleRate), blockFrames_(blockFrames) {}
    ~EspI2sPort() override;

    bool start() override;
    void stop() override;
    bool read(int32_t* interleaved, uint32_t frames) noexcept override;
    bool write(const int32_t* interleaved, uint32_t frames) noexcept override;
    device::I2sStats stats() const noexcept override;

    // Called from the driver's ISR callback
    void noteRxOverrun() noexcept { rxOverruns_.fetch_add(1, std::memory_order_relaxed); }
    void noteTxUnderrun() noexcept { txUnderruns_.fetch_add(1, std::memory_order_relaxed); }
    // DMA buffers of one block each, in each direction (before start): the output queue holds up to this many blocks, and
    // the audio task may be late by about one block less before the output plays silence
    void setDmaBuffers(uint32_t count) { dmaBuffers_ = count; }

private:
    uint32_t sampleRate_;
    uint32_t blockFrames_;
    uint32_t dmaBuffers_ = 2;  // 4 gave 5.80 ms from output to input through a cable, 2 gives 3.15 ms (loopback probe)
    i2s_channel_obj_t* tx_ = nullptr;
    i2s_channel_obj_t* rx_ = nullptr;
    bool running_ = false;
    std::atomic<uint64_t> framesRead_{0};
    std::atomic<uint64_t> framesWritten_{0};
    std::atomic<uint64_t> rxOverruns_{0};
    std::atomic<uint64_t> writeTimeouts_{0};
    std::atomic<uint64_t> txUnderruns_{0};
};

}  // namespace jamzero::esp
