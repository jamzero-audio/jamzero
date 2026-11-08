#include "audionode/guitar/neural_amp.hpp"

#include <algorithm>
#include <cstring>

#include "audionode/denormals.hpp"

namespace audionode::guitar {

NeuralAmp::NeuralAmp() = default;

NeuralAmp::~NeuralAmp() {
    delete active_;
    delete incoming_;
    handoff_.reclaim();
}

void NeuralAmp::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    sampleRate_ = sampleRate;
    fadeTotal_ = std::max<uint32_t>(1, static_cast<uint32_t>(sampleRate * crossfadeMs_ * 0.001));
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
    if (!handoff_.publish(std::move(model))) return fail("too many pending models");
    estimate_ = estimateNeuralModelCost(installed);
    return true;
}

void NeuralAmp::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const uint32_t frames = std::min({input.frames, output.frames, static_cast<uint32_t>(scratchOld_.size())});
    if (input.channelCount == 0 || output.channelCount == 0 || frames == 0) return;

    ScopedNoDenormals noDenormals;

    if (incoming_ == nullptr) {
        NeuralModel* fresh = handoff_.takeNewest();
        if (fresh != nullptr) {
            incoming_ = fresh;
            fadeDone_ = 0;
        }
    }

    const float* x = input.channels[0];
    float* y = output.channels[0];

    if (incoming_ != nullptr) {
        // Old path (or the dry signal) and the new model run side by side during the crossfade
        float* oldOut = scratchOld_.data();
        float* newOut = scratchNew_.data();
        if (active_ != nullptr) {
            active_->process(x, oldOut, frames);
        } else {
            std::memcpy(oldOut, x, frames * sizeof(float));
        }
        incoming_->process(x, newOut, frames);
        for (uint32_t i = 0; i < frames; ++i) {
            const uint32_t pos = fadeDone_ + i + 1;
            const float w = pos >= fadeTotal_ ? 1.0f : static_cast<float>(pos) / static_cast<float>(fadeTotal_);
            y[i] = oldOut[i] * (1.0f - w) + newOut[i] * w;
        }
        fadeDone_ += frames;
        if (fadeDone_ >= fadeTotal_) {
            handoff_.retire(active_);
            active_ = incoming_;
            incoming_ = nullptr;
            hasModel_.store(true, std::memory_order_relaxed);
        }
    } else if (active_ != nullptr) {
        active_->process(x, y, frames);
    } else if (x != y) {
        std::memcpy(y, x, frames * sizeof(float));
    }

    for (uint32_t c = 1; c < output.channelCount; ++c) std::memcpy(output.channels[c], y, frames * sizeof(float));
}

}  // namespace audionode::guitar
