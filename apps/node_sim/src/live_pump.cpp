#include "audionode/sim/live_pump.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace audionode::sim {

LivePump::LivePump(Simulator& simulator, std::string node, bool liveInput, uint32_t marginFrames)
    : simulator_(simulator),
      node_(std::move(node)),
      blockFrames_(simulator.spec().blockFrames),
      sampleRate_(simulator.spec().sampleRate) {
    for (const auto& n : simulator.spec().nodes) {
        if (n.name == node_) inputChannels_ = n.capture.channels;
    }
    if (liveInput) input_ = std::make_unique<desktop::LiveInput>(inputChannels_, blockFrames_, marginFrames);
    simulator_.useLiveIo(node_, input_.get(), &output_);
    simulator_.setPlayerServiceExternal(true);
}

void LivePump::pushInput(const float* interleaved, uint32_t frames, uint32_t deviceChannels, uint32_t firstChannel) noexcept {
    if (input_) input_->push(interleaved, frames, deviceChannels, firstChannel);
}

void LivePump::render(float* interleaved, uint32_t frames) noexcept {
    const auto begin = std::chrono::steady_clock::now();
    const double blockSeconds = static_cast<double>(blockFrames_) / sampleRate_;
    // Each pass runs about one block; the cap only matters if the node stops producing (end of the scenario)
    for (uint32_t pass = 0; output_.availableFrames() < frames && pass < 16; ++pass) simulator_.runFor(blockSeconds);
    const uint64_t starvedBefore = output_.starvedFrames();
    output_.drain(interleaved, frames);
    starved_.fetch_add(output_.starvedFrames() - starvedBefore, std::memory_order_relaxed);
    float peak = 0.0f;
    for (uint32_t i = 0; i < frames * 2; ++i) peak = std::max(peak, std::fabs(interleaved[i]));
    float seen = outputPeak_.load(std::memory_order_relaxed);
    while (peak > seen && !outputPeak_.compare_exchange_weak(seen, peak, std::memory_order_relaxed)) {
    }

    const uint64_t ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - begin).count());
    callbacks_.fetch_add(1, std::memory_order_relaxed);
    totalNs_.fetch_add(ns, std::memory_order_relaxed);
    if (ns > static_cast<uint64_t>(static_cast<double>(frames) * 1e9 / sampleRate_)) late_.fetch_add(1, std::memory_order_relaxed);
    uint64_t worst = worstNs_.load(std::memory_order_relaxed);
    while (ns > worst && !worstNs_.compare_exchange_weak(worst, ns, std::memory_order_relaxed)) {
    }
}

void LivePump::resetCounters() {
    output_.clear();
    if (input_) input_->reset();
    callbacks_ = 0;
    late_ = 0;
    totalNs_ = 0;
    worstNs_ = 0;
    starved_ = 0;
}

LivePumpStats LivePump::stats() const {
    LivePumpStats s;
    s.callbacks = callbacks_.load(std::memory_order_relaxed);
    s.lateCallbacks = late_.load(std::memory_order_relaxed);
    if (s.callbacks > 0) s.meanMicros = static_cast<double>(totalNs_.load(std::memory_order_relaxed)) * 1e-3 / static_cast<double>(s.callbacks);
    s.worstMicros = static_cast<double>(worstNs_.load(std::memory_order_relaxed)) * 1e-3;
    s.starvedFrames = starved_.load(std::memory_order_relaxed);
    return s;
}

}  // namespace audionode::sim
