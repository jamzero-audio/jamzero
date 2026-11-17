#include "audionode/dsp/stage_slot.hpp"

#include <algorithm>
#include <cstring>

#include "audionode/dsp/stage_registry.hpp"

namespace audionode::dsp {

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
    if (!mix_.isSmoothing() && mix_.current() == 0.0f) {
        innerActive_ = false;
        for (uint32_t c = 0; c < channels; ++c) {
            if (output.channels[c] != input.channels[c]) std::memcpy(output.channels[c], input.channels[c], frames * sizeof(float));
        }
        return;
    }

    if (!innerActive_) {
        active_->reset();
        innerActive_ = true;
    }
    readParams(active_->type(), cache_);  // keeps the last values while another type owns the slot's parameters

    if (!mix_.isSmoothing() && mix_.current() == 1.0f) {
        active_->process(input, output, cache_);
        return;
    }

    float* wetPtrs[kMaxChannels];
    for (uint32_t c = 0; c < channels; ++c) {
        wetPtrs[c] = scratch_.data() + static_cast<size_t>(c) * maxBlock_;
        std::memcpy(wetPtrs[c], input.channels[c], frames * sizeof(float));
    }
    AudioBlock wet{wetPtrs, channels, frames, input.samplePosition};
    active_->process(ConstAudioBlock(wet), wet, cache_);

    for (uint32_t i = 0; i < frames; ++i) ramp_[i] = mix_.next();
    for (uint32_t c = 0; c < channels; ++c) {
        const float* dry = input.channels[c];
        const float* w = wetPtrs[c];
        float* out = output.channels[c];
        for (uint32_t i = 0; i < frames; ++i) out[i] = dry[i] + (w[i] - dry[i]) * ramp_[i];
    }
}

}  // namespace audionode::dsp
