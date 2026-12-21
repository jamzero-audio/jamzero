#include "jamzero/dsp/phaser_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

// Parts of the published schematics (three agree on every value used here but R28: 22, 24 or a 25 kohm trimmer)
constexpr float kC = 47e-9f, kR = 22e3f;          // each stage: the capacitor in, the resistor beside the JFET
constexpr float kFeedbackRatio = 10e3f / 22e3f;    // the stage's 10 kohm over R28 (block version)
constexpr float kInTau = 480e3f * 10e-9f, kInGain = 470.0f / 480.0f;  // 10 kohm and 10 nF into 470 kohm
constexpr float kOutTau = 150e3f * 50e-9f;                            // the output's 50 nF into 150 kohm
// The JFET: square law, both ends of the channel alike (ngspice's NJF with LAMBDA 0). ASSUMED: VTO in the 2N5952's -1.3 to -3.5 V, and BETA
// set so that the top of the sweep (Vgs 0) puts a stage's corner at 1.6 kHz: the sources give neither the LFO's swing nor the JFET's IDSS.
constexpr float kVto = -2.0f, kBeta = 1.068e-4f;
constexpr float kSwing = -kVto;  // the triangle goes from its top down to cutoff when the trimmer is set for the widest sweep
constexpr int kNewtonSteps = 3;
constexpr float kSlowestHz = 0.1f, kSpeedRange = 80.0f;  // ASSUMED: "from tenths of Hz to some Hertz"

// Channel current from the node (drain) to Vref (source) and its slope, for a gate overdrive a = Vgs - VTO
inline float channel(float a, float v, float& slope) noexcept {
    const float s = std::max(a, 0.0f), d = std::max(a - v, 0.0f);
    slope = 2.0f * kBeta * d;
    return kBeta * (s * s - d * d);
}

// First-order high-pass by the trapezoidal rule
inline float highPass(float x, float& lastX, float& lastY, float pole, float gain) noexcept {
    lastY = pole * lastY + gain * (x - lastX);
    lastX = x;
    return lastY;
}

}  // namespace

float PhaserEffect::rateHz(float speed) noexcept { return kSlowestHz * std::pow(kSpeedRange, std::clamp(speed, 0.0f, 10.0f) * 0.1f); }

float PhaserEffect::topVolts(float bias) noexcept { return (std::clamp(bias, 0.0f, 10.0f) - 7.0f) * 0.14f; }

void PhaserEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    gc_ = 2.0f * kC * sampleRate_;
    const auto design = [this](float tau, float& pole, float& gain) {
        const float k = 2.0f * tau * sampleRate_;
        pole = (k - 1.0f) / (k + 1.0f);
        gain = k / (k + 1.0f);
    };
    design(kInTau, inPole_, inGain_);
    inGain_ *= kInGain;
    design(kOutTau, outPole_, outGain_);
    feedback_.prepare(sampleRate, 0.010);
    top_.prepare(sampleRate, 0.020);
    reset();
}

void PhaserEffect::reset() noexcept {
    phase_ = 0.0f;
    stages_ = {};
    inX_ = inY_ = outX_ = outY_ = 0.0f;
    first_ = true;
}

float PhaserEffect::solve(Stage& s, float x, float a) const noexcept {
    // Gc (x - v) - J = v / R + channel(v), J the capacitor's history; the left side falls and the right side rises with v, so Newton converges
    const float j = gc_ * s.vc + s.ic, g0 = gc_ + 1.0f / kR;
    float v = s.v;
    for (int k = 0; k < kNewtonSteps; ++k) {
        float slope;
        const float i = channel(a, v, slope);
        v -= (gc_ * x - j - g0 * v - i) / (-g0 - slope);
    }
    return v;
}

void PhaserEffect::commit(Stage& s, float x, float v) const noexcept {
    const float j = gc_ * s.vc + s.ic;
    s.vc = x - v;
    s.ic = gc_ * s.vc - j;
    s.v = v;
}

void PhaserEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float feedback = params[kVersion] >= 0.5f ? kFeedbackRatio : 0.0f, top = topVolts(params[kBias]);
    if (first_) {
        feedback_.setCurrentAndTarget(feedback);
        top_.setCurrentAndTarget(top);
    }
    first_ = false;
    feedback_.setTarget(feedback);
    top_.setTarget(top);
    const float advance = rateHz(params[kSpeed]) / sampleRate_;

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t n = 0; n < frames; ++n) {
        const float tri = 1.0f - std::fabs(1.0f - 2.0f * phase_);
        phase_ += advance;
        if (phase_ >= 1.0f) phase_ -= 1.0f;
        const float a = top_.next() - kSwing * tri - kVto, rf = feedback_.next();

        const float x = highPass(in[n] * kVoltsFullScale, inX_, inY_, inPole_, inGain_);
        const float v1 = solve(stages_[0], x, a);
        const float a1 = (2.0f + rf) * v1 - x;  // the first stage's output is a1 - rf * (what comes back)
        float back = 0.0f;
        if (rf != 0.0f) {
            // The loop has no delay in it: the next stages linearised where they were, so their output is A + B * back
            float A = a1, B = -rf;
            for (int k = 1; k < kStages; ++k) {
                const Stage& s = stages_[k];
                float slope;
                const float i0 = channel(a, s.v, slope), d = 1.0f / (gc_ + 1.0f / kR + slope);
                const float m = 2.0f * gc_ * d - 1.0f, c = 2.0f * (slope * s.v - i0 - gc_ * s.vc - s.ic) * d;
                A = m * A + c;
                B *= m;
            }
            back = A / (1.0f - B);
        }
        float y = a1 - rf * back;
        commit(stages_[0], x, v1);
        for (int k = 1; k < kStages; ++k) {
            const float v = solve(stages_[k], y, a);
            commit(stages_[k], y, v);
            y = 2.0f * v - y;
        }
        out[n] = highPass(0.5f * (x + y), outX_, outY_, outPole_, outGain_) * (1.0f / kVoltsFullScale);
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate PhaserEffect::estimateCost() const {
    CostEstimate c;
    c.name = "phaser_90";
    c.macsPerSample = 60.0;
    c.otherOpsPerSample = 20.0;  // ASSUMED: 12 Newton divisions per sample, three more in the block version's loop
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
