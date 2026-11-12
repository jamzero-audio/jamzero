// Shared measurement helpers of the quantization study tools
#pragma once
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>

#include "audionode/testkit/analysis.hpp"
#include "audionode/testkit/signals.hpp"

namespace study {
using namespace audionode;
using namespace audionode::testkit;

inline double db(double v) { return 20.0 * std::log10(std::max(v, 1e-12)); }

struct Quality {
    double snr = 0.0;                // error without its DC part
    double worstWindowSnr = 0.0;     // worst 100 ms window above -80 dBFS
    double worstWindowLevelDb = 0.0;
    double dcDb = -240.0;            // DC offset of the error (inaudible, removed by the output coupling)
    double idleDb = -240.0;          // AC error in the trailing silence
};

// Power of (a - b) after removing its mean, and the mean itself
inline double acError(const Signal& a, const Signal& b, size_t begin, size_t end, double* mean) {
    double m = 0.0;
    for (size_t i = begin; i < end; ++i) m += static_cast<double>(a[i]) - b[i];
    m /= static_cast<double>(std::max<size_t>(end - begin, 1));
    double p = 0.0;
    for (size_t i = begin; i < end; ++i) {
        const double e = static_cast<double>(a[i]) - b[i] - m;
        p += e * e;
    }
    if (mean) *mean = m;
    return p / static_cast<double>(std::max<size_t>(end - begin, 1));
}

inline double acPower(const Signal& s, size_t begin, size_t end) {
    double m = 0.0;
    for (size_t i = begin; i < end; ++i) m += s[i];
    m /= static_cast<double>(std::max<size_t>(end - begin, 1));
    double p = 0.0;
    for (size_t i = begin; i < end; ++i) p += (s[i] - m) * (s[i] - m);
    return p / static_cast<double>(std::max<size_t>(end - begin, 1));
}

// SNR with the DC part of the error removed, worst 100 ms window, and the AC error level in the trailing silence
inline Quality measure(const Signal& ref, const Signal& test, size_t idleFrom) {
    Quality q;
    double dc = 0.0;
    const double err = acError(ref, test, 0, idleFrom, &dc);
    q.snr = err > 0.0 ? 10.0 * std::log10(acPower(ref, 0, idleFrom) / err) : 300.0;
    q.dcDb = db(std::fabs(dc));
    q.worstWindowSnr = 300.0;
    constexpr size_t kWin = 4800;
    for (size_t b = 0; b + kWin <= idleFrom; b += kWin) {
        const double level = rms(ref, b, b + kWin);
        if (level < 1e-4) continue;
        const double e = acError(ref, test, b, b + kWin, nullptr);
        const double s = e > 0.0 ? 10.0 * std::log10(acPower(ref, b, b + kWin) / e) : 300.0;
        if (s < q.worstWindowSnr) {
            q.worstWindowSnr = s;
            q.worstWindowLevelDb = db(level);
        }
    }
    if (ref.size() > idleFrom) q.idleDb = db(std::sqrt(acError(ref, test, idleFrom, ref.size(), nullptr)));
    return q;
}

inline Signal withPeak(const Signal& s, double peakValue) {
    Signal out = s;
    const double p = peak(s);
    const double g = p > 0.0 ? peakValue / p : 1.0;
    for (auto& v : out) v = static_cast<float>(v * g);
    return out;
}

inline bool readText(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}


}  // namespace study
