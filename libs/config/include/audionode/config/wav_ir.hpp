#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace audionode::config {

// First channel of an impulse response WAV
struct ImpulseResponse {
    uint32_t sampleRate = 0;
    std::vector<float> samples;
};

// Strictly validated decoder for cabinet IR files: PCM 8/16/24/32 or float32, at most 2 channels, no more than
// `maxSamples` frames, finite values and some energy. Never reads outside the buffer.
bool decodeImpulseWav(const uint8_t* data, size_t size, uint32_t maxSamples, ImpulseResponse& out,
                      std::string* error = nullptr);

}  // namespace audionode::config
