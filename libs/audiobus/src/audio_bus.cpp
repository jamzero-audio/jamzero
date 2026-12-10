#include "jamzero/audiobus/audio_bus.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "jamzero/audiobus/concealment.hpp"
#include "jamzero/dsp/db.hpp"

namespace jamzero::audiobus {

namespace {

constexpr float kMinGainDb = -120.0f;
constexpr float kMaxGainDb = 24.0f;
constexpr double kRampSeconds = 0.02;

float clampGainDb(float db) { return std::min(std::max(db, kMinGainDb), kMaxGainDb); }

}  // namespace

struct AudioBus::Input {
    InputSpec spec;
    std::vector<float> storage;  // processed (pre-fader) audio, channels x maxBlock
    float* channelPtr[2] = {nullptr, nullptr};
    const float* constChannelPtr[2] = {nullptr, nullptr};

    std::atomic<float> gainDb{0.0f};
    std::atomic<float> pan{0.0f};
    std::atomic<bool> muted{false};
    std::atomic<bool> monitor{true};
    std::atomic<AudioProcessor*> processor{nullptr};

    dsp::SmoothedValue gainL;
    dsp::SmoothedValue gainR;
    std::unique_ptr<Concealer> concealer;  // network inputs only

    bool submitted = false;      // audio handed over for the coming block
    bool presentLast = false;    // audio was processed in the last block
    bool everPresent = false;
    uint32_t pendingFrames = 0;  // frames of the submitted block
    uint32_t lastFrames = 0;     // frames of the last processed block
    uint64_t pendingPosition = 0;

    std::atomic<uint64_t> blocksMixed{0};
    std::atomic<uint64_t> blocksMissed{0};
    std::atomic<float> peak{0.0f};
};

AudioBus::AudioBus() = default;
AudioBus::~AudioBus() = default;

bool AudioBus::configure(const RoutingSpec& spec, uint32_t sampleRate, uint32_t maxBlockFrames,
                         std::string* error, const RoutingLimits& limits) {
    const ValidationResult validation = validateRouting(spec, limits);
    if (!validation.ok()) {
        if (error) *error = validation.message();
        return false;
    }
    if (sampleRate == 0 || maxBlockFrames == 0) {
        if (error) *error = "sample rate and block size must be non-zero";
        return false;
    }

    sampleRate_ = sampleRate;
    maxBlock_ = maxBlockFrames;
    mixL_.assign(maxBlockFrames, 0.0f);
    mixR_.assign(maxBlockFrames, 0.0f);

    inputs_.clear();
    for (const auto& s : spec.inputs) {
        auto in = std::make_unique<Input>();
        in->spec = s;
        in->storage.assign(static_cast<size_t>(s.channels) * maxBlockFrames, 0.0f);
        for (uint32_t c = 0; c < s.channels; ++c) {
            in->channelPtr[c] = in->storage.data() + static_cast<size_t>(c) * maxBlockFrames;
            in->constChannelPtr[c] = in->channelPtr[c];
        }
        const float db = clampGainDb(s.gainDb);
        in->gainDb.store(db);
        in->pan.store(s.pan);
        in->muted.store(s.muted);
        in->monitor.store(s.monitor);
        if (s.origin == InputOrigin::Network) {
            in->concealer = std::make_unique<Concealer>();
            in->concealer->prepare(sampleRate, s.channels, maxBlockFrames);
        }
        in->gainL.prepare(sampleRate, kRampSeconds);
        in->gainR.prepare(sampleRate, kRampSeconds);
        const float lin = s.muted ? 0.0f : dsp::dbToLinear(db);
        in->gainL.setCurrentAndTarget(lin * std::min(1.0f, 1.0f - s.pan));
        in->gainR.setCurrentAndTarget(lin * std::min(1.0f, 1.0f + s.pan));
        inputs_.push_back(std::move(in));
    }

    masterGainDb_.store(clampGainDb(spec.masterGainDb));
    masterMuted_.store(false);
    masterGain_.prepare(sampleRate, kRampSeconds);
    masterGain_.setCurrentAndTarget(dsp::dbToLinear(clampGainDb(spec.masterGainDb)));
    limiterEnabled_ = spec.limiterEnabled;
    limiter_.setCeilingDb(spec.limiterCeilingDb);
    limiter_.prepare(sampleRate, maxBlockFrames);
    masterPeak_.store(0.0f);
    blocksProcessed_.store(0);
    return true;
}

AudioBus::Input* AudioBus::find(StreamId id) const noexcept {
    for (const auto& in : inputs_) {
        if (in->spec.id == id) return in.get();
    }
    return nullptr;
}

bool AudioBus::hasInput(StreamId id) const noexcept { return find(id) != nullptr; }

bool AudioBus::submitInput(StreamId id, const ConstAudioBlock& block) noexcept {
    Input* in = find(id);
    if (!in || block.channelCount != in->spec.channels || block.frames > maxBlock_) return false;
    for (uint32_t c = 0; c < block.channelCount; ++c) {
        std::memcpy(in->channelPtr[c], block.channels[c], block.frames * sizeof(float));
    }
    in->pendingFrames = block.frames;
    in->pendingPosition = block.samplePosition;
    in->submitted = true;
    return true;
}

void AudioBus::process(AudioBlock& out) noexcept {
    const uint32_t frames = std::min(out.frames, maxBlock_);
    std::memset(mixL_.data(), 0, frames * sizeof(float));
    std::memset(mixR_.data(), 0, frames * sizeof(float));

    for (const auto& inPtr : inputs_) {
        Input& in = *inPtr;
        const uint32_t channels = in.spec.channels;
        bool fadeOut = false;
        uint32_t activeFrames = frames;

        if (in.submitted) {
            in.submitted = false;
            activeFrames = std::min(in.pendingFrames, frames);
            AudioProcessor* chain = in.processor.load(std::memory_order_acquire);
            AudioBlock block{in.channelPtr, channels, in.pendingFrames, in.pendingPosition};
            if (chain != nullptr) chain->process(ConstAudioBlock(block), block);
            if (in.concealer) in.concealer->onReal(in.channelPtr, activeFrames);  // crossfades from a concealment

            float peak = 0.0f;
            for (uint32_t c = 0; c < channels; ++c) {
                for (uint32_t i = 0; i < activeFrames; ++i) peak = std::max(peak, std::fabs(in.channelPtr[c][i]));
            }
            in.peak.store(peak, std::memory_order_relaxed);
            in.presentLast = true;
            in.everPresent = true;
            in.lastFrames = activeFrames;
        } else {
            if (in.everPresent) in.blocksMissed.fetch_add(1, std::memory_order_relaxed);
            if (in.concealer) {
                // Missing network block: the concealment continues the sound, then fades (Concealer)
                in.presentLast = false;
                in.peak.store(0.0f, std::memory_order_relaxed);
                if (!in.everPresent || !in.concealer->conceal(in.channelPtr, frames)) continue;
                activeFrames = frames;
                in.lastFrames = frames;
            } else {
                // Missing local block: replay the last block once with a linear fade-out, then silence
                if (!in.presentLast) continue;
                in.presentLast = false;
                fadeOut = true;
                activeFrames = std::min(in.lastFrames, frames);
                in.peak.store(0.0f, std::memory_order_relaxed);
            }
        }

        const bool monitored = in.monitor.load(std::memory_order_relaxed);
        const float lin = in.muted.load(std::memory_order_relaxed)
                              ? 0.0f
                              : dsp::dbToLinear(in.gainDb.load(std::memory_order_relaxed));
        const float pan = std::min(std::max(in.pan.load(std::memory_order_relaxed), -1.0f), 1.0f);
        in.gainL.setTarget(lin * std::min(1.0f, 1.0f - pan));
        in.gainR.setTarget(lin * std::min(1.0f, 1.0f + pan));

        if (!monitored) {
            // Keep smoothers in sync even when not mixed
            in.gainL.skip(static_cast<int32_t>(activeFrames));
            in.gainR.skip(static_cast<int32_t>(activeFrames));
            in.blocksMixed.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        const float* left = in.constChannelPtr[0];
        const float* right = channels > 1 ? in.constChannelPtr[1] : in.constChannelPtr[0];
        const float fadeStep = fadeOut ? 1.0f / static_cast<float>(activeFrames) : 0.0f;
        const bool smoothing = in.gainL.isSmoothing() || in.gainR.isSmoothing();

        if (!smoothing && !fadeOut) {
            const float gl = in.gainL.current();
            const float gr = in.gainR.current();
            for (uint32_t i = 0; i < activeFrames; ++i) {
                mixL_[i] += left[i] * gl;
                mixR_[i] += right[i] * gr;
            }
        } else {
            float fade = 1.0f;
            for (uint32_t i = 0; i < activeFrames; ++i) {
                const float gl = in.gainL.next();
                const float gr = in.gainR.next();
                if (fadeOut) fade -= fadeStep;
                mixL_[i] += left[i] * gl * fade;
                mixR_[i] += right[i] * gr * fade;
            }
        }
        in.blocksMixed.fetch_add(1, std::memory_order_relaxed);
    }

    // Master gain/mute with smoothing
    const float masterLin = masterMuted_.load(std::memory_order_relaxed)
                                ? 0.0f
                                : dsp::dbToLinear(masterGainDb_.load(std::memory_order_relaxed));
    masterGain_.setTarget(masterLin);
    if (masterGain_.isSmoothing()) {
        for (uint32_t i = 0; i < frames; ++i) {
            const float g = masterGain_.next();
            mixL_[i] *= g;
            mixR_[i] *= g;
        }
    } else {
        const float g = masterGain_.current();
        for (uint32_t i = 0; i < frames; ++i) {
            mixL_[i] *= g;
            mixR_[i] *= g;
        }
    }

    float* outPtrs[2] = {mixL_.data(), mixR_.data()};
    AudioBlock stereo{outPtrs, 2, frames, out.samplePosition};
    if (limiterEnabled_) limiter_.process(ConstAudioBlock(stereo), stereo);

    float peak = 0.0f;
    for (uint32_t i = 0; i < frames; ++i) peak = std::max({peak, std::fabs(mixL_[i]), std::fabs(mixR_[i])});
    masterPeak_.store(peak, std::memory_order_relaxed);

    for (uint32_t c = 0; c < out.channelCount; ++c) {
        const float* src = outPtrs[c < 2 ? c : 1];
        std::memcpy(out.channels[c], src, frames * sizeof(float));
    }
    out.frames = frames;
    blocksProcessed_.fetch_add(1, std::memory_order_relaxed);
}

bool AudioBus::processedInput(StreamId id, ConstAudioBlock& out) const noexcept {
    const Input* in = find(id);
    if (!in || !in->presentLast) return false;
    out = ConstAudioBlock(in->constChannelPtr, in->spec.channels, in->lastFrames, in->pendingPosition);
    return true;
}

bool AudioBus::setInputGainDb(StreamId id, float db) noexcept {
    Input* in = find(id);
    if (!in || !std::isfinite(db)) return false;
    in->gainDb.store(clampGainDb(db), std::memory_order_relaxed);
    return true;
}

bool AudioBus::inputFaderGain(StreamId id, float& gain) const noexcept {
    const Input* in = find(id);
    if (!in) return false;
    gain = 0.5f * (in->gainL.current() + in->gainR.current());
    return true;
}

bool AudioBus::setInputMuted(StreamId id, bool muted) noexcept {
    Input* in = find(id);
    if (!in) return false;
    in->muted.store(muted, std::memory_order_relaxed);
    return true;
}

bool AudioBus::setInputPan(StreamId id, float pan) noexcept {
    Input* in = find(id);
    if (!in || !std::isfinite(pan)) return false;
    in->pan.store(std::min(std::max(pan, -1.0f), 1.0f), std::memory_order_relaxed);
    return true;
}

bool AudioBus::setInputMonitor(StreamId id, bool monitor) noexcept {
    Input* in = find(id);
    if (!in) return false;
    in->monitor.store(monitor, std::memory_order_relaxed);
    return true;
}

void AudioBus::setMasterGainDb(float db) noexcept {
    if (std::isfinite(db)) masterGainDb_.store(clampGainDb(db), std::memory_order_relaxed);
}

void AudioBus::setMasterMuted(bool muted) noexcept { masterMuted_.store(muted, std::memory_order_relaxed); }

bool AudioBus::swapInputProcessor(StreamId id, AudioProcessor* processor, AudioProcessor** previous) noexcept {
    Input* in = find(id);
    if (!in || in->spec.origin == InputOrigin::Network) return false;
    AudioProcessor* old = in->processor.exchange(processor, std::memory_order_acq_rel);
    if (previous) *previous = old;
    return true;
}

InputStats AudioBus::inputStats(StreamId id) const noexcept {
    InputStats s;
    const Input* in = find(id);
    if (!in) return s;
    s.blocksMixed = in->blocksMixed.load(std::memory_order_relaxed);
    s.blocksMissed = in->blocksMissed.load(std::memory_order_relaxed);
    s.peak = in->peak.load(std::memory_order_relaxed);
    return s;
}

}  // namespace jamzero::audiobus
