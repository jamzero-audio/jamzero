#include "audionode/guitar/guitar_chain.hpp"

#include <algorithm>
#include <cstring>

#include "audionode/dsp/stage_registry.hpp"

namespace audionode::guitar {

GuitarChain::GuitarChain(const dsp::ConvolverConfig& convolver) : cab_(convolver) {}

void GuitarChain::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    trim_.prepare(sampleRate, maxBlockSize);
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
    gateBypass_.reset();
    ampBypass_.reset();
    cabBypass_.reset();
    eqBypass_.reset();
    for (auto& slot : slots_) slot.reset();
    outputGain_.reset();
}

uint32_t GuitarChain::latencySamples() const noexcept {
    return gateBypass_.latencySamples() + ampBypass_.latencySamples() + cabBypass_.latencySamples() +
           eqBypass_.latencySamples();
}

void GuitarChain::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    const uint32_t frames = std::min(input.frames, output.frames);
    output.frames = frames;
    output.samplePosition = input.samplePosition;
    for (uint32_t c = 0; c < channels; ++c) {
        if (output.channels[c] != input.channels[c]) std::memcpy(output.channels[c], input.channels[c], frames * sizeof(float));
    }

    // Every stage works in place on the output block
    trim_.process(ConstAudioBlock(output), output);
    gateBypass_.process(ConstAudioBlock(output), output);
    for (size_t i = 0; i < kMaxStagesPerZone; ++i) slots_[i].process(ConstAudioBlock(output), output);
    ampBypass_.process(ConstAudioBlock(output), output);
    cabBypass_.process(ConstAudioBlock(output), output);
    eqBypass_.process(ConstAudioBlock(output), output);
    for (size_t i = kMaxStagesPerZone; i < slots_.size(); ++i) slots_[i].process(ConstAudioBlock(output), output);
    outputGain_.process(ConstAudioBlock(output), output);
}

void GuitarChain::applyPreset(const GuitarPreset& preset) {
    preset_ = preset;
    trim_.setGainDb(preset.inputTrimDb);
    gate_.setParams(preset.gate);
    gateBypass_.setBypassed(!preset.gateEnabled);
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
    if (preset_.gateEnabled) {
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

}  // namespace audionode::guitar
