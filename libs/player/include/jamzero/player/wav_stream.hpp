#pragma once

#include <vector>

#include "jamzero/player/decoder.hpp"

namespace jamzero::player {

// Streams a WAV file: PCM 16, 24 or 32 bits or float32 (plain or WAVE_FORMAT_EXTENSIBLE), any channel count (the first two
// are played), converted to int16. Never reads outside what the file holds.
class WavStream final : public IDecoder {
public:
    bool open(config::IFileSource& source, const std::string& path, std::string* error) override;
    const StreamInfo& info() const override { return info_; }
    bool seek(uint64_t sampleFrame) override;
    uint32_t decode(int16_t* pcm) override;

private:
    enum class Format { Int16, Int24, Int32, Float32 };

    config::IFileSource* source_ = nullptr;
    std::string path_;
    StreamInfo info_;
    Format format_ = Format::Int16;
    uint32_t fileChannels_ = 0;
    uint32_t frameBytes_ = 0;
    uint64_t dataOffset_ = 0;
    uint64_t frames_ = 0;    // frames in the data chunk
    uint64_t position_ = 0;  // next frame to decode
    std::vector<uint8_t> buffer_;
};

}  // namespace jamzero::player
