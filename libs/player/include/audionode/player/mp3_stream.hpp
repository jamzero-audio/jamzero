#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "audionode/config/file_source.hpp"

namespace audionode::player {

// Longest MP3 frame in samples per channel (MPEG-1 Layer III)
constexpr uint32_t kMp3MaxFrameSamples = 1152;

// What the first frames of a file say about the track
struct Mp3Info {
    uint32_t sampleRate = 0;
    uint32_t channels = 0;
    uint64_t totalSamples = 0;  // per channel, at the file sample rate
    bool totalExact = false;    // false: estimated from the bitrate (no Xing/Info frame)
};

// Streams an MP3 file from an IFileSource: reads it in chunks and decodes one frame at a time (control thread only)
class Mp3Stream {
public:
    Mp3Stream();
    ~Mp3Stream();
    Mp3Stream(const Mp3Stream&) = delete;
    Mp3Stream& operator=(const Mp3Stream&) = delete;

    // Opens the file, skips an ID3v2 tag and reads the stream parameters; false (with a reason) when it is not a usable MP3
    bool open(config::IFileSource& source, const std::string& path, std::string* error);
    bool isOpen() const { return open_; }
    const Mp3Info& info() const { return info_; }

    // Jumps to a position in samples per channel at the file sample rate (Xing table when present, else proportional to the bytes,
    // so accurate to a few frames for VBR files without a table); the next decode() continues from there
    bool seek(uint64_t sampleFrame);
    // Decodes the next frame into interleaved int16 (room for kMp3MaxFrameSamples * 2); returns samples per channel, 0 at the end
    uint32_t decode(int16_t* pcm);

private:
    struct Impl;

    std::unique_ptr<Impl> impl_;
    Mp3Info info_;
    bool open_ = false;
};

}  // namespace audionode::player
