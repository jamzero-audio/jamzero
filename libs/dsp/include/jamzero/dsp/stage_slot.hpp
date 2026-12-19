#pragma once

#include <atomic>
#include <memory>
#include <vector>

#include "jamzero/audio_processor.hpp"
#include "jamzero/dsp/smoothed_value.hpp"
#include "jamzero/dsp/stage_effect.hpp"
#include "jamzero/handoff.hpp"

namespace jamzero::dsp {

// One position of the guitar chain that can hold any StageEffect. The control thread installs an effect (built and prepared there)
// and sets its parameters; the audio thread fades the old effect out, switches and fades the new one in. A disabled or empty slot is
// a click-free pass-through that costs nothing.
class StageSlot final : public AudioProcessor {
public:
    StageSlot() = default;
    ~StageSlot() override;

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override;

    // Audio thread: whether the first two channels of the next block differ (a mono effect then gets their mean)
    void setStereoInput(bool stereo) noexcept { stereoIn_ = stereo; }
    // Audio thread: the song the next block belongs to (nullptr: none); valid until that block is processed
    void setSongCue(const SongCue* cue) noexcept { cue_ = cue; }
    // Audio thread: whether the first two channels of the last processed block differ
    bool stereoOutput() const noexcept { return stereoOut_; }

    // --- Control thread ---

    // Hands over a prepared effect (nullptr empties the slot); false when too many are pending
    bool install(std::unique_ptr<StageEffect> effect);
    // Parameter values of `type`; ignored by an effect of another type (one that is still fading out)
    void setParams(StageType type, const StageParams& params) noexcept;
    void setEnabled(bool enabled) noexcept { enabled_.store(enabled, std::memory_order_relaxed); }
    // Type of the last installed effect
    StageType installedType() const noexcept { return installedType_; }
    // Frees replaced effects
    void reclaim() { handoff_.reclaim(); }

private:
    bool readParams(StageType type, StageParams& out) const noexcept;

    Handoff<StageEffect> handoff_;
    StageEffect* active_ = nullptr;    // audio thread only
    StageEffect* incoming_ = nullptr;  // audio thread only, waits for the old one to fade out
    SmoothedValue mix_;                // 0 = dry, 1 = effect
    bool innerActive_ = false;
    bool stereoIn_ = false, stereoOut_ = false;  // audio thread only
    StageParams cache_{};
    const SongCue* cue_ = nullptr;  // audio thread only

    std::atomic<bool> enabled_{false};
    std::atomic<uint8_t> paramsType_{static_cast<uint8_t>(StageType::None)};
    std::atomic<float> params_[kMaxStageParams];
    StageType installedType_ = StageType::None;  // control thread only

    uint32_t maxBlock_ = 0;
    std::vector<float> scratch_;
    std::vector<float> ramp_;
};

}  // namespace jamzero::dsp
