#include "jamzero/desktop/drift_ring.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace jamzero::desktop {

namespace {
constexpr double kSmoothSeconds = 0.5;   // averaging of the measured distance (ASSUMED)
constexpr double kCorrectSeconds = 2.0;  // time constant of the correction, slow enough to stay inaudible (ASSUMED)
constexpr double kMaxCorrection = 0.002; // 3.5 cents, reached only after a stall
constexpr uint64_t kNeighbours = 3;      // frames the interpolation reads around its position
constexpr double kLearnSeconds = 0.1;    // silence at the start, while the packets of both sides are measured
constexpr double kMaxMargin = 0.02;      // seconds, the most the late calls may add
}  // namespace

bool PacketMeter::add(uint32_t frames, double now, double rate) noexcept {
    // Closer to the last call than it would be at the pace of the sound: the same packet (0.6: room for the jitter of steady calls)
    const bool same = count + current > 0 && now - lastAt < 0.6 * lastFrames / rate;
    if (!same) {
        if (current > 0) recent[count++ % kRecent] = current;
        current = 0;
    }
    current += frames;
    lastFrames = frames;
    lastAt = now;
    return !same;
}

uint32_t PacketMeter::usual() const noexcept {
    // The third largest of the recent ones: a thread that caught up once after a stall does not count
    const uint32_t seen = std::min(count, kRecent);
    if (seen == 0) return current;
    uint32_t top[3] = {};
    for (uint32_t i = 0; i < seen; ++i) {
        uint32_t v = recent[i];
        for (uint32_t& t : top) {
            if (v > t) std::swap(v, t);
        }
    }
    return top[seen < 8 ? 0 : 2];
}

void DriftRing::prepare(uint32_t channels, uint32_t sampleRate, uint32_t pushFrames, uint32_t pullFrames, uint32_t marginFrames) {
    channels_ = std::max(channels, 1u);
    rate_ = std::max(sampleRate, 1u);
    margin_ = static_cast<double>(marginFrames) + kNeighbours;
    target_ = pushFrames + pullFrames + margin_;
    capacity_ = 1;
    while (capacity_ < 8 * (pushFrames + pullFrames + marginFrames) || capacity_ < 0.3 * rate_) capacity_ <<= 1;
    ring_.assign(static_cast<size_t>(capacity_) * channels_, 0.0f);
    write_ = 0;
    read_ = 0;
    packetAt_ = 0.0;
    packetBase_ = 0;
    pushPacket_ = pushFrames;
    measuredPush_ = 0;
    pushes_ = PacketMeter{};
    pulls_ = PacketMeter{};
    frac_ = error_ = 0.0;
    firstPull_ = -1.0;
    primed_ = false;
    gaps_ = 0;
}

void DriftRing::push(const float* interleaved, uint32_t frames, double now) noexcept {
    const uint64_t w = write_.load(std::memory_order_relaxed);
    if (pushes_.add(frames, now, rate_)) {
        pushPacket_.store(std::min(pushes_.usual(), capacity_ / 8), std::memory_order_relaxed);
        if (pushes_.count >= 8) measuredPush_.store(pushes_.usual(), std::memory_order_relaxed);
        packetBase_.store(w, std::memory_order_relaxed);
        packetAt_.store(now, std::memory_order_relaxed);
    }
    const uint64_t used = w - read_.load(std::memory_order_acquire) + kNeighbours;  // the frame before the reader is still read
    const uint32_t n = used >= capacity_ ? 0 : std::min(frames, static_cast<uint32_t>(capacity_ - used));
    for (uint32_t i = 0; i < n; ++i) {
        std::copy_n(interleaved + static_cast<size_t>(i) * channels_, channels_, &ring_[static_cast<size_t>((w + i) & (capacity_ - 1)) * channels_]);
    }
    write_.store(w + n, std::memory_order_release);
}

void DriftRing::pull(float* out, uint32_t frames, double now) noexcept {
    const uint64_t w = write_.load(std::memory_order_acquire);
    uint64_t r = read_.load(std::memory_order_relaxed);
    const bool newPacket = pulls_.add(frames, now, rate_);
    const double pushPacket = pushPacket_.load(std::memory_order_relaxed);
    const double target = pushPacket + std::min(std::max(pulls_.usual(), frames), capacity_ / 8) + margin_;
    target_.store(target, std::memory_order_relaxed);
    if (firstPull_ < 0.0) firstPull_ = now;

    // What the device has captured by now, as if it wrote one frame at a time: without this the distance moves in steps
    const double elapsed = std::clamp(now - packetAt_.load(std::memory_order_relaxed), 0.0, 2.0 * pushPacket / rate_) * rate_;
    const double captured = static_cast<double>(packetBase_.load(std::memory_order_relaxed)) + pushPacket + elapsed;

    // Far too much waiting (the output had stopped): start again from the target rather than play late for seconds
    if (primed_ && error_ > 0.02 * rate_) primed_ = false;
    if (!primed_) {
        const double start = captured - target;
        const bool ready = newPacket && now - firstPull_ >= kLearnSeconds && start >= static_cast<double>(r) &&
                           start + frames + kNeighbours <= static_cast<double>(w);
        if (!ready) {
            // Nothing plays: let the capture go on without filling the ring
            if (w - r > capacity_ / 2) read_.store(w - capacity_ / 2, std::memory_order_release);
            std::fill_n(out, static_cast<size_t>(frames) * channels_, 0.0f);
            return;
        }
        r = static_cast<uint64_t>(start);
        frac_ = start - static_cast<double>(r);
        error_ = 0.0;
        primed_ = true;
    } else if (newPacket) {
        // Once per packet: inside one, the reader runs ahead of the time
        const double distance = captured - static_cast<double>(r) - frac_;
        error_ += std::min(1.0, pulls_.usual() / (rate_ * kSmoothSeconds)) * (distance - target - error_);
    }

    const double step = 1.0 + std::clamp(error_ / (rate_ * kCorrectSeconds), -kMaxCorrection, kMaxCorrection);
    const double end = frac_ + step * frames;
    if (r + static_cast<uint64_t>(end) + kNeighbours > w) {
        std::fill_n(out, static_cast<size_t>(frames) * channels_, 0.0f);
        gaps_.fetch_add(1, std::memory_order_relaxed);
        margin_ = std::min(margin_ + std::max(frames, 32u), kMaxMargin * rate_);
        primed_ = false;
        return;
    }

    const uint64_t mask = capacity_ - 1;
    for (uint32_t i = 0; i < frames; ++i) {
        const double at = frac_ + step * i;
        const uint64_t whole = static_cast<uint64_t>(at);
        const float t = static_cast<float>(at - static_cast<double>(whole));
        const float* a = &ring_[static_cast<size_t>((r + whole - 1) & mask) * channels_];
        const float* b = &ring_[static_cast<size_t>((r + whole) & mask) * channels_];
        const float* c = &ring_[static_cast<size_t>((r + whole + 1) & mask) * channels_];
        const float* d = &ring_[static_cast<size_t>((r + whole + 2) & mask) * channels_];
        for (uint32_t ch = 0; ch < channels_; ++ch) {
            // Cubic Hermite through the two middle frames
            const float c1 = 0.5f * (c[ch] - a[ch]);
            const float c2 = a[ch] - 2.5f * b[ch] + 2.0f * c[ch] - 0.5f * d[ch];
            const float c3 = 0.5f * (d[ch] - a[ch]) + 1.5f * (b[ch] - c[ch]);
            out[static_cast<size_t>(i) * channels_ + ch] = ((c3 * t + c2) * t + c1) * t + b[ch];
        }
    }
    const uint64_t moved = static_cast<uint64_t>(end);
    frac_ = end - static_cast<double>(moved);
    read_.store(r + moved, std::memory_order_release);
}

}  // namespace jamzero::desktop
