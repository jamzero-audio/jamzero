#include "jamzero/dsp/reverb_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

constexpr float kTwoPi = 6.28318530718f;
constexpr float kLog2Of10 = 3.32192809489f;
// Line lengths at full size (ms): mutually prime-ish so the echoes do not line up
constexpr std::array<float, ReverbEffect::kLines> kLineMs = {31.7f, 37.1f, 41.9f, 47.3f, 53.9f, 59.3f, 67.1f, 73.7f};
// Signs of the input into each line and of each line into the output (decorrelate the taps of a mono signal)
constexpr std::array<float, ReverbEffect::kLines> kInSign = {1, -1, 1, 1, -1, 1, -1, -1};
constexpr std::array<float, ReverbEffect::kLines> kOutSign = {1, 1, -1, 1, -1, -1, 1, -1};
// Side signs: kOutSign times a Walsh row, so mid and side are orthogonal and the two sides decorrelated
constexpr std::array<float, ReverbEffect::kLines> kSideSign = {1, -1, -1, -1, -1, 1, 1, 1};
// Input allpasses (ms) and their gain per model
constexpr std::array<float, ReverbEffect::kDiffusers> kDiffuserMs = {4.77f, 3.59f, 12.73f, 9.31f};
// Early reflections of the Ambience model at full size (ms), with a sign each; the gains fall by kReflectionFall per tap
constexpr std::array<float, ReverbEffect::kReflections> kReflectionMs = {4.3f, 7.9f, 11.3f, 14.1f, 19.7f, 23.3f, 29.9f, 34.1f, 41.5f, 47.3f, 55.1f, 63.7f};
constexpr std::array<float, ReverbEffect::kReflections> kReflectionSign = {1, -1, 1, 1, -1, 1, -1, -1, 1, -1, 1, -1};
// Wall of each reflection at full width (+1 left, -1 right): its side sign is its sign times this
constexpr std::array<float, ReverbEffect::kReflections> kReflectionWall = {1, -1, -1, 1, -1, 1, 1, -1, 1, -1, -1, 1};
constexpr float kReflectionFall = 0.85f;
constexpr float kModulationMs = 0.5f;   // deepest line modulation: a slow chorus of the tail
constexpr float kMaxReflectionMs = 64.0f;

// Cheap sine-like wave of a phase in 0..1 (parabolic approximation); odd: wave(x + 0.5) = -wave(x)
float wave(float phase) noexcept {
    const float x = phase * 2.0f - 1.0f;
    return 4.0f * x * (1.0f - std::fabs(x));
}

float wrap(float phase) noexcept { return phase - static_cast<float>(phase >= 1.0f); }

float pct(float v, float lo = 0.0f, float hi = 100.0f) noexcept { return std::clamp(v, lo, hi) * 0.01f; }

// Size (0..1) to the scale of the line lengths: a hall for the Reverb, a room for the Ambience
float lineScale(ReverbEffect::Kind kind, float size) noexcept {
    return kind == ReverbEffect::Kind::Reverb ? 0.3f + 0.7f * size : 0.12f + 0.28f * size;
}

}  // namespace

StageType ReverbEffect::type() const noexcept { return kind_ == Kind::Reverb ? StageType::Reverb : StageType::Ambience; }

void ReverbEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = sampleRate;
    const float msToSamples = static_cast<float>(sampleRate) * 0.001f;
    auto alloc = [](Line& line, float samples) { line.data.assign(static_cast<size_t>(samples) + 4u, 0.0f); };
    const float reflections = kind_ == Kind::Ambience ? kMaxReflectionMs : 0.0f;
    alloc(pre_, (kMaxPreDelayMs + reflections) * msToSamples);
    for (int k = 0; k < kDiffusers; ++k) alloc(diffusers_[static_cast<size_t>(k)], kDiffuserMs[static_cast<size_t>(k)] * msToSamples);
    const float scale = lineScale(kind_, 1.0f);
    for (int k = 0; k < kLines; ++k) alloc(lines_[static_cast<size_t>(k)], (kLineMs[static_cast<size_t>(k)] * scale + 2.0f * kModulationMs) * msToSamples + 2.0f);
    reset();
}

void ReverbEffect::reset() noexcept {
    auto clear = [](Line& line) {
        std::fill(line.data.begin(), line.data.end(), 0.0f);
        line.write = 0;
        line.damp = 0.0f;
    };
    clear(pre_);
    for (Line& l : diffusers_) clear(l);
    for (Line& l : lines_) clear(l);
    lowpassIn_ = highpassIn_ = 0.0f;
    phase_ = {0.0f, 0.5f};
    first_ = true;
}

ReverbEffect::Config ReverbEffect::decode(const StageParams& p) const noexcept {
    Config c;
    const float msToSamples = static_cast<float>(sampleRate_) * 0.001f;
    if (kind_ == Kind::Reverb) {
        c.mix = pct(p[kReverbMix]);
        c.decay = std::clamp(p[kReverbDecay], kMinDecaySeconds, kMaxDecaySeconds);
        c.size = pct(p[kReverbSize]);
        c.preDelay = std::clamp(p[kReverbPreDelay], 0.0f, kMaxPreDelayMs) * msToSamples;
        c.highCut = std::clamp(p[kReverbHighCut], 1000.0f, 20000.0f);
        c.lowCut = std::clamp(p[kReverbLowCut], 20.0f, 1000.0f);
        c.modulation = pct(p[kReverbModulation]);
        c.width = pct(p[kReverbWidth]);
    } else {
        c.mix = pct(p[kAmbienceMix]);
        c.size = pct(p[kAmbienceSize]);
        c.decay = 0.15f + 0.85f * c.size;  // a room rings longer as it grows (a design choice)
        c.preDelay = std::clamp(p[kAmbiencePreDelay], 0.0f, kMaxPreDelayMs) * msToSamples;
        c.highCut = std::clamp(p[kAmbienceHighCut], 1000.0f, 20000.0f);
        c.lowCut = std::clamp(p[kAmbienceLowCut], 20.0f, 1000.0f);
        c.modulation = 0.2f;
        c.width = pct(p[kAmbienceWidth]);
    }
    return c;
}

// The sample written `delay` samples before the newest one, linearly interpolated
float ReverbEffect::read(const Line& line, float delay) noexcept {
    const int size = static_cast<int>(line.data.size());
    const float d = std::clamp(delay, 0.0f, static_cast<float>(size - 2));
    const int di = static_cast<int>(d);
    const float frac = d - static_cast<float>(di);
    int p0 = line.write - 1 - di;
    if (p0 < 0) p0 += size;
    int p1 = p0 - 1;
    if (p1 < 0) p1 += size;
    const float y0 = line.data[static_cast<size_t>(p0)];
    return y0 + (line.data[static_cast<size_t>(p1)] - y0) * frac;
}

void ReverbEffect::push(Line& line, float x) noexcept {
    line.data[static_cast<size_t>(line.write)] = x;
    if (++line.write == static_cast<int>(line.data.size())) line.write = 0;
}

// Line lengths and loop gains for the current size and decay: each line loses 60 dB in `decay` seconds
void ReverbEffect::updateLoop() noexcept {
    const float msToSamples = static_cast<float>(sampleRate_) * 0.001f;
    const float scale = lineScale(kind_, size_);
    float meanSquare = 0.0f;
    for (size_t k = 0; k < kLines; ++k) {
        length_[k] = kLineMs[k] * scale * msToSamples;
        gain_[k] = std::exp2(-3.0f * kLog2Of10 * length_[k] / (decay_ * static_cast<float>(sampleRate_)));
        meanSquare += gain_[k] * gain_[k];
    }
    meanSquare /= static_cast<float>(kLines);
    // A long tail builds up more energy (1 / (1 - g^2) for noise); half of that rise is taken back so long decays stay usable
    wetGain_ = std::sqrt(std::sqrt(1.0f - meanSquare));
}

void ReverbEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0 || pre_.data.empty()) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const Config c = decode(params);
    const float sr = static_cast<float>(sampleRate_);
    if (first_) {
        size_ = c.size;
        decay_ = c.decay;
        mix_ = c.mix;
        preDelay_ = c.preDelay;
        width_ = c.width;
        first_ = false;
    } else {
        // Size and decay glide over about 100 ms (a size change bends the tail a little, like a delay time)
        const float blockSmooth = 1.0f - std::exp(-static_cast<float>(frames) / (0.1f * sr));
        size_ += (c.size - size_) * blockSmooth;
        decay_ += (c.decay - decay_) * blockSmooth;
    }
    updateLoop();

    // Two channels or more: the room hears their mean and the first two get their own side; one channel gets the mono room
    const bool stereo = channels >= 2;
    const float* inL = input.channels[0];
    const float* inR = input.channels[stereo ? 1 : 0];
    float* outL = output.channels[0];
    float* outR = output.channels[stereo ? 1 : 0];
    for (uint32_t done = 0; done < frames; done += kChunk) {
        const uint32_t n = std::min(kChunk, frames - done);
        processChunk(inL + done, inR + done, outL + done, outR + done, n, stereo, c);
    }
    for (uint32_t ch = 2; ch < channels; ++ch) std::copy(outL, outL + frames, output.channels[ch]);
}

// One chunk, stage by stage over all its samples (the same arithmetic, in the same order per sample, as one sample at a time)
void ReverbEffect::processChunk(const float* inL, const float* inR, float* outL, float* outR, uint32_t n, bool stereo, const Config& c) noexcept {
    const float sr = static_cast<float>(sampleRate_);
    const float gainSmooth = 1.0f - std::exp(-1.0f / (0.010f * sr));
    const float timeSmooth = 1.0f - std::exp(-1.0f / (0.030f * sr));
    const float lowCoeff = 1.0f - std::exp(-kTwoPi * c.lowCut / sr);
    const float highCoeff = 1.0f - std::exp(-kTwoPi * c.highCut / sr);
    const float diffusion = kind_ == Kind::Reverb ? 0.7f : 0.6f;
    const float msToSamples = sr * 0.001f;
    const float modDepth = c.modulation * kModulationMs * msToSamples;
    const float rate0 = 0.43f / sr, rate1 = 0.71f / sr;
    const bool ambience = kind_ == Kind::Ambience;
    const float reflectionScale = (0.25f + 0.75f * size_) * msToSamples;
    const float tailLevel = ambience ? 0.5f : 1.0f;  // the Ambience is mostly its reflections

    // Controls, the cuts on what enters the room, the pre-delay and the early reflections (the pre-delay may be shorter
    // than the chunk, so this part stays sample by sample)
    for (uint32_t i = 0; i < n; ++i) {
        const float x = stereo ? 0.5f * (inL[i] + inR[i]) : inL[i];
        mix_ += (c.mix - mix_) * gainSmooth;
        width_ += (c.width - width_) * gainSmooth;
        preDelay_ += (c.preDelay - preDelay_) * timeSmooth;
        mixAt_[i] = mix_;
        widthAt_[i] = width_;
        lowpassIn_ += (x - lowpassIn_) * highCoeff;
        highpassIn_ += (lowpassIn_ - highpassIn_) * lowCoeff;
        push(pre_, lowpassIn_ - highpassIn_);
        room_[i] = read(pre_, preDelay_);
        float early = 0.0f, earlySide = 0.0f;
        if (ambience) {
            float g = 1.0f;
            for (size_t k = 0; k < kReflections; ++k) {
                const float tap = kReflectionSign[k] * g * read(pre_, preDelay_ + kReflectionMs[k] * reflectionScale);
                early += tap;
                earlySide += kReflectionWall[k] * tap;
                g *= kReflectionFall;
            }
            early *= 0.53f;  // 1 / sqrt(sum of the squared tap gains)
            earlySide *= 0.53f;
        }
        early_[i] = early;
        earlySide_[i] = earlySide;
    }

    // Diffusion: four Schroeder allpasses smear the attack before it enters the loop. Each reads its oldest sample (the
    // whole buffer but a margin of 4), which this chunk has not written yet
    for (Line& line : diffusers_) {
        float* data = line.data.data();
        const int size = static_cast<int>(line.data.size());
        int w = line.write;
        int r = w + 4 < size ? w + 4 : w + 4 - size;
        for (uint32_t i = 0; i < n; ++i) {
            const float d = data[r];
            const float v = room_[i] + diffusion * d;
            data[w] = v;
            room_[i] = d - diffusion * v;
            if (++w == size) w = 0;
            if (++r == size) r = 0;
        }
        line.write = w;
    }

    // The network, one sample at a time with the eight lines side by side: their work is independent, which keeps the FPU
    // busy between the dependent steps of each (an in-order core waits for every result otherwise). Every line is longer
    // than a chunk, so a read never meets this chunk's writes
    float* data[kLines];
    int size[kLines], w[kLines], p0[kLines];
    float frac[kLines], damp[kLines], maxDelay[kLines];
#pragma GCC unroll 8
    for (size_t k = 0; k < kLines; ++k) {
        Line& line = lines_[k];
        data[k] = line.data.data();
        size[k] = static_cast<int>(line.data.size());
        w[k] = line.write;
        damp[k] = line.damp;
        maxDelay[k] = static_cast<float>(size[k] - 2);
        // Even lines have a fixed length: one read position that walks, one interpolation weight for the whole chunk
        const float d = std::clamp(length_[k] - 1.0f, 0.0f, maxDelay[k]);
        const int di = static_cast<int>(d);
        frac[k] = d - static_cast<float>(di);
        p0[k] = w[k] - 1 - di;
        if (p0[k] < 0) p0[k] += size[k];
    }
    const float g0 = gain_[0], g1 = gain_[1], g2 = gain_[2], g3 = gain_[3], g4 = gain_[4], g5 = gain_[5], g6 = gain_[6], g7 = gain_[7];
    const float gains[kLines] = {g0, g1, g2, g3, g4, g5, g6, g7};
    for (uint32_t i = 0; i < n; ++i) {
        const float w0 = modDepth * (1.0f + wave(phase_[0]));
        const float w1 = modDepth * (1.0f + wave(phase_[1]));
        phase_[0] = wrap(phase_[0] + rate0);
        phase_[1] = wrap(phase_[1] + rate1);
        // Lines 1 and 5 follow one wave, 3 and 7 the other, the second of each pair upside down
        const float mod[kLines] = {0.0f, w0, 0.0f, w1, 0.0f, 2.0f * modDepth - w0, 0.0f, 2.0f * modDepth - w1};
        float o[kLines];
#pragma GCC unroll 8
        for (size_t k = 0; k < kLines; ++k) {
            int a = p0[k];
            float f = frac[k];
            if (k % 2 == 1) {
                const float d = std::clamp(length_[k] + mod[k] - 1.0f, 0.0f, maxDelay[k]);
                const int di = static_cast<int>(d);
                f = d - static_cast<float>(di);
                a = w[k] - 1 - di;
                if (a < 0) a += size[k];
            }
            const int b = a == 0 ? size[k] - 1 : a - 1;
            const float y0 = data[k][a];
            o[k] = y0 + (data[k][b] - y0) * f;
            if (k % 2 == 0) p0[k] = a + 1 == size[k] ? 0 : a + 1;
        }
        float tail = 0.0f, tailSide = 0.0f;
#pragma GCC unroll 8
        for (size_t k = 0; k < kLines; ++k) {
            tail += kOutSign[k] * o[k];
            tailSide += kSideSign[k] * o[k];
        }
        tail_[i] = tail;
        tailSide_[i] = tailSide;
        // Orthogonal mix: a fast Walsh-Hadamard transform, normalized (the loop keeps its energy)
#pragma GCC unroll 8
        for (size_t h = 1; h < kLines; h *= 2) {
#pragma GCC unroll 8
            for (size_t a = 0; a < kLines; a += 2 * h) {
#pragma GCC unroll 8
                for (size_t j = a; j < a + h; ++j) {
                    const float u = o[j], v = o[j + h];
                    o[j] = u + v;
                    o[j + h] = u - v;
                }
            }
        }
        const float inject = room_[i] * 0.35355339f;
#pragma GCC unroll 8
        for (size_t k = 0; k < kLines; ++k) {
            damp[k] += (o[k] * 0.35355339f * gains[k] - damp[k]) * highCoeff;  // 0.354 = 1 / sqrt(8)
            data[k][w[k]] = damp[k] + kInSign[k] * inject + 1.0e-20f;            // the offset keeps the loop out of denormals
            w[k] = w[k] + 1 == size[k] ? 0 : w[k] + 1;
        }
    }
#pragma GCC unroll 8
    for (size_t k = 0; k < kLines; ++k) {
        lines_[k].write = w[k];
        lines_[k].damp = damp[k];
    }

    for (uint32_t i = 0; i < n; ++i) {
        const float wet = early_[i] + tailLevel * wetGain_ * tail_[i];
        if (!stereo) {
            outL[i] = inL[i] + mixAt_[i] * wet;
            continue;
        }
        // Mid and side keep the level of each side whatever the width: (mid +- w side) / sqrt(1 + w^2)
        const float side = widthAt_[i] * (earlySide_[i] + tailLevel * wetGain_ * tailSide_[i]);
        const float norm = mixAt_[i] / std::sqrt(1.0f + widthAt_[i] * widthAt_[i]);
        outL[i] = inL[i] + norm * (wet + side);
        outR[i] = inR[i] + norm * (wet - side);
    }
}

CostEstimate ReverbEffect::estimateCost() const {
    CostEstimate c;
    c.name = kind_ == Kind::Reverb ? "reverb" : "ambience";
    // ASSUMED: interpolated line reads, loop damping, allpasses and smoothing; the Hadamard mix counts as other operations
    c.macsPerSample = 12.0 + 2.0 * kDiffusers + 6.0 * kLines + (kind_ == Kind::Ambience ? 4.0 * kReflections : 0.0);
    c.otherOpsPerSample = 40.0 + 24.0 + (kind_ == Kind::Ambience ? 2.0 * kReflections : 0.0);
    double samples = (kMaxPreDelayMs + (kind_ == Kind::Ambience ? kMaxReflectionMs : 0.0f)) * 48.0;
    for (float ms : kDiffuserMs) samples += ms * 48.0;
    for (float ms : kLineMs) samples += (ms * lineScale(kind_, 1.0f) + 2.0 * kModulationMs) * 48.0;
    c.stateBytes = static_cast<uint64_t>(samples * sizeof(float));
    return c;
}

}  // namespace jamzero::dsp
