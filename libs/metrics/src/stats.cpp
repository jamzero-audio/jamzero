#include "audionode/metrics/stats.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace audionode::metrics {

namespace {

// Nearest-rank percentile on a sorted vector
double percentile(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) return 0.0;
    // The epsilon keeps products such as 0.999 * 1000 (= 999.0000000000001) from rounding up a rank
    const double rank = std::ceil(p / 100.0 * static_cast<double>(sorted.size()) - 1e-9);
    size_t index = rank < 1.0 ? 0 : static_cast<size_t>(rank) - 1;
    if (index >= sorted.size()) index = sorted.size() - 1;
    return sorted[index];
}

}  // namespace

Summary summarize(std::vector<double> samples) {
    Summary s;
    s.count = samples.size();
    if (samples.empty()) return s;
    std::sort(samples.begin(), samples.end());
    s.min = samples.front();
    s.max = samples.back();
    s.mean = std::accumulate(samples.begin(), samples.end(), 0.0) / static_cast<double>(samples.size());
    s.p50 = percentile(samples, 50.0);
    s.p95 = percentile(samples, 95.0);
    s.p99 = percentile(samples, 99.0);
    s.p999 = percentile(samples, 99.9);
    return s;
}

Summary SampleRecorder::summarize() const {
    std::vector<double> copy(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(size()));
    Summary s = metrics::summarize(std::move(copy));
    s.dropped = dropped_.load(std::memory_order_relaxed);
    return s;
}

}  // namespace audionode::metrics
