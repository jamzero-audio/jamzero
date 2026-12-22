#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace jamzero::dsp {

// A song a sequencer follows: the interval of each step and when it falls in the audio file. Read-only once built, so the audio
// thread reads it freely
struct SongMap {
    static constexpr float kOwnStep = 1000.0f;  // a step that plays the effect's own

    struct Anchor {
        double frame = 0.0;  // output frame of the file
        double step = 0.0;   // steps since the first bar
    };

    double stepsPerFrame = 0.0;   // the tempo, outside the anchors
    std::vector<Anchor> anchors;  // at least one, increasing
    std::vector<float> steps;     // semitones
    float highest = 0.0f;         // highest of the steps

    // Place in the song at a frame of the file, in steps (negative before the first bar), and how fast it moves
    double stepAt(double frame, double& stepsPerFrameHere) const noexcept;
    // Interval of a step; false (value left alone) outside the song and where the effect plays its own
    bool interval(int64_t step, float& semitones) const noexcept {
        if (step < 0 || step >= static_cast<int64_t>(steps.size()) || steps[static_cast<size_t>(step)] == kOwnStep) return false;
        semitones = steps[static_cast<size_t>(step)];
        return true;
    }
};

// What a stage gets for a block while the song plays
struct SongCue {
    const SongMap* song = nullptr;
    double step = 0.0;           // place in the song at the first sample of the block
    double stepsPerFrame = 0.0;
};

}  // namespace jamzero::dsp
