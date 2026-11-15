#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "audionode/audio_io.hpp"
#include "audionode/config/file_source.hpp"
#include "audionode/player/mp3_stream.hpp"
#include "audionode/player/resampler.hpp"

namespace audionode::player {

struct TrackPlayerConfig {
    uint32_t sampleRate = 48000;  // output rate
    uint32_t ringFrames = 32768;  // power of two; about 0.7 s of decoded audio at 48 kHz
    uint32_t fadeFrames = 480;    // 10 ms fade in and out around start, stop and track change
    uint32_t primeFrames = 2048;  // audio buffered before a track becomes audible
    uint32_t servicePasses = 4;   // decoded frames per service() call at most
};

enum class TrackState : uint8_t { Idle, Starting, Playing, Finished };

struct TrackStatus {
    TrackState state = TrackState::Idle;
    std::string path;
    uint64_t positionFrames = 0;  // output frames played since the track started
    uint64_t durationFrames = 0;  // output frames; 0 when unknown
    bool durationExact = false;
    uint64_t underruns = 0;
    std::string error;  // last failure to open a track
};

// Plays one MP3 track at a time on demand: control thread decodes into a ring, the audio thread only reads it
class TrackPlayer final : public IAudioInput {
public:
    // Allocates the ring; call before audio starts
    bool configure(const TrackPlayerConfig& config);

    // Control side (any thread, serialized by a mutex): opens the file now, becomes audible after the current track fades out
    bool play(config::IFileSource& source, const std::string& path, std::string* error);
    void stop();
    // Jumps to a position (output frames, clamped to the duration) in the running or starting track; the audio fades out and
    // back in. False when no track is playing
    bool seek(uint64_t positionFrames);
    // Decodes and resamples ahead of the audio thread; call every few milliseconds, cheap when the ring is full
    void service();
    TrackStatus status() const;
    uint32_t sampleRate() const { return cfg_.sampleRate; }

    // Audio side: stereo float output, lock-free
    uint32_t channelCount() const noexcept override { return 2; }
    void read(AudioBlock& out) noexcept override;

private:
    // Makes the staged track current and tells the audio thread to drop what is left in the ring
    void startNextLocked();
    // Decodes one MP3 frame into the ring; false at the end of the track
    bool pumpOneFrameLocked();
    void pushFramesLocked(const int16_t* pcm, size_t frames);

    TrackPlayerConfig cfg_;
    std::vector<int16_t> ring_;  // interleaved stereo
    uint64_t mask_ = 0;

    // Shared with the audio thread
    std::atomic<uint32_t> ctrl_{0};  // epoch << 1 | active
    std::atomic<uint32_t> ack_{0};   // epoch the audio thread has switched to
    std::atomic<uint64_t> head_{0};  // frames written
    std::atomic<uint64_t> tail_{0};  // frames read
    std::atomic<bool> eof_{false};
    std::atomic<bool> silent_{true};
    std::atomic<bool> finished_{false};
    std::atomic<uint64_t> played_{0};
    std::atomic<uint64_t> underruns_{0};

    // Audio thread only
    uint32_t seen_ = 0;
    float gain_ = 0.0f;
    bool primed_ = false;

    // Control side, under mutex_
    mutable std::mutex mutex_;
    uint32_t epoch_ = 0;
    TrackState state_ = TrackState::Idle;
    std::unique_ptr<Mp3Stream> cur_;
    std::unique_ptr<Mp3Stream> next_;
    std::unique_ptr<Resampler> nextResampler_;  // built by play(), taken when the staged track starts
    std::string curPath_;
    std::string nextPath_;
    std::string error_;
    Resampler resampler_;
    std::vector<int16_t> pcm_;
    std::vector<int16_t> out_;
    uint32_t srcChannels_ = 2;
    uint64_t durationFrames_ = 0;
    uint64_t baseFrames_ = 0;       // position the current epoch starts at (after a seek)
    bool pendingSeek_ = false;      // the staged stream starts at seekFrames_ instead of its beginning
    bool reuse_ = false;            // the staged stream is the running one (resampler configuration still valid)
    uint64_t seekFrames_ = 0;       // output frames
    bool durationExact_ = false;
    bool eofSent_ = false;
};

}  // namespace audionode::player
