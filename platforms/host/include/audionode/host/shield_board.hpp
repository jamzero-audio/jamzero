#pragma once

#include <cstdint>
#include <vector>

#include "audionode/audio_io.hpp"
#include "audionode/device/i2s_port.hpp"
#include "audionode/device/platform.hpp"
#include "audionode/host/es8388_model.hpp"
#include "audionode/host/shield_analog.hpp"

namespace audionode::host {

struct ShieldBoardConfig {
    uint32_t sampleRate = 48000;
    uint32_t blockFrames = 64;
    uint64_t seed = 1;
    double sourcePeakVolts = 1.0;  // a sample of 1.0 from the jack source is this voltage at the jack tip
    double loadOhms = 32.0;        // headphones on the output jack (0 = open)
    uint32_t jackChannels = 2;     // 1 = a TS plug: the ring channel carries nothing
    // ADC and DAC group delay: ASSUMED placeholders until the codec latency is measured on the board (M6); not datasheet values
    uint32_t adcDelayFrames = 16;
    uint32_t dacDelayFrames = 16;
    uint32_t dmaFrames = 0;  // I2S DMA buffering per direction; 0 = one block
    bool noise = true;
    bool codecPresent = true;  // false: nothing answers on the I2C bus
    ShieldAnalogParams analog;
};

struct ShieldStats {
    uint64_t framesIn = 0;
    uint64_t framesOut = 0;
    uint64_t adcClippedFrames = 0;     // frames where the ADC reached full scale
    uint64_t driverClippedFrames = 0;  // frames where the headphone driver clipped
    uint32_t lineModeSwitches = 0;
    uint32_t audibleModeSteps = 0;     // input mode changed while the ADC was audible and carrying signal
    float inputPeakVolts = 0.0f;       // at the ADC pin
    float outputPeakVolts = 0.0f;      // across the load
};

// Behavioral model of the audio shield seen from the ESP32-P4 pins: an I2C bus with the ES8388, the LINE_MODE GPIO and a
// full-duplex I2S port. The jack input is pulled from an IAudioInput (1.0 = sourcePeakVolts) and the analog output across the
// load is delivered to an IAudioOutput, scaled to the DAC full scale. The same firmware code drives it as the real board.
class ShieldBoard {
public:
    ShieldBoard(const ShieldBoardConfig& config, IAudioInput& jack, IAudioOutput* analogOut);
    ~ShieldBoard();

    ShieldBoard(const ShieldBoard&) = delete;
    ShieldBoard& operator=(const ShieldBoard&) = delete;

    device::II2cBus& i2c() { return i2c_; }
    device::IBoardPins& pins() { return pins_; }
    device::IDelay& delay() { return delay_; }
    device::II2sPort& i2s() { return i2s_; }
    const device::II2sPort& i2s_const() const { return i2s_; }

    Es8388Model& codec() { return codec_; }
    const Es8388Model& codec() const { return codec_; }
    const ShieldStats& stats() const { return stats_; }
    const ShieldBoardConfig& config() const { return config_; }
    double controlTimeMs() const { return controlMs_; }
    bool lineMode() const { return left_.lineMode(); }

    // Jack-to-jack latency of the digital path: ADC + DAC group delay and the DMA buffering of both directions
    uint32_t latencyFrames() const { return config_.adcDelayFrames + config_.dacDelayFrames + 2 * dmaFrames_; }

    // Voltage gain jack tip to ADC pin at the current input mode (1 kHz), and driver to load at the current load
    double inputGainDb() const;
    double outputDividerDb() const;

private:
    class FrameDelay {
    public:
        void resize(size_t frames) { buf_.assign(frames, 0.0); pos_ = 0; }
        double process(double x) {
            if (buf_.empty()) return x;
            const double y = buf_[pos_];
            buf_[pos_] = x;
            pos_ = (pos_ + 1) % buf_.size();
            return y;
        }

    private:
        std::vector<double> buf_;
        size_t pos_ = 0;
    };

    class I2c final : public device::II2cBus {
    public:
        explicit I2c(ShieldBoard& b) : b_(b) {}
        bool writeRegister(uint8_t address, uint8_t reg, uint8_t value) override;
        bool readRegister(uint8_t address, uint8_t reg, uint8_t& value) override;

    private:
        ShieldBoard& b_;
    };

    class Pins final : public device::IBoardPins {
    public:
        explicit Pins(ShieldBoard& b) : b_(b) {}
        void setLineMode(bool line) override;

    private:
        ShieldBoard& b_;
    };

    class Delay final : public device::IDelay {
    public:
        explicit Delay(ShieldBoard& b) : b_(b) {}
        void delayMs(uint32_t ms) override;

    private:
        ShieldBoard& b_;
    };

    class I2s final : public device::II2sPort {
    public:
        explicit I2s(ShieldBoard& b) : b_(b) {}
        bool start() override;
        void stop() override { running_ = false; }
        bool read(int32_t* interleaved, uint32_t frames) noexcept override;
        bool write(const int32_t* interleaved, uint32_t frames) noexcept override;
        device::I2sStats stats() const noexcept override { return stats_; }

    private:
        ShieldBoard& b_;
        device::I2sStats stats_;
        bool running_ = false;
    };

    ShieldBoardConfig config_;
    IAudioInput& jack_;
    IAudioOutput* analogOut_;
    uint32_t dmaFrames_;

    Es8388Model codec_;
    InputStage left_;
    InputStage right_;
    OutputStage outLeft_;
    OutputStage outRight_;
    NoiseSource adcNoiseL_;
    NoiseSource adcNoiseR_;
    FrameDelay adcDelay_[2];
    FrameDelay dacDelay_[2];
    double controlMs_ = 0.0;
    ShieldStats stats_;

    // Scratch for the jack block and the analog output block (one block each)
    std::vector<float> jackStorage_[2];
    std::vector<float> outStorage_[2];

    I2c i2c_{*this};
    Pins pins_{*this};
    Delay delay_{*this};
    I2s i2s_{*this};
};

}  // namespace audionode::host
