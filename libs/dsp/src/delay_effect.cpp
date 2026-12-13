#include "jamzero/dsp/delay_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

constexpr float kTwoPi = 6.28318530718f;
constexpr float kMaxReverseSeconds = 0.6f;  // the reverse window is the delay time, capped so the line stays small
constexpr float kLineSeconds = 2.02f;       // 2 s of delay plus modulation, or twice the reverse window

// Cheap sine-like wave of a phase in 0..1 (parabolic approximation, no libm per sample); odd: wave(x + 0.5) = -wave(x)
float wave(float phase) noexcept {
    const float x = phase * 2.0f - 1.0f;
    return 4.0f * x * (1.0f - std::fabs(x));
}

float wrap(float phase) noexcept { return phase - static_cast<float>(phase >= 1.0f); }

float pct(float v, float lo = 0.0f, float hi = 100.0f) noexcept { return std::clamp(v, lo, hi) * 0.01f; }

}  // namespace

float DelayEffect::noteMs(int note, float bpm) noexcept {
    float ms = 60000.0f / std::clamp(bpm, 20.0f, 400.0f) * kNotes[std::clamp(note, 0, 10)];
    while (ms > kMaxTimeMs) ms *= 0.5f;
    return ms;
}

int DelayEffect::specificCount(Kind kind) noexcept {
    switch (kind) {
        case Kind::Single: return kSingleCount;
        case Kind::TwoTap: return kTwoTapCount;
        case Kind::Serial: return kSerialCount;
        case Kind::Dual: return kDualCount;
        case Kind::Rhythm: return kRhythmCount;
        case Kind::Crystal: return kCrystalCount;
    }
    return 0;
}

StageType DelayEffect::type() const noexcept {
    switch (kind_) {
        case Kind::Single: return StageType::DelaySingle;
        case Kind::Dual: return StageType::DelayDual;
        case Kind::TwoTap: return StageType::DelayTwoTap;
        case Kind::Serial: return StageType::DelaySerial;
        case Kind::Rhythm: return StageType::DelayRhythm;
        case Kind::Crystal: return StageType::DelayCrystal;
    }
    return StageType::None;
}

void DelayEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = sampleRate;
    size_ = static_cast<int>(kLineSeconds * static_cast<float>(sampleRate)) + 128;
    a_.data.assign(static_cast<size_t>(size_), 0.0f);
    b_.data.assign(kind_ == Kind::Single || kind_ == Kind::Dual || kind_ == Kind::Serial ? static_cast<size_t>(size_) : 0u, 0.0f);
    reset();
}

void DelayEffect::reset() noexcept {
    a_.write = b_.write = 0;
    a_.filled = b_.filled = 0;
    mid_ = 1.0f;
    side_ = bounce_ = 0.0f;
    wide_ = false;
    drained_ = size_;
    a_.lowpass = a_.highpass = b_.lowpass = b_.highpass = 0.0f;
    phase_ = {0.0f, 0.31f, 0.67f};
    reversePhase_ = 0.0f;
    crystalPhase_ = {0.0f, 0.0f};
    envelope_ = 0.0f;
    duckGain_ = 1.0f;
    swellGain_ = 1.0f;
    quietSamples_ = 1.0e6f;
    hold_ = 0.0f;
    inputGain_ = 1.0f;
    first_ = true;
}

DelayEffect::Config DelayEffect::decode(const StageParams& p) const noexcept {
    Config c;
    const int base = specificCount(kind_);
    auto at = [&](int i) { return p[static_cast<size_t>(i)]; };
    auto timeSamples = [&](float ms) { return std::clamp(ms, 1.0f, kMaxTimeMs) * 0.001f * static_cast<float>(sampleRate_); };
    // A time knob, or the note that replaces it
    auto timeOf = [&](int time, int note, int tempo) {
        const int n = static_cast<int>(std::lround(at(note)));
        return timeSamples(n > 0 ? noteMs(n, at(tempo)) : at(time));
    };
    switch (kind_) {
        case Kind::Single:
            c.timeA = timeOf(kSingleTime, kSingleNote, kSingleTempo);
            c.width = pct(at(kSingleWidth));
            c.feedbackA = pct(at(kSingleFeedback), 0.0f, 95.0f);
            c.mix = pct(at(kSingleMix));
            break;
        case Kind::TwoTap:
            c.timeA = timeOf(kTwoTapTime, kTwoTapNote, kTwoTapTempo);
            c.width = pct(at(kTwoTapWidth));
            c.taps = 2;
            c.ratio[1] = pct(at(kTwoTapRatio), 12.5f, 100.0f);
            c.volume[1] = 1.0f;
            c.feedbackA = pct(at(kTwoTapFeedback), 0.0f, 95.0f);
            c.mix = pct(at(kTwoTapMix));
            break;
        case Kind::Serial:
            c.timeA = timeOf(kSerialTime, kSerialNote, kSerialTempo);
            c.width = pct(at(kSerialWidth));
            c.taps = 2;
            c.ratio[1] = pct(at(kSerialRatio), 12.5f, 100.0f);
            c.volume[1] = 1.0f;
            c.timeB = c.timeA * pct(at(kSerialRatioSerial), 12.5f, 100.0f);
            c.feedbackA = pct(at(kSerialFeedback), 0.0f, 95.0f);
            c.feedbackB = pct(at(kSerialFeedbackSerial), 0.0f, 95.0f);
            c.mix = pct(at(kSerialMix));
            c.mixSerial = pct(at(kSerialMixSerial));
            break;
        case Kind::Dual:
            c.timeA = timeOf(kDualTime1, kDualNote1, kDualTempo);
            c.timeB = timeOf(kDualTime2, kDualNote2, kDualTempo);
            c.width = pct(at(kDualWidth));
            c.feedbackA = pct(at(kDualFeedback1), 0.0f, 95.0f);
            c.feedbackB = pct(at(kDualFeedback2), 0.0f, 95.0f);
            c.cross = pct(at(kDualCross), 0.0f, 95.0f);
            c.balance = pct(at(kDualBalance));
            c.mix = pct(at(kDualMix));
            break;
        case Kind::Rhythm:
            c.timeA = timeOf(kRhythmTime, kRhythmNote, kRhythmTempo);
            c.width = pct(at(kRhythmWidth));
            c.taps = 4;
            for (int k = 0; k < 3; ++k) c.ratio[k + 1] = pct(at(kRhythmRatio1 + k), 12.5f, 100.0f);
            for (int k = 0; k < 4; ++k) c.volume[k] = pct(at(kRhythmVolume1 + k));
            c.feedbackA = pct(at(kRhythmFeedback), 0.0f, 95.0f);
            c.mix = pct(at(kRhythmMix));
            break;
        case Kind::Crystal:
            c.timeA = timeOf(kCrystalTime, kCrystalNote, kCrystalTempo);
            while (c.timeA > timeSamples(kMaxCrystalMs)) c.timeA *= 0.5f;
            c.width = pct(at(kCrystalWidth));
            c.taps = 2;
            c.ratio[1] = pct(at(kCrystalRatio), 12.5f, 100.0f);
            c.volume[1] = 1.0f;
            for (int k = 0; k < 2; ++k) c.speed[k] = std::exp2(std::clamp(at(kCrystalPitch1 + k), -24.0f, 24.0f) / 12.0f);
            c.feedbackA = pct(at(kCrystalFeedback), 0.0f, 95.0f);
            c.mix = pct(at(kCrystalMix));
            break;
    }
    c.lowCut = std::clamp(at(base + kLowCut), 20.0f, 2000.0f);
    c.highCut = std::clamp(at(base + kHighCut), 1000.0f, 20000.0f);
    c.modulation = pct(at(base + kModulation));
    c.flutter = pct(at(base + kFlutter));
    c.flutterRate = pct(at(base + kFlutterRate));
    c.grit = pct(at(base + kGrit));
    c.ducking = pct(at(base + kDucking));
    c.swell = pct(at(base + kSwell));
    c.reverse = pct(at(base + kReverse));
    c.infinity = at(base + kInfinity) >= 0.5f;
    c.freeze = at(base + kFreeze) >= 0.5f;
    return c;
}

float DelayEffect::read(const Line& line, float delay) const noexcept {
    const float d = std::clamp(delay, 2.0f, static_cast<float>(size_ - 8));
    const int di = static_cast<int>(d);
    if (di > line.filled) return 0.0f;
    const float frac = d - static_cast<float>(di);
    int p0 = line.write - di;
    if (p0 < 0) p0 += size_;
    int p1 = p0 - 1;
    if (p1 < 0) p1 += size_;
    const float y0 = line.data[static_cast<size_t>(p0)];
    const float y1 = di < line.filled ? line.data[static_cast<size_t>(p1)] : 0.0f;
    return y0 + (y1 - y0) * frac;
}

void DelayEffect::advance(Line& line) const noexcept {
    if (++line.write == size_) line.write = 0;
    line.filled += static_cast<int>(line.filled < size_);
}

// Repeat filter: high cut, low cut, then saturation that is gain-neutral for small signals
float DelayEffect::loopFilter(Line& line, float x, float lowCoeff, float highCoeff, float drive) const noexcept {
    line.lowpass += (x - line.lowpass) * highCoeff;
    float y = line.lowpass;
    line.highpass += (y - line.highpass) * lowCoeff;
    y -= line.highpass;
    return y / (1.0f + drive * std::fabs(y));
}

void DelayEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0 || size_ == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const Config c = decode(params);
    const float sr = static_cast<float>(sampleRate_);
    if (first_) {
        timeA_ = c.timeA;
        timeB_ = c.timeB;
        for (int k = 0; k < 4; ++k) {
            ratio_[static_cast<size_t>(k)] = c.ratio[k];
            volume_[static_cast<size_t>(k)] = c.volume[k];
        }
        feedbackA_ = c.feedbackA;
        feedbackB_ = c.feedbackB;
        cross_ = c.cross;
        balance_ = c.balance;
        mix_ = c.mix;
        mixSerial_ = c.mixSerial;
        mid_ = 1.0f / std::sqrt(1.0f + c.width * c.width);
        side_ = c.width * mid_;
        bounce_ = c.width > 0.0f ? 1.0f : 0.0f;
        hold_ = (c.freeze || c.infinity) ? 1.0f : 0.0f;
        inputGain_ = c.freeze ? 0.0f : 1.0f;
        first_ = false;
    }

    const float timeSmooth = 1.0f - std::exp(-1.0f / (0.030f * sr));
    const float gainSmooth = 1.0f - std::exp(-1.0f / (0.010f * sr));
    const float lowCoeff = 1.0f - std::exp(-kTwoPi * c.lowCut / sr);
    const float highCoeff = 1.0f - std::exp(-kTwoPi * c.highCut / sr);
    const float drive = c.grit * 4.0f;
    const float attack = 1.0f - std::exp(-1.0f / (0.001f * sr));
    const float release = 1.0f - std::exp(-1.0f / (0.150f * sr));
    const float duckRelease = 1.0f - std::exp(-1.0f / (0.250f * sr));
    const float duckAttack = 1.0f - std::exp(-1.0f / (0.005f * sr));
    const float swellStep = c.swell > 0.0f ? 1.0f / (c.swell * 0.8f * sr) : 1.0f;  // 0..800 ms of rise
    const float quietNeeded = 0.05f * sr;

    // Modulation: a slow wobble, and a faster flutter made of two rates
    const float flutterHz = 2.0f + 10.0f * c.flutterRate;
    const float rate0 = 0.5f / sr, rate1 = flutterHz / sr, rate2 = flutterHz * 1.618f / sr;
    const float modDepth = c.modulation * 0.003f * sr;
    const float flutterDepth = c.flutter * 0.00035f * sr;

    const float reverseWindow = std::min(timeA_, kMaxReverseSeconds * sr);
    const float reverseInc = 1.0f / std::max(reverseWindow, 64.0f);
    const bool stereo = channels >= 2;
    const float mid = 1.0f / std::sqrt(1.0f + c.width * c.width), side = c.width * mid;
    const float bounce = kind_ == Kind::Single && c.width > 0.0f ? 1.0f : 0.0f;
    // A single delay in the middle needs one line only, once the second has nothing left to play
    const bool twoLines = kind_ == Kind::Dual || kind_ == Kind::Serial || (kind_ == Kind::Single && (bounce > 0.0f || drained_ < size_));
    if (!twoLines) b_.filled = 0;

    const float* in = input.channels[0];
    const float* in2 = stereo ? input.channels[1] : in;
    float* out = output.channels[0];
    float* out2 = stereo ? output.channels[1] : nullptr;
    for (uint32_t i = 0; i < frames; ++i) {
        const float left = in[i], right = in2[i];
        const float x = stereo ? 0.5f * (left + right) : left;

        timeA_ += (c.timeA - timeA_) * timeSmooth;
        timeB_ += (c.timeB - timeB_) * timeSmooth;
        for (size_t k = 0; k < 4; ++k) {
            ratio_[k] += (c.ratio[k] - ratio_[k]) * timeSmooth;
            volume_[k] += (c.volume[k] - volume_[k]) * gainSmooth;
        }
        feedbackA_ += (c.feedbackA - feedbackA_) * gainSmooth;
        feedbackB_ += (c.feedbackB - feedbackB_) * gainSmooth;
        cross_ += (c.cross - cross_) * gainSmooth;
        balance_ += (c.balance - balance_) * gainSmooth;
        mix_ += (c.mix - mix_) * gainSmooth;
        mixSerial_ += (c.mixSerial - mixSerial_) * gainSmooth;
        mid_ += (mid - mid_) * gainSmooth;
        side_ += (side - side_) * gainSmooth;
        bounce_ += (bounce - bounce_) * gainSmooth;
        hold_ += (((c.freeze || c.infinity) ? 1.0f : 0.0f) - hold_) * gainSmooth;
        inputGain_ += ((c.freeze ? 0.0f : 1.0f) - inputGain_) * gainSmooth;

        // Input envelope: drives the ducking and the swell
        const float level = std::fabs(x);
        envelope_ += (level - envelope_) * (level > envelope_ ? attack : release);
        const float duckTarget = 1.0f - c.ducking * std::min(envelope_ * 10.0f, 1.0f);
        duckGain_ += (duckTarget - duckGain_) * (duckTarget < duckGain_ ? duckAttack : duckRelease);
        if (envelope_ < 0.003f) {
            quietSamples_ += 1.0f;
        } else if (envelope_ > 0.01f) {
            if (quietSamples_ > quietNeeded) swellGain_ = 0.0f;  // a new note after a pause restarts the rise
            quietSamples_ = 0.0f;
        }
        swellGain_ = std::min(1.0f, swellGain_ + swellStep);

        float mod = 0.0f;
        if (modDepth > 0.0f || flutterDepth > 0.0f) {
            mod = wave(phase_[0]) * modDepth + (wave(phase_[1]) + 0.6f * wave(phase_[2])) * flutterDepth;
            phase_[0] = wrap(phase_[0] + rate0);
            phase_[1] = wrap(phase_[1] + rate1);
            phase_[2] = wrap(phase_[2] + rate2);
        }

        // Taps of line A
        float tap[4] = {0, 0, 0, 0};
        float weighted = 0.0f, weights = 0.0f, sides = 0.0f;  // sides: right less left, the shortest tap on the left
        for (int k = 0; k < c.taps; ++k) {
            const size_t ks = static_cast<size_t>(k);
            tap[k] = read(a_, timeA_ * ratio_[ks] + mod);
            const float part = volume_[ks] * tap[k];
            weighted += part;
            sides += (k & 1) != 0 ? -part : part;
            weights += volume_[ks];
        }
        float forwardSource = weights > 1.0e-3f ? weighted / weights : 0.0f;  // the loop repeats the forward taps
        if (kind_ == Kind::Crystal && c.reverse > 0.0f) {
            // Each tap reads slices backwards at its speed under two complementary windows; the middle of a slice is the tap's time back
            float turned = 0.0f, turnedSides = 0.0f;
            for (int k = 0; k < 2; ++k) {
                const size_t ks = static_cast<size_t>(k);
                const float reach = 2.0f * timeA_ * ratio_[ks];
                float slices = 0.0f;
                for (int h = 0; h < 2; ++h) {
                    const float ph = wrap(crystalPhase_[ks] + 0.5f * static_cast<float>(h));
                    slices += read(a_, reach * ph + 2.0f + mod) * 0.5f * (1.0f + wave(wrap(ph + 0.25f)));
                }
                crystalPhase_[ks] = wrap(crystalPhase_[ks] + std::min(0.5f, (1.0f + c.speed[k]) / reach));
                turned += slices;
                turnedSides += k == 0 ? slices : -slices;
            }
            weighted += (turned - weighted) * c.reverse;
            sides += (turnedSides - sides) * c.reverse;
            // The loop takes the transposed sound; a held one (infinity, freeze) stays where it is, or it would climb out of hearing
            forwardSource += (0.5f * weighted - forwardSource) * (1.0f - hold_);
        }
        const float forwardTap0 = tap[0];
        float bTap = twoLines ? read(b_, (kind_ == Kind::Single ? timeA_ : timeB_) + mod) : 0.0f;
        const float forwardB = bTap;
        if (c.reverse > 0.0f && kind_ != Kind::Crystal) {
            // Two heads read the line backwards under complementary windows
            float rev = 0.0f, revB = 0.0f;
            const bool both = kind_ == Kind::Single && twoLines;
            for (int h = 0; h < 2; ++h) {
                const float ph = wrap(reversePhase_ + 0.5f * static_cast<float>(h));
                const float window = 0.5f * (1.0f + wave(wrap(ph + 0.25f)));
                const float back = 2.0f * reverseWindow * ph + 2.0f;
                rev += read(a_, back) * window;
                if (both) revB += read(b_, back) * window;
            }
            const float blended = tap[0] * (1.0f - c.reverse) + rev * c.reverse;
            weighted += volume_[0] * (blended - tap[0]);
            sides += volume_[0] * (blended - tap[0]);
            tap[0] = blended;
            if (both) bTap += (revB - bTap) * c.reverse;
        }
        reversePhase_ = wrap(reversePhase_ + reverseInc);

        // Feedback: filtered, saturated repeats; infinity and freeze push the loop gain to 100%
        const float feedbackA = feedbackA_ + (1.0f - feedbackA_) * hold_;
        const float feedbackB = feedbackB_ + (1.0f - feedbackB_) * hold_;
        const float source = kind_ == Kind::Dual ? forwardTap0 : forwardSource;
        const float drivenIn = x * inputGain_ * swellGain_;
        // The cuts and the grit act on everything written to a line, so the first echo is shaped like the repeats; a freeze bypasses them
        const float shaped = inputGain_;
        auto write = [&](Line& line, float raw) {
            const float filtered = loopFilter(line, raw, lowCoeff, highCoeff, drive);
            const float y = filtered * shaped + raw * (1.0f - shaped);
            return y / (1.0f + 0.05f * hold_ * std::fabs(y));  // a held loop cannot grow without bound
        };

        float wet = 0.0f;
        if (kind_ == Kind::Dual) {
            const float cross = cross_ * (1.0f - std::max(feedbackA, feedbackB)) * (1.0f - hold_);
            b_.data[static_cast<size_t>(b_.write)] = write(b_, drivenIn + feedbackB * bTap + cross * forwardTap0);
            a_.data[static_cast<size_t>(a_.write)] = write(a_, drivenIn + feedbackA * source + cross * bTap);
            const float one = std::min(1.0f, 2.0f * (1.0f - balance_)) * tap[0], two = std::min(1.0f, 2.0f * balance_) * bTap;
            wet = one + two;
            sides = two - one;
        } else if (kind_ == Kind::Single) {
            // One loop through both lines: the first echo on the left, the next on the right, and so on
            wet = weighted + bTap;
            sides = bTap - weighted;
            a_.data[static_cast<size_t>(a_.write)] = write(a_, drivenIn + feedbackA * (source + (forwardB - source) * bounce_));
            if (twoLines) b_.data[static_cast<size_t>(b_.write)] = write(b_, feedbackA * source * bounce_);
        } else {
            wet = weighted;
            a_.data[static_cast<size_t>(a_.write)] = write(a_, drivenIn + feedbackA * source);
            if (kind_ == Kind::Serial) {
                b_.data[static_cast<size_t>(b_.write)] = write(b_, tap[0] + feedbackB * bTap);
                wet += mixSerial_ * bTap;
            }
        }
        advance(a_);
        if (twoLines) advance(b_);

        const float gain = mix_ * duckGain_;
        if (stereo) {
            const float middle = mid_ * wet, apart = side_ * sides;
            out[i] = left + gain * (middle - apart);
            out2[i] = right + gain * (middle + apart);
        } else {
            out[i] = x + gain * wet;
        }
    }
    drained_ = bounce > 0.0f ? 0 : std::min(size_, drained_ + static_cast<int>(frames));
    if (bounce == 0.0f && bounce_ < 1.0e-4f) bounce_ = 0.0f;
    if (c.width == 0.0f && side_ < 1.0e-4f) {
        side_ = 0.0f;
        mid_ = 1.0f;
    }
    wide_ = side_ > 0.0f;
    for (uint32_t ch = 2; ch < channels; ++ch) std::copy(out, out + frames, output.channels[ch]);
}

CostEstimate DelayEffect::estimateCost() const {
    CostEstimate c;
    int lines = 1;
    switch (kind_) {
        case Kind::Single: c.name = "delay_single"; break;  // in the middle; spread, it runs a second line
        case Kind::Dual: c.name = "delay_dual"; lines = 2; break;
        case Kind::TwoTap: c.name = "delay_twotap"; break;
        case Kind::Serial: c.name = "delay_serial"; lines = 2; break;
        case Kind::Rhythm: c.name = "delay_rhythm"; break;
        case Kind::Crystal: c.name = "delay_crystal"; break;
    }
    const double taps = kind_ == Kind::Crystal ? 6.0 : kind_ == Kind::Rhythm ? 4.0 : kind_ == Kind::TwoTap || kind_ == Kind::Serial || kind_ == Kind::Dual ? 2.0 : 1.0;
    c.macsPerSample = 8.0 + 4.0 * taps + 6.0 * lines;  // ASSUMED: interpolated taps, loop filters, reverse heads (when used) and smoothing
    c.otherOpsPerSample = 30.0 + 8.0 * taps;
    c.stateBytes = static_cast<uint64_t>(lines) * static_cast<uint64_t>(kLineSeconds * 48000.0 + 128.0) * sizeof(float);
    return c;
}

}  // namespace jamzero::dsp
