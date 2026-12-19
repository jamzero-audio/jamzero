#include "jamzero/guitar/guitar_chain.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "jamzero/dsp/stage_registry.hpp"
#include "jamzero/guitar/effect_table.hpp"

namespace jamzero::guitar {

namespace {

// True when the amp model reduces noise itself and is on: a FIR profile whose noise gate knob is at 1 or more (of 10; below
// it hardly acts: Kemper conversions often hold 0.12, a threshold near -100 dBFS)
bool ampReducesNoise(const GuitarPreset& p) noexcept {
    if (!p.ampEnabled) return false;
    const EffectInfo& knobs = ampKnobsInfo();
    for (int i = 0; i < std::min(p.amp.count, knobs.paramCount); ++i) {
        if (std::strcmp(knobs.params[i].key, "noise_gate") == 0) return p.amp.values[static_cast<size_t>(i)] >= 1.0f;
    }
    return false;
}

}  // namespace

GuitarChain::GuitarChain(const dsp::ConvolverConfig& convolver) : cab_(convolver) {}

GuitarChain::~GuitarChain() { delete song_; }

const dsp::SongCue* GuitarChain::songCue() noexcept {
    if (dsp::SongMap* next = songs_.takeNewest()) {
        songs_.retire(song_);
        song_ = next;
    }
    double frame = 0.0;
    if (!song_ || song_->anchors.empty() || !playhead_ || !songPlaying_.load(std::memory_order_relaxed) || !playhead_->playhead(frame)) return nullptr;
    cue_.song = song_;
    cue_.step = song_->stepAt(frame, cue_.stepsPerFrame);
    return &cue_;
}

void GuitarChain::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    trim_.prepare(sampleRate, maxBlockSize);
    reducerBypass_.prepare(sampleRate, maxBlockSize);
    gateBypass_.prepare(sampleRate, maxBlockSize);  // also prepares the wrapped processors
    ampBypass_.prepare(sampleRate, maxBlockSize);
    cabBypass_.prepare(sampleRate, maxBlockSize);
    eqBypass_.prepare(sampleRate, maxBlockSize);
    for (auto& slot : slots_) slot.prepare(sampleRate, maxBlockSize);
    sampleRate_ = sampleRate;
    maxBlock_ = maxBlockSize;
    outputGain_.prepare(sampleRate, maxBlockSize);
}

void GuitarChain::reset() noexcept {
    trim_.reset();
    reducerBypass_.reset();
    gateBypass_.reset();
    ampBypass_.reset();
    cabBypass_.reset();
    eqBypass_.reset();
    for (auto& slot : slots_) slot.reset();
    outputGain_.reset();
}

uint32_t GuitarChain::latencySamples() const noexcept {
    return reducerBypass_.latencySamples() + gateBypass_.latencySamples() + ampBypass_.latencySamples() + cabBypass_.latencySamples() +
           eqBypass_.latencySamples();
}

void GuitarChain::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    const uint32_t frames = std::min(input.frames, output.frames);
    output.frames = frames;
    output.samplePosition = input.samplePosition;
    if (channels == 0) return;
    if (output.channels[0] != input.channels[0]) std::memcpy(output.channels[0], input.channels[0], frames * sizeof(float));

    // The guitar is the first channel. The fixed stages run on it alone; a stereo stage makes the first two channels differ
    // until the next mono stage, which hears their mean. Every stage works in place on the output block.
    float* const* ch = output.channels;
    AudioBlock mono{ch, 1, frames, output.samplePosition};
    AudioBlock pair{ch, std::min<uint32_t>(channels, 2u), frames, output.samplePosition};
    bool stereo = false;
    auto toMono = [&]() noexcept {
        if (!stereo) return;
        for (uint32_t i = 0; i < frames; ++i) ch[0][i] = 0.5f * (ch[0][i] + ch[1][i]);
        stereo = false;
    };
    auto fixed = [&](AudioProcessor& p) noexcept {
        toMono();
        p.process(ConstAudioBlock(mono), mono);
    };
    const dsp::SongCue* const cue = songCue();
    auto stage = [&](dsp::StageSlot& slot) noexcept {
        slot.setSongCue(cue);
        if (!stereo && pair.channelCount > 1) std::memcpy(ch[1], ch[0], frames * sizeof(float));
        slot.setStereoInput(stereo);
        slot.process(ConstAudioBlock(pair), pair);
        stereo = slot.stereoOutput();
    };

    fixed(trim_);
    reducer_.setFollowingGainDb(following_);
    fixed(reducerBypass_);
    fixed(gateBypass_);
    float before = 0.0f;
    for (uint32_t i = 0; i < frames; ++i) before += ch[0][i] * ch[0][i];
    for (size_t i = 0; i < kMaxStagesPerZone; ++i) stage(slots_[i]);
    fixed(ampBypass_);
    measureFollowingGain(ch[0], before, frames);
    fixed(cabBypass_);
    fixed(eqBypass_);
    for (size_t i = kMaxStagesPerZone; i < slots_.size(); ++i) stage(slots_[i]);
    if (stereo) {
        outputGain_.process(ConstAudioBlock(pair), pair);
    } else {
        outputGain_.process(ConstAudioBlock(mono), mono);
        if (channels > 1) std::memcpy(ch[1], ch[0], frames * sizeof(float));
    }
    for (uint32_t c = 2; c < channels; ++c) std::memcpy(ch[c], ch[0], frames * sizeof(float));
}

// The gain of what follows the noise block, from blocks whose level there is quiet but not silent (between -90 and -40 dBFS:
// ASSUMED the range where noise and the tails of notes live); a slow average in dB, so a note does not move it
void GuitarChain::measureFollowingGain(const float* x, float before, uint32_t frames) noexcept {
    if (frames == 0) return;
    float after = 0.0f;
    for (uint32_t i = 0; i < frames; ++i) after += x[i] * x[i];
    const float meanBefore = before / static_cast<float>(frames);
    constexpr float kLow = 1e-9f, kHigh = 1e-4f;  // -90 and -40 dBFS in power
    if (meanBefore < kLow || meanBefore > kHigh || after <= 0.0f) return;
    const float db = std::clamp(10.0f * std::log10(after / before), -20.0f, 80.0f);
    following_ += 0.01f * (db - following_);  // about 130 ms at 64 frames and 48 kHz
    followingDb_.store(following_, std::memory_order_relaxed);
}

void GuitarChain::applyPreset(const GuitarPreset& preset) {
    preset_ = preset;
    trim_.setGainDb(preset.inputTrimDb);
    // The noise block: the reduction stands aside when the amp model runs its own (a FIR profile's noise gate knob)
    reducer_.setParams(preset.noise);
    reducerBypass_.setBypassed(!preset.noiseEnabled || preset.noise.reduction <= 0.0f || ampReducesNoise(preset));
    gate_.setParams(preset.gate);
    gateBypass_.setBypassed(!(preset.noiseEnabled && preset.gateEnabled));
    ampBypass_.setBypassed(!preset.ampEnabled);
    if (preset.amp.count > 0) amp_.setKnobs(preset.amp.values.data(), preset.amp.count);
    cabBypass_.setBypassed(!preset.cabEnabled);
    for (size_t band = 0; band < preset.eq.size(); ++band) eq_.setBand(band, preset.eq[band]);
    eqBypass_.setBypassed(!preset.eqEnabled);
    outputGain_.setGainDb(preset.outputGainDb);
    applyStages(preset.pre, 0);
    applyStages(preset.post, kMaxStagesPerZone);
}

// Builds the effects whose type changed (control thread) and hands the settings of every slot over
void GuitarChain::applyStages(const StageList& list, size_t firstSlot) {
    for (size_t i = 0; i < kMaxStagesPerZone; ++i) {
        dsp::StageSlot& slot = slots_[firstSlot + i];
        const bool used = static_cast<int>(i) < list.count;
        const StageSettings stage = used ? list.items[i] : StageSettings{};
        if (slot.installedType() != stage.type) {
            auto effect = dsp::makeStageEffect(stage.type);
            effect->prepare(sampleRate_, maxBlock_);
            slot.install(std::move(effect));
        }
        slot.setParams(stage.type, stage.params);
        slot.setEnabled(used && stage.enabled && stage.type != dsp::StageType::None);
    }
}

CostEstimate GuitarChain::estimateCost() const {
    CostEstimate total;
    total.name = "guitar_chain";
    CostEstimate gains;
    gains.macsPerSample = 2.0;  // input trim and output gain
    total += gains;
    if (preset_.noiseEnabled && preset_.noise.reduction > 0.0f && !ampReducesNoise(preset_)) {
        CostEstimate noise;
        noise.otherOpsPerSample = 25.0;  // two detectors, the hum memory and two one-poles
        noise.stateBytes = static_cast<size_t>(sampleRate_ / 50) * sizeof(float);
        total += noise;
    }
    {
        CostEstimate measure;
        measure.macsPerSample = 2.0;  // the power before and after, for the gain the reduction follows
        total += measure;
    }
    if (preset_.noiseEnabled && preset_.gateEnabled) {
        CostEstimate gate;
        gate.otherOpsPerSample = 10.0;  // envelope follower, hysteresis and gain smoothing
        total += gate;
    }
    for (const StageList* list : {&preset_.pre, &preset_.post}) {
        for (int i = 0; i < list->count; ++i) {
            if (list->items[static_cast<size_t>(i)].enabled) total += dsp::estimateStageCost(list->items[static_cast<size_t>(i)].type, sampleRate_);
        }
    }
    if (preset_.ampEnabled) total += amp_.estimateCost();
    if (preset_.cabEnabled) total += cab_.estimateCost();
    if (preset_.eqEnabled) {
        CostEstimate eq;
        eq.macsPerSample = 15.0;  // three biquads, five MACs each
        eq.stateBytes = 3 * 2 * sizeof(float) * kMaxChannels;
        total += eq;
    }
    total.name = "guitar_chain";
    return total;
}

}  // namespace jamzero::guitar
