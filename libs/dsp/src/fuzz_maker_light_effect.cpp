// Fuzz Maker stage, light engine (JAMZERO_FUZZ_MAKER_LIGHT): the same circuit solved with 6 unknowns per step (fuzz_light/ffl.hpp),
// at the device rate. Fits the ESP32-P4, which cannot run the full solver (fuzz_maker_effect.cpp).
#include <algorithm>
#include <cmath>
#include <new>

#if JAMZERO_FUZZ_IRAM
#define FFL_SECTION __attribute__((section(".iram1.fuzz_refused")))  // the solver's fallback (a template: its own section)
#define FUZZ_PROCESS_SECTION __attribute__((section(".iram1.fuzz_process")))
#else
#define FUZZ_PROCESS_SECTION
#endif
#define FFL_NC 4
#define FFL_SUB1 8  // a refused step is redone as 8 backward-Euler substeps, never split further: bounds the worst block
#define FFL_EXP_TABLE 1
#include "fuzz_light/ffl.hpp"
#include "jamzero/dsp/fuzz_maker_effect.hpp"
#include "jamzero/dsp/half_band.hpp"

namespace jamzero::dsp {

namespace {

constexpr int kOversampling = 1;  // the board measured 65-70% of a block at 2x: the circuit runs at the device rate
constexpr float kMinDb = -48.0f, kMaxDb = 24.0f;
// Largest knob move per block (64 frames: a full turn in about 70 ms); the matrices are rebuilt only while a knob moves
constexpr double kKnobSlew = 0.2;

float dbToLinear(float db) { return std::pow(10.0f, std::clamp(db, kMinDb, kMaxDb) / 20.0f); }

}  // namespace

struct FuzzMakerEffect::Engine {
    ffl::Core<float> core;
    ffl::Core<float>::State rest;  // the circuit at rest: where a diverged one, or a reset, starts again
    HalfBand<5> up{kHalfBandSteep}, down{kHalfBandSteep};
    double h = 0, knobs[5] = {5, 5, 5, 5, 5};  // volume, gate, comp, drive, stab as the circuit has them now
    float dc = 0, dcCoef = 0;
    bool dcFirst = true;
    int pendingFallback = 0;  // blocks until the fallback matrices follow the knobs (rebuilt once a knob rests)
};

namespace {
// The first engine lives in static memory: on the ESP32-P4 a heap block over 1 KiB goes to PSRAM, behind the cache
alignas(64) unsigned char gPool[sizeof(FuzzMakerEffect::Engine)];
bool gPoolUsed = false;
}  // namespace

void FuzzMakerEffect::EngineDelete::operator()(Engine* e) const noexcept {
    if (!e) return;
    if (reinterpret_cast<unsigned char*>(e) == gPool) e->~Engine(), gPoolUsed = false;
    else delete e;
}

FuzzMakerEffect::FuzzMakerEffect() = default;
FuzzMakerEffect::~FuzzMakerEffect() = default;

void FuzzMakerEffect::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    maxBlock_ = maxBlockSize;
    in_.assign(maxBlockSize, 0.0f);
    out_.assign(maxBlockSize, 0.0f);
    engine_.reset();
    if (!gPoolUsed) gPoolUsed = true, engine_.reset(new (gPool) Engine());
    else engine_.reset(new Engine());
    const double rate = static_cast<double>(sampleRate) * kOversampling;
    engine_->h = 1.0 / rate;
    engine_->dcCoef = static_cast<float>(1.0 / (1.8 * rate));  // C5 into its 180k load
    engine_->core.no_sub2 = true;
    engine_->core.sub_it = 10;  // enough for every substep at usual knobs, for the same load; 4 left some unconverged
    engine_->core.set(engine_->knobs, engine_->h);  // the rest point (heavy: here, not on the audio thread)
    engine_->core.save(engine_->rest);
    reset();
}

void FuzzMakerEffect::reset() noexcept {
    first_ = true;
    if (!engine_) return;
    engine_->core.load(engine_->rest);
    engine_->up.reset();
    engine_->down.reset();
    engine_->dcFirst = true;
}

long FuzzMakerEffect::solverFailures() const noexcept { return engine_ ? engine_->core.st.fails : 0; }

FUZZ_PROCESS_SECTION void FuzzMakerEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min({input.frames, output.frames, maxBlock_});
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (!engine_ || channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;
    Engine& e = *engine_;

    const float inTarget = dbToLinear(params[kInput]);
    const float outTarget = dbToLinear(params[kOutput]);
    const double target[5] = {params[kVolume], params[kGate], params[kComp], params[kDrive], params[kStab]};
    bool moved = false;
    for (int k = 0; k < 5; ++k) {
        const double t = std::clamp(target[k], 0.0, 10.0);
        const double next = first_ ? t : e.knobs[k] + std::clamp(t - e.knobs[k], -kKnobSlew, kKnobSlew);
        if (next != e.knobs[k]) e.knobs[k] = next, moved = true;
    }
    // While a knob moves only the step's matrices follow it (one build a block); the fallback ones follow once it rests
    if (moved) e.core.retuneStep(e.knobs, e.h), e.pendingFallback = 1;
    else if (e.pendingFallback) e.core.retuneFallback(e.knobs, e.h), e.pendingFallback = 0;
    if (first_) {
        inGain_ = inTarget;
        outGain_ = outTarget;
        first_ = false;
    }

    const float* in = input.channels[0];
    const float invFrames = 1.0f / static_cast<float>(frames);
    const float inStep = (inTarget - inGain_) * invFrames;
    const float outStep = (outTarget - outGain_) * invFrames;
    float gi = inGain_, go = outGain_;
    float* out0 = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        gi += inStep;
        go += outStep;
        const float raw = e.core.step(in[i] * gi);
        const float v = raw < 0.0f ? 0.0f : raw > 9.0f ? 9.0f : raw;  // no circuit leaves its 9 V supply: a step that did not converge can
        if (!std::isfinite(v)) {  // a bad input sample or a diverged circuit would stay in the capacitors for good
            e.core.load(e.rest);
            e.dcFirst = true;
            out0[i] = 0.0f;
            continue;
        }
        if (e.dcFirst) e.dc = v, e.dcFirst = false;
        e.dc += (v - e.dc) * e.dcCoef;
        out0[i] = (v - e.dc) * go;
    }
    inGain_ = inTarget;
    outGain_ = outTarget;
    for (uint32_t ch = 1; ch < channels; ++ch) std::copy(out0, out0 + frames, output.channels[ch]);
}

CostEstimate FuzzMakerEffect::estimateCost() const {
    CostEstimate c;
    c.name = "fuzz_maker";
    // ASSUMED: about 3800 cycles per sample, from the light engine's benchmark in the ESP32-P4 emulator (37 to 54 % of a 64-sample block
    // at 400 MHz with a guitar, worst block 113 %); emulator figures, a lower bound of silicon timing, not measured on the board yet.
    c.otherOpsPerSample = 3800.0;
    c.stateBytes = sizeof(Engine);
    c.scratchBytes = 2ull * maxBlock_ * sizeof(float);
    return c;
}

}  // namespace jamzero::dsp
