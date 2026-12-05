#pragma once

#include <cstdint>

namespace jamzero::device {

// Full-duplex I2S as seen by the audio device adapter: stereo, 48 kHz, 32-bit slots with the 24-bit sample left-justified
constexpr uint32_t kI2sChannels = 2;

struct I2sStats {
    uint64_t framesRead = 0;
    uint64_t framesWritten = 0;
    uint64_t rxOverruns = 0;   // capture frames the DMA had to drop because nobody read them in time
    uint64_t txTimeouts = 0;   // writes that did not complete in time (the DMA is not draining)
    uint64_t txUnderruns = 0;  // output blocks the DMA played without new data (silence): the audio task was late
};

// One block of interleaved frames per call; both calls wait for the DMA on hardware and must never allocate
class II2sPort {
public:
    virtual ~II2sPort() = default;
    virtual bool start() = 0;
    virtual void stop() = 0;
    virtual bool read(int32_t* interleaved, uint32_t frames) noexcept = 0;
    virtual bool write(const int32_t* interleaved, uint32_t frames) noexcept = 0;
    virtual I2sStats stats() const noexcept = 0;
};

}  // namespace jamzero::device
