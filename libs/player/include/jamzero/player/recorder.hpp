#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "jamzero/audio_io.hpp"
#include "jamzero/config/file_source.hpp"

namespace jamzero::player {

struct RecorderConfig {
    uint32_t sampleRate = 48000;
    uint32_t ringFrames = 131072;      // power of two; 2.7 s at 48 kHz covers a slow card write (ASSUMED, not measured on the P4)
    // Frames per file write: the audio is written in whole chunks (the last one at the stop), a multiple of 2048 frames so
    // every write is a whole number of 4 KiB blocks of the card (16384 = 96 KiB, 0.34 s at 48 kHz)
    uint32_t writeFrames = 16384;
    uint32_t headerEveryFrames = 480000;  // sizes rewritten and the file synced every 10 s at 48 kHz: a power cut loses at most that
};

struct RecorderStatus {
    bool recording = false;
    std::string path;          // file being written, or the last one finished
    uint64_t frames = 0;       // frames taken from the audio so far (current or last recording)
    uint64_t droppedFrames = 0;  // frames lost because the card was too slow (the file has a gap there)
    std::string error;         // why the last recording failed or stopped early
};

// Records the stereo output to a WAV file (24-bit PCM): the audio thread copies blocks into a ring without locking or
// allocating, the service thread writes them to the file
class Recorder final : public IAudioOutput {
public:
    // Allocates the ring; call before audio starts
    bool configure(const RecorderConfig& config);

    // Control side, before start: brings the card back after a write error (the P4 remounts it); the recording then reopens
    // its file and goes on, the audio lost meanwhile counted as dropped. Empty: a write error ends the recording.
    void setRecover(std::function<bool()> recover);
    // Control side: creates the file and starts taking audio; false (with a reason) when the file cannot be created
    bool start(config::IFileSource& source, const std::string& path, std::string* error);
    // Control side: stops taking audio, writes what is left and closes the file; false when the file could not be completed
    bool stop(std::string* error);
    // Writes what the audio thread queued; call every few milliseconds
    void service();
    RecorderStatus status() const;

    // Largest file a WAV can describe (32-bit sizes); a recording stops there
    static constexpr uint64_t kMaxDataBytes = 0xFFFFFFFFull - 8192;
    // The header is padded (a JUNK chunk) so the audio starts on a 4 KiB boundary of the file: cheap cards cope badly with
    // writes that straddle their blocks
    static constexpr uint64_t kHeaderBytes = 4096;

    // Audio side: the first two channels (one channel is recorded on both sides); lock-free, never allocates
    void push(const ConstAudioBlock& block) noexcept;
    // As an output tap of the node
    uint32_t channelCount() const noexcept override { return 2; }
    void write(const ConstAudioBlock& in) noexcept override { push(in); }

private:
    // Writes the queued frames (only whole chunks unless `all`); false on a write error
    bool drainLocked(bool all);
    // Rewrites the sizes in the header and syncs the file
    bool finishHeaderLocked();
    void failLocked(const std::string& why);
    // After a write error: recovers the card, reopens the file where the card has it and goes on; false when it cannot
    bool recoverLocked();
    // Writes `bytes_` at the end of the audio data, recovering the card once if needed
    bool writeChunkLocked();

    RecorderConfig cfg_;
    std::vector<int32_t> ring_;  // interleaved stereo, 24-bit values
    uint64_t mask_ = 0;

    // Shared with the audio thread
    std::atomic<bool> armed_{false};
    std::atomic<bool> inPush_{false};
    std::atomic<uint64_t> head_{0};
    std::atomic<uint64_t> tail_{0};
    std::atomic<uint64_t> taken_{0};
    std::atomic<uint64_t> dropped_{0};

    // Service and control side
    std::mutex mutex_;
    std::unique_ptr<config::IFileWriter> writer_;
    config::IFileSource* source_ = nullptr;  // where the file is (set by start)
    std::function<bool()> recover_;
    uint32_t recoveries_ = 0;  // of this recording
    std::vector<uint8_t> bytes_;
    uint64_t dataBytes_ = 0;
    uint64_t sinceHeader_ = 0;

    mutable std::mutex statusMutex_;  // never held during a write
    bool recording_ = false;
    std::string path_;
    std::string error_;
};

// The 44-byte header of a 24-bit PCM WAV with `dataBytes` of audio
std::vector<uint8_t> wavHeader24(uint32_t sampleRate, uint32_t channels, uint64_t dataBytes);

}  // namespace jamzero::player
