#include "audionode/host/shield_board.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::host {

namespace es = device::es8388;

namespace {
constexpr double kFullScale24 = 8388607.0;

double dbToGain(double db) { return std::pow(10.0, db / 20.0); }
}  // namespace

ShieldBoard::ShieldBoard(const ShieldBoardConfig& config, IAudioInput& jack, IAudioOutput* analogOut)
    : config_(config),
      jack_(jack),
      analogOut_(analogOut),
      dmaFrames_(config.dmaFrames ? config.dmaFrames : config.blockFrames),
      left_(config.analog, config.sampleRate, config.seed * 4 + 1),
      right_(config.analog, config.sampleRate, config.seed * 4 + 2),
      outLeft_(config.analog, config.sampleRate, config.loadOhms),
      outRight_(config.analog, config.sampleRate, config.loadOhms),
      adcNoiseL_(config.seed * 4 + 3),
      adcNoiseR_(config.seed * 4 + 4) {
    for (int c = 0; c < 2; ++c) {
        adcDelay_[c].resize(config.adcDelayFrames + dmaFrames_);
        dacDelay_[c].resize(config.dacDelayFrames + dmaFrames_);
        jackStorage_[c].assign(config.blockFrames, 0.0f);
        outStorage_[c].assign(config.blockFrames, 0.0f);
    }
}

ShieldBoard::~ShieldBoard() = default;

double ShieldBoard::inputGainDb() const {
    return left_.lineMode() ? config_.analog.lineGainDb : config_.analog.instrumentGainDb;
}

double ShieldBoard::outputDividerDb() const { return 20.0 * std::log10(outLeft_.divider()); }

bool ShieldBoard::I2c::writeRegister(uint8_t address, uint8_t reg, uint8_t value) {
    if (!b_.config_.codecPresent || address != es::kAddress) return false;
    return b_.codec_.write(reg, value);
}

bool ShieldBoard::I2c::readRegister(uint8_t address, uint8_t reg, uint8_t& value) {
    if (!b_.config_.codecPresent || address != es::kAddress) return false;
    return b_.codec_.read(reg, value);
}

void ShieldBoard::Pins::setLineMode(bool line) {
    if (line == b_.left_.lineMode()) return;
    ++b_.stats_.lineModeSwitches;
    // Switching while the converter is audible puts the 16 dB attenuator step into the recording
    const Es8388Model& c = b_.codec_;
    if (c.adcRunning(0) && c.adcVolumeDb(0) > -80.0 && b_.stats_.inputPeakVolts > 1e-4f) ++b_.stats_.audibleModeSteps;
    b_.left_.setLineMode(line);
    b_.right_.setLineMode(line);
    b_.stats_.inputPeakVolts = 0.0f;
}

void ShieldBoard::Delay::delayMs(uint32_t ms) {
    b_.controlMs_ += ms;
    b_.codec_.setControlTimeMs(b_.controlMs_);
}

bool ShieldBoard::I2s::start() {
    running_ = true;
    return true;
}

bool ShieldBoard::I2s::read(int32_t* out, uint32_t frames) noexcept {
    ShieldBoard& b = b_;
    if (!running_ || frames > b.config_.blockFrames) return false;
    float* ptrs[2] = {b.jackStorage_[0].data(), b.jackStorage_[1].data()};
    AudioBlock block;
    block.channels = ptrs;
    block.channelCount = 2;
    block.frames = frames;
    b.jack_.read(block);
    if (b.config_.jackChannels < 2) std::fill(ptrs[1], ptrs[1] + frames, 0.0f);

    const ShieldAnalogParams& p = b.config_.analog;
    InputStage* stage[2] = {&b.left_, &b.right_};
    NoiseSource* adcNoise[2] = {&b.adcNoiseL_, &b.adcNoiseR_};
    double pgaGain[2], volume[2];
    bool running[2];
    for (int c = 0; c < 2; ++c) {
        running[c] = b.codec_.adcRunning(c);
        pgaGain[c] = dbToGain(b.codec_.pgaDb(c));
        volume[c] = b.codec_.adcVolumeDb(c) <= Es8388Model::kSilenceDb ? 0.0 : dbToGain(b.codec_.adcVolumeDb(c));
    }

    double peakPin = 0.0;
    for (uint32_t i = 0; i < frames; ++i) {
        for (int c = 0; c < 2; ++c) {
            const double pin = stage[c]->process(static_cast<double>(ptrs[c][i]) * b.config_.sourcePeakVolts);
            peakPin = std::max(peakPin, std::fabs(pin));
            double code = 0.0;
            if (running[c]) {
                const double noise = b.config_.noise ? adcNoise[c]->next(p.adcNoiseVrms) : 0.0;
                double x = (pin * pgaGain[c] + noise) / p.adcFullScaleVolts;
                if (std::fabs(x) >= 1.0) {
                    ++b.stats_.adcClippedFrames;
                    x = std::clamp(x, -1.0, 1.0);
                }
                code = x * volume[c];
            }
            code = b.adcDelay_[c].process(code);
            out[i * 2 + c] = static_cast<int32_t>(std::lround(code * kFullScale24)) * 256;
        }
    }
    b.stats_.inputPeakVolts = static_cast<float>(peakPin);
    b.stats_.framesIn += frames;
    stats_.framesRead += frames;
    b.codec_.setSignalPresent(peakPin > 1e-4, b.stats_.outputPeakVolts > 1e-4f);
    return true;
}

bool ShieldBoard::I2s::write(const int32_t* in, uint32_t frames) noexcept {
    ShieldBoard& b = b_;
    if (!running_ || frames > b.config_.blockFrames) return false;
    const ShieldAnalogParams& p = b.config_.analog;
    OutputStage* stage[2] = {&b.outLeft_, &b.outRight_};
    double digital[2], driver[2];
    bool running[2];
    for (int c = 0; c < 2; ++c) {
        running[c] = b.codec_.dacRunning(c);
        digital[c] = b.codec_.dacVolumeDb(c) <= Es8388Model::kSilenceDb ? 0.0 : dbToGain(b.codec_.dacVolumeDb(c));
        driver[c] = dbToGain(b.codec_.outputVolumeDb(c));
    }

    double peak = 0.0;
    for (uint32_t i = 0; i < frames; ++i) {
        for (int c = 0; c < 2; ++c) {
            double code = running[c] ? (static_cast<double>(in[i * 2 + c] >> 8) / kFullScale24) * digital[c] : 0.0;
            code = b.dacDelay_[c].process(code);
            const double drive = code * p.dacFullScaleVolts * driver[c];
            if (std::fabs(drive) > p.outputClipVolts) ++b.stats_.driverClippedFrames;
            const double load = stage[c]->process(drive);
            peak = std::max(peak, std::fabs(load));
            b.outStorage_[c][i] = static_cast<float>(load / p.dacFullScaleVolts);
        }
    }
    b.stats_.outputPeakVolts = static_cast<float>(peak);
    b.stats_.framesOut += frames;
    stats_.framesWritten += frames;
    b.codec_.setSignalPresent(b.stats_.inputPeakVolts > 1e-4f, peak > 1e-4);

    if (b.analogOut_) {
        const float* ptrs[2] = {b.outStorage_[0].data(), b.outStorage_[1].data()};
        b.analogOut_->write(ConstAudioBlock(ptrs, 2, frames));
    }
    return true;
}

}  // namespace audionode::host
