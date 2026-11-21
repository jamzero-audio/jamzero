#include "audionode/dsp/fuzz_factory_effect.hpp"

#include <algorithm>
#include <cmath>

#include "fuzz_factory/fuzz_engine.hpp"

namespace audionode::dsp {

namespace {

constexpr int kOversampling = 2;
constexpr float kMinDb = -48.0f, kMaxDb = 24.0f;

float dbToLinear(float db) { return std::pow(10.0f, std::clamp(db, kMinDb, kMaxDb) / 20.0f); }

fuzz::Knobs knobsOf(const StageParams& p) {
    fuzz::Knobs k;
    k.V = std::clamp(p[FuzzFactoryEffect::kVolume], 0.0f, 10.0f);
    k.G = std::clamp(p[FuzzFactoryEffect::kGate], 0.0f, 10.0f);
    k.C = std::clamp(p[FuzzFactoryEffect::kComp], 0.0f, 10.0f);
    k.D = std::clamp(p[FuzzFactoryEffect::kDrive], 0.0f, 10.0f);
    k.S = std::clamp(p[FuzzFactoryEffect::kStab], 0.0f, 10.0f);
    return k;
}

}  // namespace

struct FuzzFactoryEffect::Engine {
    fuzz::EngineT<float> circuit;
    Engine(double sampleRate) : circuit(sampleRate, kOversampling) {}
};

FuzzFactoryEffect::FuzzFactoryEffect() = default;
FuzzFactoryEffect::~FuzzFactoryEffect() = default;

void FuzzFactoryEffect::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    maxBlock_ = maxBlockSize;
    in_.assign(maxBlockSize, 0.0f);
    out_.assign(maxBlockSize, 0.0f);
    engine_ = std::make_unique<Engine>(static_cast<double>(sampleRate));
    reset();
}

void FuzzFactoryEffect::reset() noexcept {
    first_ = true;
    if (engine_) engine_->circuit.recover();
}

long FuzzFactoryEffect::solverFailures() const noexcept { return engine_ ? engine_->circuit.failures() : 0; }

void FuzzFactoryEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min({input.frames, output.frames, maxBlock_});
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (!engine_ || channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float inTarget = dbToLinear(params[kInput]);
    const float outTarget = dbToLinear(params[kOutput]);
    if (first_) {
        // The circuit starts from the DC point of the knobs it is given, and the levels start where they are set
        engine_->circuit.set_knobs_now(knobsOf(params));
        engine_->circuit.recover();
        inGain_ = inTarget;
        outGain_ = outTarget;
        first_ = false;
    }
    engine_->circuit.set_target(knobsOf(params));

    // Linear ramps over the block keep a moved level from clicking
    const float* in = input.channels[0];
    const float invFrames = 1.0f / static_cast<float>(frames);
    const float inStep = (inTarget - inGain_) * invFrames;
    float g = inGain_;
    for (uint32_t i = 0; i < frames; ++i) {
        g += inStep;
        in_[i] = in[i] * g;
    }
    inGain_ = inTarget;

    engine_->circuit.process(in_.data(), out_.data(), static_cast<int>(frames));

    float* out0 = output.channels[0];
    const float outStep = (outTarget - outGain_) * invFrames;
    g = outGain_;
    for (uint32_t i = 0; i < frames; ++i) {
        g += outStep;
        out0[i] = out_[i] * g;
    }
    outGain_ = outTarget;
    for (uint32_t ch = 1; ch < channels; ++ch) std::copy(out0, out0 + frames, output.channels[ch]);
}

CostEstimate FuzzFactoryEffect::estimateCost() const {
    CostEstimate c;
    c.name = "fuzz_factory";
    // ASSUMED: about 9000 cycles per sample, from the fuzz-factory benchmark in the ESP32-P4 emulator (95 to 114 % of a 64-sample block at 400 MHz, worst block 185 %);
    // emulator figures, a lower bound of silicon timing, not measured here. On the host (Apple silicon) it is about 3 % of a block.
    c.otherOpsPerSample = 9000.0;
    c.stateBytes = sizeof(Engine);
    c.scratchBytes = 2ull * maxBlock_ * sizeof(float);
    return c;
}

}  // namespace audionode::dsp
