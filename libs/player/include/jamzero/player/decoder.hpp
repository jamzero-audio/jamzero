#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "jamzero/config/file_source.hpp"

namespace jamzero::player {

// Most frames one decode() call returns (an MP3 frame; WAV is read in pieces of this size)
constexpr uint32_t kMaxDecodeFrames = 1152;

// What a file says about its audio
struct StreamInfo {
    uint32_t sampleRate = 0;
    uint32_t channels = 0;       // channels decode() writes (1 or 2)
    uint64_t totalSamples = 0;   // per channel, at the file sample rate
    bool totalExact = false;     // false: estimated (MP3 without a Xing/Info frame)
};

// Streams one audio file from an IFileSource (control thread only)
class IDecoder {
public:
    virtual ~IDecoder() = default;
    // Opens the file and reads its parameters; false (with a reason) when it cannot be played
    virtual bool open(config::IFileSource& source, const std::string& path, std::string* error) = 0;
    virtual const StreamInfo& info() const = 0;
    // Jumps to a frame at the file rate; the next decode() continues from there
    virtual bool seek(uint64_t sampleFrame) = 0;
    // Whether the last jump landed on the very sample asked for (an MP3 of variable bitrate: only near it)
    virtual bool exact() const { return true; }
    // Decodes the next frames into interleaved int16 (room for kMaxDecodeFrames * 2); returns frames, 0 at the end
    virtual uint32_t decode(int16_t* pcm) = 0;
};

// True for the files the player reads (.mp3, .wav)
bool isPlayableFile(const std::string& path);
// A decoder for the file's extension, opened; nullptr (with a reason) otherwise
std::unique_ptr<IDecoder> openDecoder(config::IFileSource& source, const std::string& path, std::string* error);

}  // namespace jamzero::player
