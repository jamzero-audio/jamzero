#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "jamzero/player/decoder.hpp"

namespace jamzero::player {

// Longest MP3 frame in samples per channel (MPEG-1 Layer III)
constexpr uint32_t kMp3MaxFrameSamples = kMaxDecodeFrames;

// What the first frames of a file say about the track (totalExact false: estimated from the bitrate, no Xing/Info frame)
using Mp3Info = StreamInfo;

// Streams an MP3 file from an IFileSource: reads it in chunks and decodes one frame at a time (control thread only)
class Mp3Stream final : public IDecoder {
public:
    Mp3Stream();
    ~Mp3Stream() override;
    Mp3Stream(const Mp3Stream&) = delete;
    Mp3Stream& operator=(const Mp3Stream&) = delete;

    // Opens the file, skips an ID3v2 tag and reads the stream parameters; false (with a reason) when it is not a usable MP3
    bool open(config::IFileSource& source, const std::string& path, std::string* error) override;
    bool isOpen() const { return open_; }
    const StreamInfo& info() const override { return info_; }

    // Jumps to a position in samples per channel at the file sample rate; the next decode() continues from there. Exact for a
    // constant bitrate; else from the Xing table or in proportion to the bytes, accurate to a few frames (exact() tells)
    bool seek(uint64_t sampleFrame) override;
    bool exact() const override { return exact_; }
    // Decodes the next frame into interleaved int16 (room for kMp3MaxFrameSamples * 2); returns samples per channel, 0 at the end
    uint32_t decode(int16_t* pcm) override;

private:
    struct Impl;
    // Jumps in a file of constant bitrate by the size of its frames; false when its frames are not where they should be
    bool seekConstant(uint64_t sampleFrame);

    std::unique_ptr<Impl> impl_;
    Mp3Info info_;
    bool open_ = false;
    bool exact_ = true;
};

}  // namespace jamzero::player
