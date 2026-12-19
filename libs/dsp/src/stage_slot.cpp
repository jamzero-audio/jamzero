#include "jamzero/dsp/stage_slot.hpp"

#include <algorithm>
#include <cstring>

#include "jamzero/dsp/stage_registry.hpp"

namespace jamzero::dsp {

namespace {

// A mono effect's output on every channel (not every effect copies its first channel itself)
void copyFirst(AudioBlock& block, uint32_t channels, uint32_t frames) noexcept {
    for (uint32_t c = 1; c < channels; ++c) {
        if (block.channels[c] != block.channels[0]) std::memcpy(block.channels[c], block.channels[0], frames * sizeof(float));
    }
}

}  // namespace

StageSlot::~StageSlot() {
    delete active_;
    delete incoming_;
}

void StageSlot::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    maxBlock_ = maxBlockSize;
    mix_.prepare(sampleRate, 0.010);
    scratch_.assign(static_cast<size_t>(kMaxChannels) * maxBlockSize, 0.0f);
    ramp_.assign(maxBlockSize, 0.0f);
    for (auto& p : params_) p.store(0.0f, std::memory_order_relaxed);
    reset();
}

void StageSlot::reset() noexcept {
    mix_.setCurrentAndTarget(0.0f);
    innerActive_ = false;
    stereoOut_ = false;
    if (active_) active_->reset();
}

bool StageSlot::install(std::unique_ptr<StageEffect> effect) {
    if (!effect) effect = makeStageEffect(StageType::None);
    installedType_ = effect->type();
    return handoff_.publish(std::move(effect));
}

void StageSlot::setParams(StageType type, const StageParams& params) noexcept {
    // The tag goes first: an effect of another type stops reading before the values change
    paramsType_.store(static_cast<uint8_t>(type), std::memory_order_release);
    for (int i = 0; i < kMaxStageParams; ++i) params_[i].store(params[static_cast<size_t>(i)], std::memory_order_relaxed);
}

bool StageSlot::readParams(StageType type, StageParams& out) const noexcept {
    if (paramsType_.load(std::memory_order_acquire) != static_cast<uint8_t>(type)) return false;
    for (int i = 0; i < kMaxStageParams; ++i) out[static_cast<size_t>(i)] = params_[i].load(std::memory_order_relaxed);
    return paramsType_.load(std::memory_order_acquire) == static_cast<uint8_t>(type);
}

void StageSlot::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const uint32_t frames = std::min(input.frames, maxBlock_);
    const uint32_t channels = std::min({input.channelCount, output.channelCount, kMaxChannels});
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    // A new effect waits for the old one to fade out (an empty slot takes it at once)
    if (StageEffect* fresh = handoff_.takeNewest()) {
        handoff_.retire(incoming_);
        incoming_ = fresh;
    }
    const bool faded = !mix_.isSmoothing() && mix_.current() == 0.0f;
    if (incoming_ && (active_ == nullptr || faded)) {
        handoff_.retire(active_);
        active_ = incoming_;
        incoming_ = nullptr;
        innerActive_ = false;
        readParams(active_->type(), cache_);
    }

    const bool wanted = enabled_.load(std::memory_order_relaxed) && active_ != nullptr && incoming_ == nullptr &&
                        active_->type() != StageType::None;
    mix_.setTarget(wanted ? 1.0f : 0.0f);

    // Fully bypassed: the dry signal passes without running the effect
    const bool stereoIn = stereoIn_ && channels >= 2;
    if (!mix_.isSmoothing() && mix_.current() == 0.0f) {
        innerActive_ = false;
        stereoOut_ = stereoIn;
        for (uint32_t c = 0; c < channels; ++c) {
            if (output.channels[c] != input.channels[c]) std::memcpy(output.channels[c], input.channels[c], frames * sizeof(float));
        }
        return;
    }

    if (!innerActive_) {
        active_->reset();
        innerActive_ = true;
    }
    active_->setSongCue(cue_);
    readParams(active_->type(), cache_);  // keeps the last values while another type owns the slot's parameters
    const bool effectStereo = channels >= 2 && (active_->stereoOutput() || (stereoIn && active_->perChannel()));
    const uint32_t ran = active_->perChannel() && !effectStereo ? 1 : channels;  // channels the effect runs on
    const bool downmix = stereoIn && !effectStereo;  // a mono effect hears the mean of a stereo input

    if (!mix_.isSmoothing() && mix_.current() == 1.0f) {
        stereoOut_ = effectStereo;
        if (downmix) {
            for (uint32_t i = 0; i < frames; ++i) output.channels[0][i] = 0.5f * (input.channels[0][i] + input.channels[1][i]);
            active_->process(ConstAudioBlock(output), output, cache_);
        } else {
            AudioBlock part{output.channels, ran, frames, input.samplePosition};
            active_->process(ConstAudioBlock{input.channels, ran, frames, input.samplePosition}, part, cache_);
        }
        if (!effectStereo) copyFirst(output, channels, frames);
        return;
    }
    stereoOut_ = effectStereo || stereoIn;

    float* wetPtrs[kMaxChannels];
    for (uint32_t c = 0; c < channels; ++c) {
        wetPtrs[c] = scratch_.data() + static_cast<size_t>(c) * maxBlock_;
        std::memcpy(wetPtrs[c], input.channels[c], frames * sizeof(float));
    }
    if (downmix) {
        for (uint32_t i = 0; i < frames; ++i) wetPtrs[0][i] = 0.5f * (wetPtrs[0][i] + wetPtrs[1][i]);
    }
    AudioBlock wet{wetPtrs, ran, frames, input.samplePosition};
    active_->process(ConstAudioBlock(wet), wet, cache_);
    if (!effectStereo) copyFirst(wet, channels, frames);

    for (uint32_t i = 0; i < frames; ++i) ramp_[i] = mix_.next();
    for (uint32_t c = 0; c < channels; ++c) {
        const float* dry = input.channels[c];
        const float* w = wetPtrs[c];
        float* out = output.channels[c];
        for (uint32_t i = 0; i < frames; ++i) out[i] = dry[i] + (w[i] - dry[i]) * ramp_[i];
    }
}

}  // namespace jamzero::dsp
