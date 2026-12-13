#pragma once

#include <array>
#include <vector>

#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Multi-tap echo stage with a shared character section (cuts, modulation, flutter, grit, ducking, swell, reverse, infinity, freeze).
// Six topologies: Single (one tap), Dual (two lines with cross feedback), TwoTap (two taps of one line),
// Serial (two taps, then a second line fed by the first tap) and Rhythm (four taps with their own volumes).
// Crystal is a TwoTap played backwards, faster or slower, so transposed, and that goes round the loop: each repeat moves by the interval again.
// Times in ms or as a note at a tempo. With some width the echoes leave the middle: one side then the other.
// The parameter vocabulary comes from the effect analysis; the sound is our own model, not a measured copy of any unit.
class DelayEffect final : public StageEffect {
public:
    enum class Kind : uint8_t { Single, Dual, TwoTap, Serial, Rhythm, Crystal };

    // Shared block, always the last 11 parameters of every kind: filters in Hz, the rest in percent, the two switches 0 or 1
    enum Common { kLowCut, kHighCut, kModulation, kFlutter, kFlutterRate, kGrit, kDucking, kSwell, kReverse, kInfinity, kFreeze, kCommonCount };
    // Kind specific parameters come first, in this order for every kind: note (index of kNotes, 0 = the time in ms counts) and tempo (BPM),
    // times in ms, ratios, feedbacks, volumes and mixes in percent, then the width (0 = the echoes in the middle, 100 = on the sides)
    enum SingleParam { kSingleNote, kSingleTempo, kSingleTime, kSingleFeedback, kSingleMix, kSingleWidth, kSingleCount };
    enum TwoTapParam { kTwoTapNote, kTwoTapTempo, kTwoTapTime, kTwoTapRatio, kTwoTapFeedback, kTwoTapMix, kTwoTapWidth, kTwoTapCount };
    enum SerialParam { kSerialNote, kSerialTempo, kSerialTime, kSerialRatio, kSerialRatioSerial, kSerialFeedback, kSerialFeedbackSerial, kSerialMix, kSerialMixSerial,
                       kSerialWidth, kSerialCount };
    enum DualParam { kDualNote1, kDualNote2, kDualTempo, kDualTime1, kDualTime2, kDualFeedback1, kDualFeedback2, kDualCross, kDualBalance, kDualMix, kDualWidth, kDualCount };
    enum RhythmParam { kRhythmNote, kRhythmTempo, kRhythmTime, kRhythmRatio1, kRhythmRatio2, kRhythmRatio3, kRhythmVolume1, kRhythmVolume2, kRhythmVolume3,
                       kRhythmVolume4, kRhythmFeedback, kRhythmMix, kRhythmWidth, kRhythmCount };
    enum CrystalParam { kCrystalNote, kCrystalTempo, kCrystalTime, kCrystalRatio, kCrystalPitch1, kCrystalPitch2, kCrystalFeedback, kCrystalMix, kCrystalWidth, kCrystalCount };
    // Lengths in quarter notes: off, 1/2, 1/4 dotted, 1/4, 1/4 triplet, 1/8 dotted, 1/8, 1/8 triplet, 1/16 dotted, 1/16, 1/16 triplet
    static constexpr float kNotes[11] = {0.0f, 2.0f, 1.5f, 1.0f, 2.0f / 3.0f, 0.75f, 0.5f, 1.0f / 3.0f, 0.375f, 0.25f, 1.0f / 6.0f};
    // Time of a note at a tempo; halved until the delay line holds it
    static float noteMs(int note, float bpm) noexcept;

    explicit DelayEffect(Kind kind) : kind_(kind) {}

    StageType type() const noexcept override;
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;
    // The dry signal keeps its two sides; the echoes, made of their mean, are only spread when the width is up
    bool perChannel() const noexcept override { return true; }
    bool stereoOutput() const noexcept override { return wide_; }

    // Number of kind specific parameters (the common block follows)
    static int specificCount(Kind kind) noexcept;
    // Longest delay time of a tap, in milliseconds
    static constexpr float kMaxTimeMs = 2000.0f;
    // Crystal: a slice read backwards reaches back twice its time
    static constexpr float kMaxCrystalMs = 1000.0f;

private:
    // One delay line with its loop filters
    struct Line {
        std::vector<float> data;
        int write = 0;
        int filled = 0;  // samples written since the last reset: nothing is read beyond them, so a reset does not clear the line
        float lowpass = 0.0f;
        float highpass = 0.0f;
    };
    // Decoded parameters of one block
    struct Config {
        float timeA = 0.0f, timeB = 0.0f;       // samples
        float ratio[4] = {1, 1, 1, 1};          // tap times as a share of timeA
        float volume[4] = {1, 0, 0, 0};         // tap gains
        int taps = 1;
        float speed[2] = {1, 1};                // Crystal: of each tap, 2 = one octave up
        float feedbackA = 0.0f, feedbackB = 0.0f, cross = 0.0f, balance = 0.5f;
        float mix = 0.0f, mixSerial = 0.0f, width = 0.0f;
        float lowCut = 20.0f, highCut = 20000.0f;
        float modulation = 0.0f, flutter = 0.0f, flutterRate = 0.5f, grit = 0.0f, ducking = 0.0f, swell = 0.0f, reverse = 0.0f;
        bool infinity = false, freeze = false;
    };

    Config decode(const StageParams& params) const noexcept;
    void advance(Line& line) const noexcept;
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
    // The echoes left and right are mid_ x sum -+ side_ x difference, so that their power does not move with the width
    float mid_ = 1.0f, side_ = 0.0f;
    bool wide_ = false;
    float bounce_ = 0.0f;  // Single: share of the loop that goes through the second line, one echo on each side in turn
    int drained_ = 0;      // samples since the second line got nothing more
    // Modulation, reverse heads, envelopes
    std::array<float, 3> phase_ = {0.0f, 0.0f, 0.0f};
    float reversePhase_ = 0.0f;
    std::array<float, 2> crystalPhase_ = {0.0f, 0.0f};
    float envelope_ = 0.0f, duckGain_ = 1.0f, swellGain_ = 1.0f, quietSamples_ = 0.0f;
    bool first_ = true;
};

}  // namespace jamzero::dsp
