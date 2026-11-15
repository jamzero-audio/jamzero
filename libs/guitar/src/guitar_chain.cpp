#include "audionode/guitar/guitar_chain.hpp"

#include <algorithm>
#include <cstring>

namespace audionode::guitar {

GuitarChain::GuitarChain(const dsp::ConvolverConfig& convolver) : cab_(convolver) {}

void GuitarChain::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    trim_.prepare(sampleRate, maxBlockSize);
    gateBypass_.prepare(sampleRate, maxBlockSize);  // also prepares the wrapped processors
    whammyBypass_.prepare(sampleRate, maxBlockSize);
    ampBypass_.prepare(sampleRate, maxBlockSize);
    cabBypass_.prepare(sampleRate, maxBlockSize);
    eqBypass_.prepare(sampleRate, maxBlockSize);
    outputGain_.prepare(sampleRate, maxBlockSize);
}

void GuitarChain::reset() noexcept {
    trim_.reset();
    gateBypass_.reset();
    whammyBypass_.reset();
    ampBypass_.reset();
    cabBypass_.reset();
    eqBypass_.reset();
    outputGain_.reset();
}

uint32_t GuitarChain::latencySamples() const noexcept {
    return gateBypass_.latencySamples() + whammyBypass_.latencySamples() + ampBypass_.latencySamples() + cabBypass_.latencySamples() +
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
    whammyBypass_.process(ConstAudioBlock(output), output);
    ampBypass_.process(ConstAudioBlock(output), output);
    cabBypass_.process(ConstAudioBlock(output), output);
    eqBypass_.process(ConstAudioBlock(output), output);
    outputGain_.process(ConstAudioBlock(output), output);
}

void GuitarChain::applyPreset(const GuitarPreset& preset) {
    preset_ = preset;
    trim_.setGainDb(preset.inputTrimDb);
    gate_.setParams(preset.gate);
    gateBypass_.setBypassed(!preset.gateEnabled);
    whammy_.setParams(preset.whammy);
    whammyBypass_.setBypassed(!preset.whammyEnabled);
    ampBypass_.setBypassed(!preset.ampEnabled);
    cabBypass_.setBypassed(!preset.cabEnabled);
    for (size_t band = 0; band < preset.eq.size(); ++band) eq_.setBand(band, preset.eq[band]);
    eqBypass_.setBypassed(!preset.eqEnabled);
    outputGain_.setGainDb(preset.outputGainDb);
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
    if (preset_.whammyEnabled) {
        CostEstimate whammy;
        whammy.macsPerSample = 40.0;  // ASSUMED: lowpass, cubic read, crossfade, decimation and the amortized splice search
        whammy.otherOpsPerSample = 6.0;
        whammy.stateBytes = 40 * 1024;  // delay line, decimated copy and search scores
        total += whammy;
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
