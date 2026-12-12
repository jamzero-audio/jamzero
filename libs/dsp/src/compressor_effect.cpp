#include "jamzero/dsp/compressor_effect.hpp"

#include <algorithm>
#include <cmath>

#include "jamzero/dsp/db.hpp"

namespace jamzero::dsp {

namespace {

constexpr float kThresholdPerKnob = 4.0f;  // dB below full scale per unit of intensity: 0 to -40 dBFS
constexpr float kSlope = 0.75f;            // 4:1 above the knee
constexpr float kFullSlopeKnob = 2.0f;     // the ratio grows from 1:1 to 4:1 up to this intensity, so 0 does nothing
constexpr float kKneeDb = 12.0f;
constexpr float kReferenceDb = -12.0f;     // a steady peak at this level keeps its level at any intensity
constexpr float kEnvelopeMs = 20.0f;       // decay of the peak level: holds between the periods of a low string
constexpr float kFastReleaseMs = 80.0f;
constexpr float kSlowAttackMs = 150.0f;    // a sustained passage charges the slow release, a single pick does not
constexpr float kSlowReleaseMs = 500.0f;
constexpr float kGlideMs = 10.0f;

// Share of the way a one-pole goes in one group
float onePole(float ms, float groupRate) noexcept { return 1.0f - std::exp(-1000.0f / (ms * groupRate)); }

}  // namespace

float CompressorEffect::reductionDb(float levelDb, float intensity) noexcept {
    const float over = levelDb + kThresholdPerKnob * intensity;
    const float slope = kSlope * std::min(1.0f, intensity / kFullSlopeKnob);
    if (over <= -0.5f * kKneeDb) return 0.0f;
    if (over >= 0.5f * kKneeDb) return slope * over;
    const float k = over + 0.5f * kKneeDb;
    return slope * k * k / (2.0f * kKneeDb);
}

// 0.5 ms (the pick is flattened) to 50 ms (it goes through)
float CompressorEffect::attackMs(float knob) noexcept { return 0.5f * std::pow(100.0f, std::clamp(knob, 0.0f, 10.0f) * 0.1f); }

void CompressorEffect::prepare(uint32_t sampleRate, uint32_t) {
    groupRate_ = static_cast<float>(sampleRate) / kGroup;
    envelopeDecay_ = 1.0f - onePole(kEnvelopeMs, groupRate_);
    fastRelease_ = onePole(kFastReleaseMs, groupRate_);
    slowAttack_ = onePole(kSlowAttackMs, groupRate_);
    slowRelease_ = onePole(kSlowReleaseMs, groupRate_);
    glide_ = onePole(kGlideMs, groupRate_);
    attackKnob_ = -1.0f;
    reset();
}

void CompressorEffect::reset() noexcept {
    envelope_ = fastDb_ = slowDb_ = peak_ = step_ = 0.0f;
    gain_ = 1.0f;
    filled_ = 0;
    first_ = true;
}

// Gain for the next group, from the peak of the one just read
float CompressorEffect::groupGain(float peak, const StageParams& params) noexcept {
    intensity_ += glide_ * (std::clamp(params[kIntensity], 0.0f, 10.0f) - intensity_);
    volumeDb_ += glide_ * (params[kVolume] - volumeDb_);
    mix_ += glide_ * (std::clamp(params[kMix], 0.0f, 100.0f) * 0.01f - mix_);

    envelope_ = std::max(peak, envelope_ * envelopeDecay_);
    const float wanted = reductionDb(linearToDb(envelope_), intensity_);
    fastDb_ += (wanted > fastDb_ ? attack_ : fastRelease_) * (wanted - fastDb_);
    slowDb_ += (wanted > slowDb_ ? slowAttack_ : slowRelease_) * (wanted - slowDb_);

    const float makeupDb = reductionDb(kReferenceDb, intensity_);
    float gain = dbToLinear(makeupDb - std::max(fastDb_, slowDb_));
    // A pick after a pause meets the whole makeup: never push it past full scale
    if (gain > 1.0f && gain * envelope_ > 1.0f) gain = std::max(1.0f, 1.0f / envelope_);
    ceiling_ = dbToLinear(volumeDb_);
    return (1.0f + mix_ * (gain - 1.0f)) * ceiling_;
}

void CompressorEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    if (params[kAttack] != attackKnob_) {
        attackKnob_ = params[kAttack];
        attack_ = onePole(attackMs(attackKnob_), groupRate_);
    }
    if (first_) {
        first_ = false;
        intensity_ = std::clamp(params[kIntensity], 0.0f, 10.0f);
        volumeDb_ = params[kVolume];
        mix_ = std::clamp(params[kMix], 0.0f, 100.0f) * 0.01f;
        gain_ = groupGain(0.0f, params);
    }

    const float* in = input.channels[0];
    float* out = output.channels[0];
    uint32_t i = 0;
    while (i < frames) {
        const uint32_t n = std::min(frames - i, static_cast<uint32_t>(kGroup - filled_));
        float peak = peak_, gain = gain_;
        const float step = step_, ceiling = ceiling_;
        for (uint32_t k = 0; k < n; ++k) {
            const float x = in[i + k];
            const float level = std::fabs(x);
            peak = std::max(peak, level);
            gain += step;
            // Clips what comes before the gain has followed a hard pick (at most 16 samples); a louder input passes as it is
            const float limit = ceiling * std::max(1.0f, level);
            out[i + k] = std::clamp(x * gain, -limit, limit);
        }
        peak_ = peak;
        gain_ = gain;
        filled_ += static_cast<int>(n);
        i += n;
        if (filled_ == kGroup) {
            step_ = (groupGain(peak_, params) - gain_) * (1.0f / kGroup);
            peak_ = 0.0f;
            filled_ = 0;
        }
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate CompressorEffect::estimateCost() const {
    CostEstimate c;
    c.name = "compressor";
    c.macsPerSample = 3.0;
    c.otherOpsPerSample = 40.0;  // ASSUMED: a logarithm and two powers every 8 samples, the peak and the gain ramp
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
