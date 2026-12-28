#include "jamzero/dsp/stage_registry.hpp"

#include <algorithm>

#include "jamzero/dsp/big_fuzz_effect.hpp"
#include "jamzero/dsp/centaur_effect.hpp"
#include "jamzero/dsp/chorus_effect.hpp"
#include "jamzero/dsp/compressor_effect.hpp"
#include "jamzero/dsp/delay_effect.hpp"
#include "jamzero/dsp/equalizer_effect.hpp"
#if JAMZERO_FUZZ_MAKER
#include "jamzero/dsp/fuzz_maker_effect.hpp"
#endif
#include "jamzero/dsp/phaser_effect.hpp"
#include "jamzero/dsp/pitch_effect.hpp"
#include "jamzero/dsp/pitch_sequencer_effect.hpp"
#include "jamzero/dsp/reverb_effect.hpp"
#include "jamzero/dsp/metal_2_effect.hpp"
#include "jamzero/dsp/morning_drive_effect.hpp"
#include "jamzero/dsp/remy_drive_effect.hpp"
#include "jamzero/dsp/round_fuzz_effect.hpp"
#include "jamzero/dsp/screamer_effect.hpp"
#include "jamzero/dsp/spring_reverb_effect.hpp"
#include "jamzero/dsp/synth_sequencer_effect.hpp"
#include "jamzero/dsp/treble_booster_effect.hpp"
#include "jamzero/dsp/spread_effect.hpp"
#include "jamzero/dsp/tremolo_effect.hpp"

namespace jamzero::dsp {

namespace {

// Empty stage: passes the signal and holds nothing
class NullEffect final : public StageEffect {
public:
    StageType type() const noexcept override { return StageType::None; }
    void prepare(uint32_t, uint32_t) override {}
    void reset() noexcept override {}
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams&) noexcept override {
        const uint32_t channels = std::min(input.channelCount, output.channelCount);
        for (uint32_t c = 0; c < channels; ++c) {
            if (output.channels[c] != input.channels[c]) std::copy(input.channels[c], input.channels[c] + input.frames, output.channels[c]);
        }
    }
    CostEstimate estimateCost() const override { return {}; }
};

}  // namespace

std::unique_ptr<StageEffect> makeStageEffect(StageType type) {
    switch (type) {
        case StageType::Pitch: return std::make_unique<PitchEffect>();
        case StageType::DelaySingle: return std::make_unique<DelayEffect>(DelayEffect::Kind::Single);
        case StageType::DelayDual: return std::make_unique<DelayEffect>(DelayEffect::Kind::Dual);
        case StageType::DelayTwoTap: return std::make_unique<DelayEffect>(DelayEffect::Kind::TwoTap);
        case StageType::DelaySerial: return std::make_unique<DelayEffect>(DelayEffect::Kind::Serial);
        case StageType::DelayRhythm: return std::make_unique<DelayEffect>(DelayEffect::Kind::Rhythm);
        case StageType::DelayCrystal: return std::make_unique<DelayEffect>(DelayEffect::Kind::Crystal);
#if JAMZERO_FUZZ_MAKER
        case StageType::FuzzMaker: return std::make_unique<FuzzMakerEffect>();
#endif
        case StageType::PitchSequencer: return std::make_unique<PitchSequencerEffect>();
        case StageType::Reverb: return std::make_unique<ReverbEffect>(ReverbEffect::Kind::Reverb);
        case StageType::Ambience: return std::make_unique<ReverbEffect>(ReverbEffect::Kind::Ambience);
        case StageType::Spring: return std::make_unique<SpringReverbEffect>();
        case StageType::Compressor: return std::make_unique<CompressorEffect>();
        case StageType::TrebleBooster: return std::make_unique<TrebleBoosterEffect>();
        case StageType::Phaser90: return std::make_unique<PhaserEffect>();
        case StageType::Chorus: return std::make_unique<ChorusEffect>();
        case StageType::Tremolo: return std::make_unique<TremoloEffect>();
        case StageType::Spread: return std::make_unique<SpreadEffect>();
        case StageType::Centaur: return std::make_unique<CentaurEffect>();
        case StageType::Equalizer: return std::make_unique<EqualizerEffect>();
        case StageType::Screamer: return std::make_unique<ScreamerEffect>(ScreamerEffect::Kind::Screamer);
        case StageType::SuperDrive: return std::make_unique<ScreamerEffect>(ScreamerEffect::Kind::SuperDrive);
        case StageType::BigFuzz: return std::make_unique<BigFuzzEffect>();
        case StageType::RemyDrive: return std::make_unique<RemyDriveEffect>();
        case StageType::Metal2: return std::make_unique<Metal2Effect>();
        case StageType::MorningDrive: return std::make_unique<MorningDriveEffect>();
        case StageType::SynthSequencer: return std::make_unique<SynthSequencerEffect>();
        case StageType::RoundFuzz: return std::make_unique<RoundFuzzEffect>();
        default: return std::make_unique<NullEffect>();
    }
}

CostEstimate estimateStageCost(StageType type, uint32_t) { return makeStageEffect(type)->estimateCost(); }

}  // namespace jamzero::dsp
