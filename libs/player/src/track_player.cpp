#include "jamzero/player/track_player.hpp"

#include <algorithm>
#include <cmath>

#include "jamzero/player/mp3_stream.hpp"

namespace jamzero::player {

bool TrackPlayer::configure(const TrackPlayerConfig& config) {
    if (config.sampleRate == 0 || config.ringFrames < 4096 || (config.ringFrames & (config.ringFrames - 1)) != 0) return false;
    if (config.fadeFrames == 0 || config.primeFrames >= config.ringFrames / 2) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_ = config;
    ring_.assign(static_cast<size_t>(config.ringFrames) * 2, 0);
    mask_ = config.ringFrames - 1;
    pcm_.assign(kMp3MaxFrameSamples * 2, 0);
    return true;
}

bool TrackPlayer::play(config::IFileSource& source, const std::string& path, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto fail = [&](const std::string& why) {
        error_ = why;
        if (error) *error = why;
        return false;
    };
    if (ring_.empty()) return fail("player not configured");
    std::string why;
    std::unique_ptr<IDecoder> stream = openDecoder(source, path, &why);
    if (!stream) return fail(why);
    // The filter bank is built here, on the caller's thread, and handed to the player when the track starts
    auto resampler = std::make_unique<Resampler>();
    if (!resampler->configure(stream->info().sampleRate, cfg_.sampleRate, stream->info().channels, kMp3MaxFrameSamples)) {
        return fail(path + ": unsupported sample rate " + std::to_string(stream->info().sampleRate));
    }
    error_.clear();
    pendingSeek_ = false;
    reuse_ = false;
    next_ = std::move(stream);
    nextResampler_ = std::move(resampler);
    nextPath_ = path;
    if (silent_.load(std::memory_order_acquire) && state_ != TrackState::Starting) {
        startNextLocked();
    } else {
        // Fade the running track out; service() starts the staged one when the audio thread is silent
        state_ = TrackState::Starting;
        ctrl_.store(epoch_ << 1, std::memory_order_release);
    }
    return true;
}

void TrackPlayer::setLoop(bool loop) {
    std::lock_guard<std::mutex> lock(mutex_);
    loop_ = loop;
}

void TrackPlayer::stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    next_.reset();
    nextResampler_.reset();
    cur_.reset();
    pendingSeek_ = false;
    reuse_ = false;
    state_ = TrackState::Idle;
    ctrl_.store(epoch_ << 1, std::memory_order_release);
}

bool TrackPlayer::seek(uint64_t positionFrames) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == TrackState::Playing && cur_) {
        // Same stream, moved when the audio thread is silent
        next_ = std::move(cur_);
        nextPath_ = curPath_;
        reuse_ = true;
        state_ = TrackState::Starting;
        ctrl_.store(epoch_ << 1, std::memory_order_release);
    } else if (state_ != TrackState::Starting || !next_) {
        return false;
    }
    pendingSeek_ = true;
    seekFrames_ = reuse_ && durationFrames_ > 0 ? std::min(positionFrames, durationFrames_) : positionFrames;
    return true;
}

void TrackPlayer::startNextLocked() {
    cur_ = std::move(next_);
    curPath_ = nextPath_;
    const StreamInfo& info = cur_->info();
    srcChannels_ = info.channels;
    durationFrames_ = info.totalSamples * cfg_.sampleRate / info.sampleRate;
    if (reuse_) {
        resampler_.reset();  // same stream as before: the filter bank stays, only its history is cleared
    } else {
        resampler_ = std::move(*nextResampler_);
        out_.assign((resampler_.maxOutFrames(kMp3MaxFrameSamples) + 1) * 2, 0);
    }
    baseFrames_ = 0;
    if (pendingSeek_) {
        baseFrames_ = durationFrames_ > 0 ? std::min(seekFrames_, durationFrames_) : seekFrames_;
        cur_->seek(baseFrames_ * info.sampleRate / cfg_.sampleRate);
    }
    startFrame_.store(baseFrames_, std::memory_order_relaxed);
    startExact_.store(!pendingSeek_ || cur_->exact(), std::memory_order_relaxed);
    loopHead_.store(0, std::memory_order_relaxed);
    pendingSeek_ = false;
    reuse_ = false;
    durationExact_ = info.totalExact;
    loops_ = 0;
    eofSent_ = false;
    eof_.store(false, std::memory_order_relaxed);
    finished_.store(false, std::memory_order_relaxed);
    state_ = TrackState::Playing;
    ++epoch_;
    ctrl_.store((epoch_ << 1) | 1u, std::memory_order_release);
}

void TrackPlayer::pushFramesLocked(const int16_t* pcm, size_t frames) {
    uint64_t head = head_.load(std::memory_order_relaxed);
    for (size_t i = 0; i < frames; ++i, ++head) {
        const size_t slot = static_cast<size_t>(head & mask_) * 2;
        const int16_t l = pcm[i * srcChannels_];
        ring_[slot] = l;
        ring_[slot + 1] = srcChannels_ == 2 ? pcm[i * 2 + 1] : l;
    }
    head_.store(head, std::memory_order_release);
}

bool TrackPlayer::pumpOneFrameLocked() {
    uint32_t samples = cur_->decode(pcm_.data());
    if (samples == 0 && loop_ && cur_->seek(0)) {
        // The resampler keeps its history: the start follows the end without a seam
        samples = cur_->decode(pcm_.data());
        if (samples > 0) {
            ++loops_;
            loopHead_.store(head_.load(std::memory_order_relaxed), std::memory_order_relaxed);  // seen with the frames pushed next
        }
    }
    if (samples == 0) {
        const size_t tail = resampler_.flush(out_.data());
        pushFramesLocked(out_.data(), tail);
        return false;
    }
    const size_t produced = resampler_.process(pcm_.data(), samples, out_.data());
    pushFramesLocked(out_.data(), produced);
    return true;
}

void TrackPlayer::service() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == TrackState::Starting) {
        if (next_ && silent_.load(std::memory_order_acquire)) startNextLocked();
        return;
    }
    if (state_ != TrackState::Playing) return;
    if (finished_.load(std::memory_order_acquire)) {
        state_ = TrackState::Finished;
        cur_.reset();
        ctrl_.store(epoch_ << 1, std::memory_order_release);
        return;
    }
    // The audio thread must have dropped the previous track's audio before new frames go in
    if (eofSent_ || ack_.load(std::memory_order_acquire) != epoch_) return;
    const uint64_t maxOut = resampler_.maxOutFrames(kMp3MaxFrameSamples) + kResampleTaps;
    for (uint32_t pass = 0; pass < cfg_.servicePasses; ++pass) {
        const uint64_t used = head_.load(std::memory_order_relaxed) - tail_.load(std::memory_order_acquire);
        if (cfg_.ringFrames - used < maxOut) break;
        if (!pumpOneFrameLocked()) {
            eofSent_ = true;
            eof_.store(true, std::memory_order_release);
            break;
        }
    }
}

TrackStatus TrackPlayer::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    TrackStatus s;
    s.state = state_;
    s.path = state_ == TrackState::Starting ? nextPath_ : curPath_;
    if (state_ == TrackState::Idle) s.path.clear();
    s.durationFrames = state_ == TrackState::Idle ? 0 : durationFrames_;
    s.durationExact = durationExact_;
    if (state_ == TrackState::Starting) {
        s.positionFrames = pendingSeek_ ? seekFrames_ : 0;
    } else if (state_ == TrackState::Playing) {
        // Until the audio thread has switched to this epoch, its counter still belongs to the previous one
        const bool switched = ack_.load(std::memory_order_acquire) == epoch_;
        s.positionFrames = baseFrames_ + (switched ? played_.load(std::memory_order_relaxed) : 0);
    }
    if (state_ == TrackState::Finished) s.positionFrames = durationFrames_;
    // After a loop the counter keeps growing: the place in the track is its remainder
    if (loops_ > 0 && durationFrames_ > 0) s.positionFrames %= durationFrames_;
    s.loop = loop_;
    s.loops = loops_;
    s.underruns = underruns_.load(std::memory_order_relaxed);
    s.error = error_;
    return s;
}

void TrackPlayer::read(AudioBlock& out) noexcept {
    blockPlayed_ = false;
    const uint32_t ctrl = ctrl_.load(std::memory_order_acquire);
    const uint32_t epoch = ctrl >> 1;
    const bool want = (ctrl & 1u) != 0;
    if (epoch != seen_) {
        // New track: forget whatever the previous one left in the ring
        tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release);
        seen_ = epoch;
        played_.store(0, std::memory_order_relaxed);
        gain_ = 0.0f;
        primed_ = false;
        origin_ = static_cast<int64_t>(tail_.load(std::memory_order_relaxed)) - static_cast<int64_t>(startFrame_.load(std::memory_order_relaxed));
        placeKnown_ = startExact_.load(std::memory_order_relaxed);
        ack_.store(epoch, std::memory_order_release);
    }
    const uint32_t frames = out.frames;
    float* left = out.channelCount > 0 ? out.channels[0] : nullptr;
    float* right = out.channelCount > 1 ? out.channels[1] : nullptr;
    auto silence = [&]() {
        for (uint32_t c = 0; c < out.channelCount; ++c) std::fill_n(out.channels[c], frames, 0.0f);
    };
    if (!want && gain_ <= 0.0f) {
        levelNow_ = level_.load(std::memory_order_relaxed);  // unheard: the next track starts at its level
        silence();
        silent_.store(true, std::memory_order_release);
        return;
    }
    silent_.store(false, std::memory_order_relaxed);

    const bool eof = eof_.load(std::memory_order_acquire);
    const uint64_t head = head_.load(std::memory_order_acquire);
    uint64_t tail = tail_.load(std::memory_order_relaxed);
    const uint64_t avail = head - tail;
    if (!primed_ && (avail >= cfg_.primeFrames || eof)) primed_ = true;
    // A block is consumed whole, except the last one of a track
    const uint32_t n = primed_ && (avail >= frames || (eof && avail > 0)) ? static_cast<uint32_t>(std::min<uint64_t>(avail, frames)) : 0;

    const uint64_t loopHead = loopHead_.load(std::memory_order_relaxed);
    if (loopHead != 0 && tail >= loopHead) {
        origin_ = static_cast<int64_t>(loopHead);
        placeKnown_ = true;
    }
    blockPlace_ = static_cast<int64_t>(tail) - origin_;
    blockPlayed_ = n > 0;

    const float step = 1.0f / static_cast<float>(cfg_.fadeFrames);
    constexpr float kScale = 1.0f / 32768.0f;
    float g = gain_;
    // A change of level glides over about 20 ms
    const float level = level_.load(std::memory_order_relaxed);
    const float glide = std::min(1.0f, static_cast<float>(frames) / (0.02f * static_cast<float>(cfg_.sampleRate)));
    const float levelEnd = std::fabs(level - levelNow_) < 1e-4f ? level : levelNow_ + glide * (level - levelNow_);
    const float levelStep = (levelEnd - levelNow_) / static_cast<float>(frames);
    float v = levelNow_;
    for (uint32_t i = 0; i < frames; ++i) {
        g = want ? std::min(1.0f, g + step) : std::max(0.0f, g - step);
        float l = 0.0f;
        float r = 0.0f;
        if (i < n) {
            const size_t slot = static_cast<size_t>((tail + i) & mask_) * 2;
            l = ring_[slot] * kScale * g * v;
            r = ring_[slot + 1] * kScale * g * v;
        }
        v += levelStep;
        if (left) left[i] = l;
        if (right) right[i] = r;
    }
    for (uint32_t c = 2; c < out.channelCount; ++c) std::fill_n(out.channels[c], frames, 0.0f);
    gain_ = g;
    levelNow_ = levelEnd;

    tail += n;
    tail_.store(tail, std::memory_order_release);
    played_.fetch_add(n, std::memory_order_relaxed);
    if (want && primed_ && n < frames) {
        if (eof && avail == n) {
            finished_.store(true, std::memory_order_release);
        } else if (!eof) {
            underruns_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

bool TrackPlayer::playhead(double& frame) const noexcept {
    frame = static_cast<double>(blockPlace_);
    return blockPlayed_ && placeKnown_;
}

}  // namespace jamzero::player
