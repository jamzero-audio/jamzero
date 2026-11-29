#include "jamzero/player/recorder.hpp"

#include <algorithm>
#include <cmath>
#include <thread>

namespace jamzero::player {

namespace {

void put16(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v));
    b.push_back(static_cast<uint8_t>(v >> 8));
}

void put32(std::vector<uint8_t>& b, uint32_t v) {
    put16(b, v & 0xFFFFu);
    put16(b, v >> 16);
}

constexpr uint32_t kChannels = 2;
constexpr uint32_t kFrameBytes = kChannels * 3;
constexpr uint64_t kAlignBytes = 4096;

}  // namespace

std::vector<uint8_t> wavHeader24(uint32_t sampleRate, uint32_t channels, uint64_t dataBytes) {
    const uint32_t data = static_cast<uint32_t>(std::min<uint64_t>(dataBytes, Recorder::kMaxDataBytes));
    std::vector<uint8_t> b;
    b.reserve(Recorder::kHeaderBytes);
    b.insert(b.end(), {'R', 'I', 'F', 'F'});
    put32(b, static_cast<uint32_t>(Recorder::kHeaderBytes - 8 + data));
    b.insert(b.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(b, 16);
    put16(b, 1);  // PCM
    put16(b, channels);
    put32(b, sampleRate);
    put32(b, sampleRate * channels * 3);
    put16(b, channels * 3);
    put16(b, 24);
    // Padding up to the data chunk, whose samples start at kHeaderBytes
    const uint32_t junk = static_cast<uint32_t>(Recorder::kHeaderBytes - b.size() - 8 - 8);
    b.insert(b.end(), {'J', 'U', 'N', 'K'});
    put32(b, junk);
    b.insert(b.end(), junk, 0);
    b.insert(b.end(), {'d', 'a', 't', 'a'});
    put32(b, data);
    return b;
}

bool Recorder::configure(const RecorderConfig& config) {
    if (config.sampleRate == 0 || config.ringFrames < 4096 || (config.ringFrames & (config.ringFrames - 1)) != 0) return false;
    if (config.writeFrames == 0 || config.writeFrames > config.ringFrames / 2 || config.headerEveryFrames == 0) return false;
    if (config.writeFrames * kFrameBytes % kAlignBytes != 0) return false;  // whole 4 KiB blocks
    std::lock_guard<std::mutex> lock(mutex_);
    if (writer_) return false;
    cfg_ = config;
    ring_.assign(static_cast<size_t>(config.ringFrames) * kChannels, 0);
    mask_ = config.ringFrames - 1;
    bytes_.reserve(static_cast<size_t>(config.writeFrames) * kFrameBytes);
    return true;
}

void Recorder::setRecover(std::function<bool()> recover) {
    std::lock_guard<std::mutex> lock(mutex_);
    recover_ = std::move(recover);
}

bool Recorder::start(config::IFileSource& source, const std::string& path, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        std::lock_guard<std::mutex> s(statusMutex_);
        error_ = why;
        return false;
    };
    if (ring_.empty()) return fail("recorder not configured");
    if (writer_) return fail("already recording");
    std::string why;
    std::unique_ptr<config::IFileWriter> writer = source.create(path, &why);
    if (!writer) return fail(why);
    const std::vector<uint8_t> header = wavHeader24(cfg_.sampleRate, kChannels, 0);
    if (!writer->append(header.data(), header.size()) || !writer->flush()) {
        writer->close();
        source.remove(path, nullptr);
        return fail(path + ": write error");
    }
    writer_ = std::move(writer);
    source_ = &source;
    recoveries_ = 0;
    dataBytes_ = 0;
    sinceHeader_ = 0;
    tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release);
    taken_.store(0, std::memory_order_relaxed);
    dropped_.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> s(statusMutex_);
        recording_ = true;
        path_ = path;
        error_.clear();
    }
    armed_.store(true, std::memory_order_release);
    return true;
}

void Recorder::push(const ConstAudioBlock& block) noexcept {
    inPush_.store(true, std::memory_order_seq_cst);
    if (!armed_.load(std::memory_order_seq_cst) || block.channelCount == 0) {
        inPush_.store(false, std::memory_order_release);
        return;
    }
    const uint64_t head = head_.load(std::memory_order_relaxed);
    const uint64_t tail = tail_.load(std::memory_order_acquire);
    if (cfg_.ringFrames - (head - tail) < block.frames) {
        dropped_.fetch_add(block.frames, std::memory_order_relaxed);  // the card fell behind: a gap rather than a stall
    } else {
        const float* left = block.channels[0];
        const float* right = block.channelCount > 1 ? block.channels[1] : left;
        constexpr float kScale = 8388607.0f;
        for (uint32_t i = 0; i < block.frames; ++i) {
            const size_t slot = static_cast<size_t>((head + i) & mask_) * kChannels;
            const float l = std::clamp(left[i], -1.0f, 1.0f);
            const float r = std::clamp(right[i], -1.0f, 1.0f);
            ring_[slot] = static_cast<int32_t>(std::lrint(l == l ? l * kScale : 0.0f));
            ring_[slot + 1] = static_cast<int32_t>(std::lrint(r == r ? r * kScale : 0.0f));
        }
        head_.store(head + block.frames, std::memory_order_release);
    }
    taken_.fetch_add(block.frames, std::memory_order_relaxed);
    inPush_.store(false, std::memory_order_release);
}

bool Recorder::drainLocked(bool all) {
    uint64_t tail = tail_.load(std::memory_order_relaxed);
    uint64_t left = head_.load(std::memory_order_acquire) - tail;
    while (left > 0 && (all || left >= cfg_.writeFrames)) {
        const uint64_t room = (kMaxDataBytes - dataBytes_) / kFrameBytes;
        if (room == 0) {
            failLocked("the recording reached the largest WAV file (4 GiB)");
            return false;
        }
        const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>({left, cfg_.writeFrames, room}));
        bytes_.clear();
        for (uint32_t i = 0; i < n; ++i) {
            const size_t slot = static_cast<size_t>((tail + i) & mask_) * kChannels;
            for (uint32_t c = 0; c < kChannels; ++c) {
                const uint32_t v = static_cast<uint32_t>(ring_[slot + c]);
                bytes_.push_back(static_cast<uint8_t>(v));
                bytes_.push_back(static_cast<uint8_t>(v >> 8));
                bytes_.push_back(static_cast<uint8_t>(v >> 16));
            }
        }
        tail += n;
        tail_.store(tail, std::memory_order_release);  // the audio thread may reuse the space now
        if (!writeChunkLocked()) {
            failLocked(path_ + ": write error (card full or removed?)");
            return false;
        }
        dataBytes_ += bytes_.size();
        sinceHeader_ += n;
        left -= n;
        if (sinceHeader_ >= cfg_.headerEveryFrames) {
            sinceHeader_ = 0;
            if (!finishHeaderLocked() && !(recoverLocked() && finishHeaderLocked())) {
                failLocked(path_ + ": write error (card full or removed?)");
                return false;
            }
        }
    }
    return true;
}

bool Recorder::writeChunkLocked() {
    // Written at its place rather than appended: after a recovery the file may end with a piece of a frame
    if (writer_->overwrite(kHeaderBytes + dataBytes_, bytes_.data(), bytes_.size())) return true;
    return recoverLocked() && writer_->overwrite(kHeaderBytes + dataBytes_, bytes_.data(), bytes_.size());
}

bool Recorder::recoverLocked() {
    constexpr uint32_t kMaxRecoveries = 8;  // a card that keeps failing ends the recording
    if (!recover_ || !source_ || recoveries_ >= kMaxRecoveries) return false;
    ++recoveries_;
    writer_->close();
    writer_.reset();
    if (!recover_()) return false;
    // The card keeps what was synced; whatever came after is lost and counted so
    uint64_t size = 0;
    if (!source_->fileSize(path_, size) || size < kHeaderBytes) return false;
    // Rounded down to a whole number of 4 KiB blocks of frames, so the writes after it stay aligned
    const uint64_t block = 3 * kAlignBytes;  // the smallest multiple of both a frame (6 bytes) and 4 KiB
    const uint64_t kept = std::min(dataBytes_, (size - kHeaderBytes) / block * block);
    dropped_.fetch_add((dataBytes_ - kept) / kFrameBytes, std::memory_order_relaxed);
    dataBytes_ = kept;
    writer_ = source_->reopen(path_, nullptr);
    return writer_ != nullptr;
}

bool Recorder::finishHeaderLocked() {
    const std::vector<uint8_t> header = wavHeader24(cfg_.sampleRate, kChannels, dataBytes_);
    return writer_->overwrite(0, header.data(), header.size()) && writer_->flush();
}

void Recorder::failLocked(const std::string& why) {
    armed_.store(false, std::memory_order_seq_cst);
    if (writer_) {
        finishHeaderLocked();  // keep what was written playable if the card still answers
        writer_->close();
        writer_.reset();
    }
    std::lock_guard<std::mutex> s(statusMutex_);
    recording_ = false;
    error_ = why;
}

void Recorder::service() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!writer_) return;
    drainLocked(false);
}

bool Recorder::stop(std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!writer_) {
        if (error) *error = "not recording";
        return false;
    }
    armed_.store(false, std::memory_order_seq_cst);
    // A block being copied right now is finished before the rest is written (one block at most; no wait when audio is idle)
    while (inPush_.load(std::memory_order_seq_cst)) std::this_thread::yield();
    if (!drainLocked(true)) {
        std::lock_guard<std::mutex> s(statusMutex_);
        if (error) *error = error_;
        return false;
    }
    const bool ok = finishHeaderLocked() && writer_->close();
    writer_.reset();
    std::lock_guard<std::mutex> s(statusMutex_);
    recording_ = false;
    if (!ok) {
        error_ = path_ + ": write error (card full or removed?)";
        if (error) *error = error_;
    }
    return ok;
}

RecorderStatus Recorder::status() const {
    RecorderStatus s;
    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        s.recording = recording_;
        s.path = path_;
        s.error = error_;
    }
    s.frames = taken_.load(std::memory_order_relaxed);
    s.droppedFrames = dropped_.load(std::memory_order_relaxed);
    return s;
}

}  // namespace jamzero::player
