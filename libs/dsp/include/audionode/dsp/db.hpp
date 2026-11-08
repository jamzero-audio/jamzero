#pragma once

#include <cmath>

namespace audionode::dsp {

constexpr float kSilenceDb = -120.0f;

// Converts decibels to a linear amplitude factor
inline float dbToLinear(float db) noexcept { return std::pow(10.0f, db * 0.05f); }

// Converts a linear amplitude to decibels, floored at kSilenceDb
inline float linearToDb(float linear) noexcept {
    return linear <= 1e-6f ? kSilenceDb : 20.0f * std::log10(linear);
}

}  // namespace audionode::dsp
