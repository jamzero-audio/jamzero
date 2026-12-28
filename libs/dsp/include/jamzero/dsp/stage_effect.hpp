#pragma once

#include <array>
#include <cstdint>

#include "jamzero/audio_block.hpp"
#include "jamzero/cost_model.hpp"
#include "jamzero/dsp/song_map.hpp"

namespace jamzero::dsp {

// The effects a guitar chain stage can hold; None is an empty stage
enum class StageType : uint8_t { None, Pitch, DelaySingle, DelayDual, DelayTwoTap, DelaySerial, DelayRhythm, FuzzMaker, PitchSequencer, Reverb, Ambience, Spring, Compressor, TrebleBooster, Phaser90, Chorus, Tremolo, Centaur, Equalizer, Screamer, SuperDrive, BigFuzz, RoundFuzz, DelayCrystal, RemyDrive, SynthSequencer, Metal2, MorningDrive, Spread, Count };

#ifndef JAMZERO_FUZZ_MAKER
#define JAMZERO_FUZZ_MAKER 1
#endif
// Whether this build has the type (the ESP32-P4 leaves the Fuzz Maker out: it does not fit its CPU)
constexpr bool stageTypeBuilt(StageType type) noexcept { return type != StageType::FuzzMaker || JAMZERO_FUZZ_MAKER; }

constexpr int kMaxStageParams = 27;

// Parameter values of a stage in the units of its table entry (see guitar/effect_table.hpp)
using StageParams = std::array<float, kMaxStageParams>;

// One effect type run by a StageSlot; the slot owns the parameter values and hands them over once per block
class StageEffect {
public:
    virtual ~StageEffect() = default;

    virtual StageType type() const noexcept = 0;
    // Allocates every buffer (not real-time safe)
    virtual void prepare(uint32_t sampleRate, uint32_t maxBlockSize) = 0;
    // Clears the delay lines and filters
    virtual void reset() noexcept = 0;
    // Processes one block in place or not. A mono effect processes the first channel and copies it to the others;
    // a stereo effect (stereoOutput) reads the mean of the first two channels and writes two different ones
    virtual void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept = 0;
    // Audio thread, before process(): the song the block belongs to, nullptr while none plays (only the sequencers follow it)
    virtual void setSongCue(const SongCue* cue) noexcept { (void)cue; }
    // True when the first two output channels differ (given two channels)
    virtual bool stereoOutput() const noexcept { return false; }
    // True for an effect that treats each channel alone: given two different channels it keeps them apart, else it gets one
    virtual bool perChannel() const noexcept { return false; }
    // Operation and memory estimate of this effect at its default size
    virtual CostEstimate estimateCost() const = 0;
};

}  // namespace jamzero::dsp
