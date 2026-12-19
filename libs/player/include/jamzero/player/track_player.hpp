#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "jamzero/audio_io.hpp"
#include "jamzero/config/file_source.hpp"
#include "jamzero/player/decoder.hpp"
#include "jamzero/player/resampler.hpp"
#include "jamzero/playhead.hpp"

namespace jamzero::player {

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
    bool loop = false;
    uint64_t loops = 0;  // times the current track restarted at its end
    std::string error;   // last failure to open a track
};

// Plays one MP3 or WAV track at a time on demand: control thread decodes into a ring, the audio thread only reads it
class TrackPlayer final : public IAudioInput, public IPlayhead {
public:
    // Allocates the ring; call before audio starts
    bool configure(const TrackPlayerConfig& config);

    // Control side (any thread, serialized by a mutex): opens the file now, becomes audible after the current track fades out
    bool play(config::IFileSource& source, const std::string& path, std::string* error);
    void stop();
    // Plays the track again from its start when it ends (the decoder restarts; no gap for WAV, MP3 keeps its encoder padding).
    // Turning it off ends the track at the end of a pass, after the audio already decoded (up to the ring, 0.7 s) has played.
    void setLoop(bool loop);
    // Jumps to a position (output frames, clamped to the duration) in the running or starting track; the audio fades out and
    // back in. False when no track is playing
    bool seek(uint64_t positionFrames);
    // Level of what plays (linear), glided; any thread
    void setLevel(float level) noexcept { level_.store(level, std::memory_order_relaxed); }
    // Decodes and resamples ahead of the audio thread; call every few milliseconds, cheap when the ring is full
    void service();
    TrackStatus status() const;
    uint32_t sampleRate() const { return cfg_.sampleRate; }

    // Audio side: stereo float output, lock-free
    uint32_t channelCount() const noexcept override { return 2; }
    void read(AudioBlock& out) noexcept override;
    // Place in the file of the block read last, counted on the samples played (jumps, loops and underruns included)
    bool playhead(double& frame) const noexcept override;

private:
    // Makes the staged track current and tells the audio thread to drop what is left in the ring
    void startNextLocked();
    // Decodes the next frames into the ring (back to the start when looping); false at the end of the track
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
    std::atomic<uint64_t> startFrame_{0};  // place in the file the epoch starts at
    std::atomic<bool> startExact_{true};
    std::atomic<float> level_{1.0f};
    std::atomic<uint64_t> loopHead_{0};    // head where the file last started over, 0 = not yet

    // Audio thread only
    uint32_t seen_ = 0;
    float gain_ = 0.0f;
    float levelNow_ = 1.0f;
    bool primed_ = false;
    int64_t origin_ = 0;       // ring frame where the file starts
    int64_t blockPlace_ = 0;   // place in the file of the last block
    bool placeKnown_ = false;  // the place of the epoch is exact
    bool blockPlayed_ = false;

    // Control side, under mutex_
    mutable std::mutex mutex_;
    uint32_t epoch_ = 0;
    TrackState state_ = TrackState::Idle;
    std::unique_ptr<IDecoder> cur_;
    std::unique_ptr<IDecoder> next_;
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
    bool loop_ = false;
    uint64_t loops_ = 0;
};

}  // namespace jamzero::player
