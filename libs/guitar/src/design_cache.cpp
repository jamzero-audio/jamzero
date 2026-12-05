#include "design_cache.hpp"

#include "jamzero/guitar/neural_model.hpp"
#include "native_wavenet.hpp"

namespace jamzero::guitar {

DesignCacheCounters& designCacheCounters() noexcept {
    static DesignCacheCounters counters;
    return counters;
}

// 32 networks of about 200 bytes of ranges each
DesignCache<WaveNetRanges>& waveNetCalibrationCache() {
    static DesignCache<WaveNetRanges> cache(32);
    return cache;
}

// 64 filters of at most 592 taps (2.4 KB each): a profile's input filter and its output filter per cab setting
DesignCache<std::vector<float>>& firTapsCache() {
    static DesignCache<std::vector<float>> cache(64);
    return cache;
}

ModelCacheStats modelCacheStats() noexcept {
    return {designCacheCounters().hits.load(std::memory_order_relaxed), designCacheCounters().misses.load(std::memory_order_relaxed)};
}

void clearDesignCaches() {
    waveNetCalibrationCache().clear();
    firTapsCache().clear();
    designCacheCounters().hits = 0;
    designCacheCounters().misses = 0;
}

}  // namespace jamzero::guitar
