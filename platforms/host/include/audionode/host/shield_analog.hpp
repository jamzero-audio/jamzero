#pragma once

#include <cstdint>

namespace audionode::host {

// Numbers measured on the shield by the ngspice simulation of the routed board (board/dist/sim/report.txt)
struct ShieldAnalogParams {
    double instrumentGainDb = -0.09;   // jack to ADC pin, 1 kHz
    double lineGainDb = -16.39;
    double instrumentCornerHz = 8.0;   // -3 dB, input coupling
    double lineCornerHz = 11.0;
    double bufferClipVolts = 1.66;     // the OPA376 buffer clamps here, before the ADC full scale
    double boardNoiseVrms = 2.3e-6;    // at the ADC pin, 20 Hz - 20 kHz
    double adcFullScaleVolts = 1.41421356237;  // ES8388 ADC: 1 Vrms at PGA 0 dB
    double adcNoiseVrms = 15.8e-6;     // ADC floor, 96 dB below 1 Vrms
    double dacFullScaleVolts = 1.41421356237;  // ES8388 DAC: 1 Vrms at 0 dBFS, 0 dB output volume
    double outputSeriesOhms = 14.0;    // 4 ohm driver + 10 ohm R_OUT
    double couplingFarads = 220e-6;    // C_OUT
    double pullDownOhms = 1000.0;      // R_OUT_PD on the jack side of C_OUT
    double outputClipVolts = 1.55;     // headphone driver swing around VMID: HPVDD/2 - 0.1 V
};

// Small deterministic gaussian noise source (host simulation only)
class NoiseSource {
public:
    explicit NoiseSource(uint64_t seed) : state_(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
    double next(double rms);

private:
    double uniform();
    uint64_t state_;
};

// Jack tip/ring to ADC pin: coupling high-pass, attenuator, buffer clipping and noise
class InputStage {
public:
    InputStage(const ShieldAnalogParams& params, double sampleRate, uint64_t seed);

    void setLineMode(bool line);
    bool lineMode() const { return line_; }
    // Converts volts at the jack into volts at the ADC pin
    double process(double jackVolts);

private:
    ShieldAnalogParams p_;
    double sampleRate_;
    NoiseSource noise_;
    bool line_ = true;
    double hpState_ = 0.0;
    double hpPrevIn_ = 0.0;
    double hpCoeff_ = 0.0;
    double gain_ = 1.0;
};

// DAC output to the load on the jack: driver clipping, series resistance against the load and the coupling high-pass
class OutputStage {
public:
    OutputStage(const ShieldAnalogParams& params, double sampleRate, double loadOhms);

    // `volts` is the driver output (DAC code x full scale x output volume), the result is the voltage across the load
    double process(double volts);
    double loadOhms() const { return load_; }
    double divider() const { return divider_; }
    double cornerHz() const { return corner_; }

private:
    ShieldAnalogParams p_;
    double load_;
    double divider_ = 1.0;
    double corner_ = 0.0;
    double hpCoeff_ = 0.0;
    double hpState_ = 0.0;
    double hpPrevIn_ = 0.0;
};

}  // namespace audionode::host
