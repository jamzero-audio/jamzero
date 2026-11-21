// Real-time engine: oversampling, knob smoothing and the circuit solver behind a simple block interface.
// Generic on the scalar type R used per sample (float or double).
// Vendored from the fuzz-factory project (cpp/fuzzcore at commit b8efb76). Local change: recover() and StreamResamplerT::clear(), so a diverged
// circuit restarts on the audio thread without any heap allocation (reset() re-designs the resampler and allocates); nothing else is edited.
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

#include "fuzz_model.hpp"
#include "fuzz_solver.hpp"

namespace fuzz {

// Windowed-sinc FIR used for both the up- and the down-sampler (same design as the Python reference)
template <typename R>
class StreamResamplerT {
public:
    void init(int factor, double sample_rate) {
        f_ = factor;
        if (f_ <= 1) return;
        const int taps = 16 * f_ + 1;
        const double pi = 3.14159265358979323846;
        const double cutoff = std::fmin(20000.0, 0.45 * sample_rate) / (sample_rate * f_ * 0.5); // fraction of Nyquist
        std::vector<double> h(taps, 0.0);
        const int M = taps - 1;
        double sum = 0.0;
        for (int n = 0; n < taps; ++n) {
            const double x = n - 0.5 * M;
            const double sinc = (x == 0.0) ? 1.0 : std::sin(pi * cutoff * x) / (pi * cutoff * x);
            h[n] = cutoff * sinc * (0.54 - 0.46 * std::cos(2.0 * pi * n / M));
            sum += h[n];
        }
        ld_ = taps;
        hd_.assign(ld_, R(0));
        for (int n = 0; n < taps; ++n) hd_[n] = R(h[n] / sum);
        // polyphase branches of the up-sampler (gain f folded in), zero-padded to the same length
        lu_ = taps / f_ + 1;
        hu_.assign(f_ * lu_, R(0));
        for (int r = 0; r < f_; ++r)
            for (int m = 0; m * f_ + r < taps; ++m) hu_[r * lu_ + m] = hd_[m * f_ + r] * R(f_);
        // histories are stored twice (mirrored), so the last L samples are always contiguous: no index wrap in the filters
        xu_.assign(2 * lu_, R(0));
        xd_.assign(2 * ld_, R(0));
        pu_ = pd_ = 0;
    }
    int factor() const { return f_; }
    // Clears the filter histories without touching the taps (no allocation)
    void clear() {
        std::fill(xu_.begin(), xu_.end(), R(0));
        std::fill(xd_.begin(), xd_.end(), R(0));
        pu_ = pd_ = 0;
    }

    // one input sample -> f output samples
    FUZZ_HOT void up(R x, R* out) {
        if (f_ <= 1) { out[0] = x; return; }
        pu_ = pu_ == 0 ? lu_ - 1 : pu_ - 1;
        xu_[pu_] = xu_[pu_ + lu_] = x;
        const R* p = &xu_[pu_]; // p[m] = input m samples ago
        const R* c = hu_.data();
        for (int r = 0; r < f_; ++r, c += lu_) {
            R s = R(0);
            FUZZ_UNROLL
            for (int m = 0; m < lu_; ++m) s += c[m] * p[m];
            out[r] = s;
        }
    }

    // f input samples -> one output sample
    FUZZ_HOT R down(const R* in) {
        if (f_ <= 1) return in[0];
        R res = R(0);
        for (int r = 0; r < f_; ++r) {
            pd_ = pd_ == 0 ? ld_ - 1 : pd_ - 1;
            xd_[pd_] = xd_[pd_ + ld_] = in[r];
            if (r == 0) {
                const R* p = &xd_[pd_];
                const R* c = hd_.data();
                R s = R(0);
                FUZZ_UNROLL
                for (int k = 0; k < ld_; ++k) s += c[k] * p[k];
                res = s;
            }
        }
        return res;
    }

private:
    int f_ = 1, lu_ = 0, ld_ = 0;
    std::vector<R> hu_, hd_, xu_, xd_;
    int pu_ = 0, pd_ = 0;
};

template <typename R>
class EngineT {
public:
    static constexpr int SUB = 32; // knob smoothing / restamping granularity in input samples

    explicit EngineT(double sample_rate = 48000.0, int os_factor = 2) { init(sample_rate, os_factor); }

    void init(double sample_rate, int os_factor) {
        sr_ = sample_rate;
        os_ = os_factor < 1 ? 1 : (os_factor > 8 ? 8 : os_factor);
        rs_.init(os_, sr_);
        update_alpha();
        reset();
    }

    Params& params() { return params_; }
    void set_target(const Knobs& k) { knob_array(k, target_); }
    void set_knobs_now(const Knobs& k) {
        knob_array(k, target_);
        knob_array(k, cur_);
    }
    void set_smoothing_ms(double ms) {
        tau_ = ms * 1e-3;
        update_alpha();
    }
    void set_probe(int node) { probe_ = node; }
    void set_input_trim_db(double db) { trim_ = R(std::pow(10.0, db / 20.0)); }
    const CircuitT<R>& circuit() const { return circ_; }
    Knobs current() const {
        Knobs k;
        k.V = double(cur_[0]); k.G = double(cur_[1]); k.C = double(cur_[2]); k.D = double(cur_[3]); k.S = double(cur_[4]);
        return k;
    }
    long failures() const { return nfail_; }
    void mark_params_dirty() { params_dirty_ = true; }
    void set_exact_restamp(bool on) { circ_.set_exact_restamp(on); } // full model rebuild at each knob change (validation)

    // Rebuild the circuit from the current parameters and recompute the DC operating point
    FUZZ_COLD void reset() {
        for (int i = 0; i < NKNOB; ++i) applied_[i] = cur_[i];
        params_dirty_ = false;
        circ_.set_params(params_);
        circ_.set_knobs(cur_);
        circ_.dc_point();
        circ_.prepare(1.0 / (sr_ * os_));
        rs_.init(os_, sr_);
    }

    // Restarts the circuit from its DC point after a divergence: like reset() but real-time safe (no allocation; the circuit setup is a few tens of microseconds)
    FUZZ_COLD void recover() {
        for (int i = 0; i < NKNOB; ++i) applied_[i] = cur_[i];
        params_dirty_ = false;
        circ_.set_knobs(cur_);
        circ_.dc_point();
        circ_.prepare(1.0 / (sr_ * os_));
        rs_.clear();
    }

    // Process n samples (mono). The output is the probed node voltage in volts.
    void process(const float* in, float* out, int n) {
        R up[8], dn[8];
        int pos = 0;
        while (pos < n) {
            const int m = (n - pos) < SUB ? (n - pos) : SUB;
            // smooth the knobs once per chunk and restamp the circuit when something moved (all in R: no double in the audio path)
            const R alpha = m == SUB ? alpha_sub_ : alpha_for(m);
            bool moved = params_dirty_;
            for (int i = 0; i < NKNOB; ++i) {
                cur_[i] += (target_[i] - cur_[i]) * alpha;
                moved |= std::fabs(cur_[i] - applied_[i]) > R(1e-3);
            }
            if (moved) {
                // parts, temperature or battery changed: new baseline models (double precision, the only such work outside reset)
                if (params_dirty_) circ_.set_params(params_);
                circ_.set_knobs(cur_);
                if (params_dirty_) reprepare();
                for (int i = 0; i < NKNOB; ++i) applied_[i] = cur_[i];
                params_dirty_ = false;
            }
            bool bad = false;
            const R gin = circ_.in_gain();
            for (int i = 0; i < m; ++i) {
                rs_.up(R(in[pos + i]) * trim_, up);
                for (int r = 0; r < os_; ++r) {
                    if (!circ_.step(up[r] * gin)) ++nfail_;
                    dn[r] = circ_.node(probe_);
                }
                const R y = rs_.down(dn);
                if (!std::isfinite(y) || std::fabs(y) > R(100)) bad = true;
                out[pos + i] = static_cast<float>(y);
            }
            if (bad) {
                for (int i = 0; i < m; ++i) out[pos + i] = 0.0f;
                recover();
            }
            pos += m;
        }
    }

private:
    double sr_ = 48000.0, tau_ = 0.03;
    R trim_ = R(1);
    int os_ = 2, probe_ = NOUT;
    Params params_;
    R target_[NKNOB] = {R(0), R(0), R(5), R(5), R(3.7)}; // knob positions V, G, C, D, S: where they are heading,
    R cur_[NKNOB] = {R(0), R(0), R(5), R(5), R(3.7)};    // where the smoothing has brought them,
    R applied_[NKNOB] = {R(0), R(0), R(5), R(5), R(3.7)}; // and what the circuit was last stamped with
    R alpha_sub_ = R(0);                                 // smoothing coefficient of a full chunk
    CircuitT<R> circ_;
    StreamResamplerT<R> rs_;
    long nfail_ = 0;
    bool params_dirty_ = false;

    FUZZ_COLD void reprepare() { circ_.prepare(1.0 / (sr_ * os_)); }

    // Smoothing coefficient of a chunk of m samples
    FUZZ_COLD R alpha_for(int m) const { return R(1.0 - std::exp(-(m / sr_) / tau_)); }
    void update_alpha() { alpha_sub_ = alpha_for(SUB); }
};

using Engine = EngineT<double>;

} // namespace fuzz
