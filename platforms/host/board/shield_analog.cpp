#include "audionode/host/shield_analog.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::host {

namespace {
constexpr double kPi = 3.14159265358979323846;

// One-pole high-pass coefficient: y[n] = a * (y[n-1] + x[n] - x[n-1])
double highPassCoeff(double cornerHz, double sampleRate) { return 1.0 / (1.0 + 2.0 * kPi * cornerHz / sampleRate); }
}  // namespace

double NoiseSource::uniform() {
    // xorshift64*
    state_ ^= state_ >> 12;
    state_ ^= state_ << 25;
    state_ ^= state_ >> 27;
    const uint64_t r = state_ * 0x2545F4914F6CDD1Dull;
    return (static_cast<double>(r >> 11) + 0.5) / 9007199254740992.0;
}

double NoiseSource::next(double rms) {
    // Box-Muller; one value per call is enough here
    const double u1 = uniform();
    const double u2 = uniform();
    return rms * std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * kPi * u2);
}

InputStage::InputStage(const ShieldAnalogParams& params, double sampleRate, uint64_t seed)
    : p_(params), sampleRate_(sampleRate), noise_(seed) {
    setLineMode(true);
}

void InputStage::setLineMode(bool line) {
    line_ = line;
    gain_ = std::pow(10.0, (line ? p_.lineGainDb : p_.instrumentGainDb) / 20.0);
    hpCoeff_ = highPassCoeff(line ? p_.lineCornerHz : p_.instrumentCornerHz, sampleRate_);
}

double InputStage::process(double jackVolts) {
    hpState_ = hpCoeff_ * (hpState_ + jackVolts - hpPrevIn_);
    hpPrevIn_ = jackVolts;
    const double v = hpState_ * gain_ + noise_.next(p_.boardNoiseVrms);
    return std::clamp(v, -p_.bufferClipVolts, p_.bufferClipVolts);
}

OutputStage::OutputStage(const ShieldAnalogParams& params, double sampleRate, double loadOhms) : p_(params), load_(loadOhms) {
    // The 1 kohm pull-downs on the jack side are in parallel with every load (an open output sees only them)
    const double r = load_ > 0.0 ? load_ * p_.pullDownOhms / (load_ + p_.pullDownOhms) : p_.pullDownOhms;
    divider_ = r / (r + p_.outputSeriesOhms);
    corner_ = 1.0 / (2.0 * kPi * p_.couplingFarads * (r + p_.outputSeriesOhms));
    hpCoeff_ = highPassCoeff(corner_, sampleRate);
}

double OutputStage::process(double volts) {
    const double driven = std::clamp(volts, -p_.outputClipVolts, p_.outputClipVolts);
    const double loaded = driven * divider_;
    hpState_ = hpCoeff_ * (hpState_ + loaded - hpPrevIn_);
    hpPrevIn_ = loaded;
    return hpState_;
}

}  // namespace audionode::host
