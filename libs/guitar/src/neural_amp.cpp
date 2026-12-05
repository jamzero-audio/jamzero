#include "jamzero/guitar/neural_amp.hpp"

#include <algorithm>
#include <cstring>

#include "jamzero/denormals.hpp"

namespace jamzero::guitar {

NeuralAmp::NeuralAmp() = default;

NeuralAmp::~NeuralAmp() {
    delete active_;
    delete incoming_;
    handoff_.reclaim();
}

void NeuralAmp::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    sampleRate_ = sampleRate;
    fadeTotal_ = std::max<uint32_t>(1, static_cast<uint32_t>(sampleRate * fadeMs_ * 0.001));
    holdTotal_ = static_cast<uint32_t>(sampleRate * holdMs_ * 0.001);
    scratchOld_.assign(maxBlockSize, 0.0f);
    scratchNew_.assign(maxBlockSize, 0.0f);
}

void NeuralAmp::reset() noexcept {
    if (active_) active_->reset();
    if (incoming_) incoming_->reset();
}

bool NeuralAmp::installModel(std::unique_ptr<NeuralModel> model, std::string* error) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    if (!model) return fail("no model");
    if (sampleRate_ == 0) return fail("amp is not prepared");
    const NeuralModelInfo& info = model->info();
    if (info.trainedSampleRate != 0 && info.trainedSampleRate != sampleRate_) {
        return fail("model was trained at a different sample rate");
    }
    model->reset();
    const NeuralModelInfo installed = info;
    std::shared_ptr<ModelControls> controls = model->controls();
    if (!handoff_.publish(std::move(model))) return fail("too many pending models");
    controls_ = std::move(controls);
    estimate_ = estimateNeuralModelCost(installed);
    return true;
}

void NeuralAmp::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const uint32_t frames = std::min({input.frames, output.frames, static_cast<uint32_t>(scratchOld_.size())});
    if (input.channelCount == 0 || output.channelCount == 0 || frames == 0) return;

    ScopedNoDenormals noDenormals;

    if (phase_ == Phase::Idle && incoming_ == nullptr) {
        NeuralModel* fresh = handoff_.takeNewest();
        if (fresh != nullptr) {
            incoming_ = fresh;
            fadeDone_ = 0;
            phase_ = active_ != nullptr ? Phase::FadingOut : Phase::Blending;
        }
    }

    const float* x = input.channels[0];
    float* y = output.channels[0];
    const float total = static_cast<float>(fadeTotal_);

    if (phase_ == Phase::Blending) {
        // First model: the dry signal crossfades into it (no second model runs, so the cost does not double)
        float* dry = scratchOld_.data();
        float* wet = scratchNew_.data();
        std::memcpy(dry, x, frames * sizeof(float));
        incoming_->process(x, wet, frames);
        for (uint32_t i = 0; i < frames; ++i) {
            const uint32_t pos = fadeDone_ + i + 1;
            const float w = pos >= fadeTotal_ ? 1.0f : static_cast<float>(pos) / total;
            y[i] = dry[i] * (1.0f - w) + wet[i] * w;
        }
        fadeDone_ += frames;
        if (fadeDone_ >= fadeTotal_) {
            active_ = incoming_;
            incoming_ = nullptr;
            phase_ = Phase::Idle;
            hasModel_.store(true, std::memory_order_relaxed);
        }
    } else if (phase_ == Phase::FadingOut) {
        // Only the old model runs: it fades to silence, then the new one takes over, so two models never run together
        active_->process(x, y, frames);
        for (uint32_t i = 0; i < frames; ++i) {
            const uint32_t pos = fadeDone_ + i + 1;
            y[i] *= pos >= fadeTotal_ ? 0.0f : 1.0f - static_cast<float>(pos) / total;
        }
        fadeDone_ += frames;
        if (fadeDone_ >= fadeTotal_) {
            handoff_.retire(active_);
            active_ = incoming_;
            incoming_ = nullptr;
            fadeDone_ = 0;
            phase_ = holdTotal_ > 0 ? Phase::Holding : Phase::FadingIn;
        }
    } else if (phase_ == Phase::Holding) {
        // The new model runs (its state follows the input) but is not heard yet
        active_->process(x, y, frames);
        std::memset(y, 0, frames * sizeof(float));
        fadeDone_ += frames;
        if (fadeDone_ >= holdTotal_) {
            fadeDone_ = 0;
            phase_ = Phase::FadingIn;
        }
    } else if (phase_ == Phase::FadingIn) {
        active_->process(x, y, frames);
        for (uint32_t i = 0; i < frames; ++i) {
            const uint32_t pos = fadeDone_ + i + 1;
            y[i] *= pos >= fadeTotal_ ? 1.0f : static_cast<float>(pos) / total;
        }
        fadeDone_ += frames;
        if (fadeDone_ >= fadeTotal_) phase_ = Phase::Idle;
    } else if (active_ != nullptr) {
        active_->process(x, y, frames);
    } else if (x != y) {
        std::memcpy(y, x, frames * sizeof(float));
    }

    for (uint32_t c = 1; c < output.channelCount; ++c) std::memcpy(output.channels[c], y, frames * sizeof(float));
}

}  // namespace jamzero::guitar
