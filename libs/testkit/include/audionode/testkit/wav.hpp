#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace audionode::testkit {

// Planar float audio loaded from or destined for a WAV file
struct WavData {
    uint32_t sampleRate = 48000;
    std::vector<std::vector<float>> channels;

    uint32_t channelCount() const { return static_cast<uint32_t>(channels.size()); }
    size_t frames() const { return channels.empty() ? 0 : channels[0].size(); }
};

enum class WavFormat { Pcm16, Pcm24, Float32 };

// Limits applied to externally supplied files
struct WavLimits {
    uint64_t maxFileBytes = 256ull * 1024 * 1024;
    uint32_t maxChannels = 8;
};

// Reads PCM 8/16/24/32 and float32 WAV files; rejects malformed or oversized input
bool readWav(const std::string& path, WavData& out, std::string* error = nullptr, const WavLimits& limits = {});

// Same as readWav() for an in-memory file image
bool parseWav(const std::vector<uint8_t>& bytes, WavData& out, std::string* error = nullptr,
              const WavLimits& limits = {});

// Serializes to a RIFF/WAVE image
std::vector<uint8_t> serializeWav(const WavData& data, WavFormat format);

bool writeWav(const std::string& path, const WavData& data, WavFormat format = WavFormat::Pcm24,
              std::string* error = nullptr);

}  // namespace audionode::testkit
