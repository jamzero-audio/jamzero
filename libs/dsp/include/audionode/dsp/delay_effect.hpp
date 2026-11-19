#pragma once

#include <array>
#include <vector>

#include "audionode/dsp/stage_effect.hpp"

namespace audionode::dsp {

// Multi-tap echo stage with a shared character section (cuts, modulation, flutter, grit, ducking, swell, reverse, infinity, freeze).
// Five topologies: Single (one tap), Dual (two lines with cross feedback), TwoTap (two taps of one line),
// Serial (two taps, then a second line fed by the first tap) and Rhythm (four taps with their own volumes).
// The parameter vocabulary comes from the effect analysis; the sound is our own model, not a measured copy of any unit.
class DelayEffect final : public StageEffect {
public:
    enum class Kind : uint8_t { Single, Dual, TwoTap, Serial, Rhythm };

    // Shared block, always the last 11 parameters of every kind: filters in Hz, the rest in percent, the two switches 0 or 1
    enum Common { kLowCut, kHighCut, kModulation, kFlutter, kFlutterRate, kGrit, kDucking, kSwell, kReverse, kInfinity, kFreeze, kCommonCount };
    // Kind specific parameters come first; times in ms, ratios, feedbacks, volumes and mixes in percent
    enum SingleParam { kSingleTime, kSingleFeedback, kSingleMix, kSingleCount };
    enum TwoTapParam { kTwoTapTime, kTwoTapRatio, kTwoTapFeedback, kTwoTapMix, kTwoTapCount };
    enum SerialParam { kSerialTime, kSerialRatio, kSerialRatioSerial, kSerialFeedback, kSerialFeedbackSerial, kSerialMix, kSerialMixSerial, kSerialCount };
    enum DualParam { kDualTime1, kDualTime2, kDualFeedback1, kDualFeedback2, kDualCross, kDualBalance, kDualMix, kDualCount };
    enum RhythmParam { kRhythmTime, kRhythmRatio1, kRhythmRatio2, kRhythmRatio3, kRhythmVolume1, kRhythmVolume2, kRhythmVolume3, kRhythmVolume4,
                       kRhythmFeedback, kRhythmMix, kRhythmCount };

    explicit DelayEffect(Kind kind) : kind_(kind) {}

    StageType type() const noexcept override;
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Number of kind specific parameters (the common block follows)
    static int specificCount(Kind kind) noexcept;
    // Longest delay time of a tap, in milliseconds
    static constexpr float kMaxTimeMs = 1000.0f;

private:
    // One delay line with its loop filters
    struct Line {
        std::vector<float> data;
        int write = 0;
        float lowpass = 0.0f;
        float highpass = 0.0f;
    };
    // Decoded parameters of one block
    struct Config {
        float timeA = 0.0f, timeB = 0.0f;       // samples
        float ratio[4] = {1, 1, 1, 1};          // tap times as a share of timeA
        float volume[4] = {1, 0, 0, 0};         // tap gains
        int taps = 1;
        float feedbackA = 0.0f, feedbackB = 0.0f, cross = 0.0f, balance = 0.5f;
        float mix = 0.0f, mixSerial = 0.0f;
        float lowCut = 20.0f, highCut = 20000.0f;
        float modulation = 0.0f, flutter = 0.0f, flutterRate = 0.5f, grit = 0.0f, ducking = 0.0f, swell = 0.0f, reverse = 0.0f;
        bool infinity = false, freeze = false;
    };

    Config decode(const StageParams& params) const noexcept;
    float read(const Line& line, float delaySamples) const noexcept;
    float loopFilter(Line& line, float x, float lowCoeff, float highCoeff, float drive) const noexcept;

    Kind kind_;
    uint32_t sampleRate_ = 48000;
    int size_ = 0;
    Line a_, b_;
    // Smoothed values: times and ratios glide over 30 ms (a change bends the echoes), gains over about 10 ms
    float timeA_ = 0.0f, timeB_ = 0.0f;
    std::array<float, 4> ratio_ = {1, 1, 1, 1}, volume_ = {1, 0, 0, 0};
    float feedbackA_ = 0.0f, feedbackB_ = 0.0f, cross_ = 0.0f, balance_ = 0.5f, mix_ = 0.0f, mixSerial_ = 0.0f;
    float hold_ = 0.0f, inputGain_ = 1.0f;  // hold: feedback pushed to 100% (infinity or freeze); inputGain: 0 while frozen
    // Modulation, reverse heads, envelopes
    std::array<float, 3> phase_ = {0.0f, 0.0f, 0.0f};
    float reversePhase_ = 0.0f;
    float envelope_ = 0.0f, duckGain_ = 1.0f, swellGain_ = 1.0f, quietSamples_ = 0.0f;
    bool first_ = true;
};

}  // namespace audionode::dsp
