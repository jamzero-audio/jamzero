// Fuzz Factory, light engine: the same circuit as the Fuzz Maker (fuzz-factory/cpp/fuzzcore), solved with fewer unknowns.
//  - The supply is an ideal 9 V source (the reference: 9 V behind 1 ohm and 47 uF; a few mV of difference).
//  - No transistor charge (junction capacitances, transit times) and no base resistance.
//  - The linear network is reduced once per knob setting to matrices between the 4 capacitors, the input and the 6 junction
//    voltages (the "DK" method): a step is one Newton solve in 6 unknowns, then a matrix update of the capacitors.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>

#ifndef VCRIT_MAX
#define VCRIT_MAX 0.1
#endif
#ifndef FFL_PROF
#define FFL_PROF(k)
#endif
#if defined(__clang__)
#define FFL_UNROLL _Pragma("unroll")
#elif defined(__GNUC__)
#define FFL_UNROLL _Pragma("GCC unroll 16")
#else
#define FFL_UNROLL
#endif
#if defined(__GNUC__) || defined(__clang__)
#define FFL_HOT inline __attribute__((always_inline))
#define FFL_NOINLINE __attribute__((noinline))
#else
#define FFL_HOT inline
#define FFL_NOINLINE
#endif
// Where the solver's code goes (the ESP32-P4 runs code from PSRAM through the caches: the audio path is placed in internal RAM)
#ifndef FFL_SECTION
#define FFL_SECTION
#endif
namespace ffl {

constexpr int N = 13;  // nodes (VP is the ideal supply, ground implicit)
enum Node : int { VS, NIN, NB1, NC1, NB2, NB3, NG, NC3, NE3, NV1, NWV, NOUT, NWD };
constexpr int GND = -1;
// Capacitors: C4, C1, C3, then junction capacitances of Q3. The transistors' own charge is left out but for Q3: without any the circuit
// has instantaneous regenerative loops (several solutions in a step); one or two capacitances at Q3 restore a well-posed step and keep
// the fidelity of all four (compare.py: 0.088 with b-c alone, 0.072 with b-e as well, 0.087 with the four).
#ifndef FFL_NC
#define FFL_NC 5
#endif
constexpr int NC = FFL_NC;
constexpr int NP = 6;   // junction voltages (vbe, vbc of each transistor)
constexpr int NO = NC + 1;  // capacitor voltages + output

struct Bjt {
    double Is, BF, BR, Ise, Ne, VAF, pol;
};
// Same parameters as fuzz_model.hpp (2N3904, AC128 fitted on the real pedal)
inline Bjt q2n3904() { return {6.734e-15, 416.0, 0.74, 6.734e-15, 1.259, 74.0, 1.0}; }
inline Bjt ac128() { return {8.223e-7, 89.85, 0.1, 1.038e-7, 1.5, 30.0, -1.0}; }

struct Params {
    double vbat = 9.0, rsrc = 2000.0, rload = 1e6, k_in = 4.0, vt = 0.025693;
    Bjt q[3] = {q2n3904(), ac128(), ac128()};
    double cbe3 = NC == 5 ? 3e-9 : 0.0, cbc3 = NC == 5 ? 100e-12 : 300e-12;
    double tS = 2.445, tG = 0.385, tD = 1.0, RG = 0.625, c1 = 99.6e-9, c3 = 23.56e-6;
};

constexpr int QC[3] = {NC1, NB3, NE3}, QB[3] = {NB1, NB2, NB3}, QE[3] = {GND, VS, NC3};

// The reduced linear network for one knob setting and step length (h = 0: DC, capacitors open), in the scalar type T
template <typename T>
struct LinT {
    T P0[NP], Pu[NP], Px[NP][NC], K[NP][NP];  // junction voltages = P0 + Pu u + Px x + K i
    T Q0[NO], Qu[NO], Qx[NO][NC], Qi[NO][NP];  // capacitor voltages and output, same form
    T gc[NC];
};
using Lin = LinT<double>;

// What a pot leaves at the end of its travel (ohms). Two pots at their ends in parallel (COMP 0, DRIVE 10) cancel in the single-precision
// elimination when it is much smaller: at 1e-3 the step matrices came out as NaN
#ifndef FFL_POT_END
#define FFL_POT_END 0.1
#endif
// The network is solved for the 2 + NC + NP right-hand sides at once by Gaussian elimination (the nodal matrix of resistors and
// capacitors is diagonally dominant: no pivoting); the junction and capacitor rows are differences of two node voltages.
template <typename T>
inline void build(const Params& p, const double kn[5], double h, LinT<T>& L) {
    auto x01 = [](double k) { return std::clamp(k / 10.0, 0.0, 1.0); };
    const T sS = T(x01(kn[4])), gG = T(1 - x01(kn[1])), cC = T(x01(kn[2])), v = T(x01(kn[0]));
    const T d = std::pow(T(x01(kn[3])), T(p.tD));
    const T full = T(10e3), tiny = T(FFL_POT_END);
    const T rstab = std::max(full * std::pow(T(1) - sS, T(p.tS)), tiny), rgate = full * T(p.RG) * std::pow(gG, T(p.tG)) + tiny;
    constexpr int NR = 2 + NC + NP;  // right-hand sides: supply, input, capacitor histories, junction currents
    T G[N][N] = {}, B[N][NR] = {};
    auto res = [&](int a, int b, T r) {
        const T g = T(1) / r;  // a pot's part carries its own end resistance; a capacitor's companion may be smaller
        if (a >= 0) G[a][a] += g;
        if (b >= 0) G[b][b] += g;
        if (a >= 0 && b >= 0) G[a][b] -= g, G[b][a] -= g;
    };
    res(VS, GND, rstab);
    B[VS][0] += T(p.vbat) / rstab;  // the supply through STAB
    res(NIN, GND, T(1e6));
    res(NIN, GND, T(p.rsrc));
    B[NIN][1] = T(p.k_in / p.rsrc);
    res(VS, NC1, T(10e3));
    res(NB1, NC1, T(220e3));
    res(NB2, NC3, T(47e3));
    res(NB3, NG, T(470));
    res(NG, GND, rgate);
    res(VS, NC3, full * cC + tiny);
    res(VS, NWD, full * d + tiny);
    res(NWD, NC3, full * (T(1) - d) + tiny);
    res(NE3, NV1, T(5100));
    res(NV1, NWV, full * (T(1) - v) + tiny);
    res(NWV, GND, full * v + tiny);
    // C5 (10 uF into 220k || 1M, corner 0.09 Hz) is a short for audio: its load sits on NWV, the output is NWV high-passed
    res(NWV, GND, T(1 / (1 / 220e3 + 1 / p.rload)));
    res(NOUT, GND, T(1));
    const int ca[5] = {NIN, NC1, NWD, NB3, NB3}, cb[5] = {NB1, NB2, VS, NE3, NC3};
    const double cv[5] = {10e-6, p.c1, p.c3, p.cbc3, p.cbe3};
    for (int k = 0; k < NC; ++k) {
        L.gc[k] = T(h > 0 ? 2 * cv[k] / h : 0);  // trapezoid companion
        if (h > 0) res(ca[k], cb[k], T(1) / L.gc[k]);
        B[ca[k]][2 + k] += 1;  // history current x enters a, leaves b
        B[cb[k]][2 + k] -= 1;
    }
    for (int q = 0; q < 3; ++q) {
        const T pol = T(p.q[q].pol);
        auto put = [&](int node, int col, T val) { if (node >= 0) B[node][2 + NC + col] += val; };
        put(QC[q], 2 * q, -pol);  // collector current leaves the node
        put(QB[q], 2 * q + 1, -pol);
        put(QE[q], 2 * q, pol);
        put(QE[q], 2 * q + 1, pol);
    }
    // G V = B: forward elimination, then back substitution; V[node][column]
    for (int c = 0; c < N; ++c) {
        const T inv = T(1) / G[c][c];
        for (int r = c + 1; r < N; ++r) {
            const T f = G[r][c] * inv;
            if (f == T(0)) continue;
            for (int j = c + 1; j < N; ++j) G[r][j] -= f * G[c][j];
            for (int j = 0; j < NR; ++j) B[r][j] -= f * B[c][j];
        }
    }
    for (int r = N - 1; r >= 0; --r) {
        const T inv = T(1) / G[r][r];
        for (int j = 0; j < NR; ++j) {
            T t = B[r][j];
            for (int k = r + 1; k < N; ++k) t -= G[r][k] * B[k][j];
            B[r][j] = t * inv;
        }
    }
    auto at = [&](int node, int j) { return node >= 0 ? B[node][j] : T(0); };
    for (int q = 0; q < 3; ++q) {
        const T pol = T(p.q[q].pol);
        for (int j = 0; j < NR; ++j) {
            const T vbe = pol * (at(QB[q], j) - at(QE[q], j)), vbc = pol * (at(QB[q], j) - at(QC[q], j));
            for (int e = 0; e < 2; ++e) {
                const int r = 2 * q + e;
                const T val = e == 0 ? vbe : vbc;
                if (j == 0) L.P0[r] = val;
                else if (j == 1) L.Pu[r] = val;
                else if (j < 2 + NC) L.Px[r][j - 2] = val;
                else L.K[r][j - 2 - NC] = val;
            }
        }
    }
    for (int r = 0; r < NO; ++r)
        for (int j = 0; j < NR; ++j) {
            const T val = r < NC ? at(ca[r], j) - at(cb[r], j) : at(NWV, j);
            if (j == 0) L.Q0[r] = val;
            else if (j == 1) L.Qu[r] = val;
            else if (j < 2 + NC) L.Qx[r][j - 2] = val;
            else L.Qi[r][j - 2 - NC] = val;
        }
}

inline double fexp(double x) { return std::exp(std::min(x, 80.0)); }
// Single precision: range reduction + degree-5 polynomial (rel. error ~2e-6), linear above 60, floor at exp(-30) (as in fuzzcore)
#ifdef FFL_EXP_TABLE
struct ExpTable {
    static constexpr float lo = -30.0f, per = 32.0f;
    static constexpr int n = 70 * 32 + 2;
    float t[n];
    ExpTable() { for (int i = 0; i < n; ++i) t[i] = float(std::exp(double(lo) + i / double(per))); }
};
inline const ExpTable g_exp;
inline float fexp(float x) {
    const float place = (std::fmin(std::fmax(x, -30.0f), 39.99f) - ExpTable::lo) * ExpTable::per;
    const int i = static_cast<int>(place);
    const float f = place - static_cast<float>(i);
    const float a = g_exp.t[i];
    return a + f * (g_exp.t[i + 1] - a);
}
#else
inline float fexp(float x) {
    const float xc = std::fmin(std::fmax(x, -30.0f), 40.0f);
    const std::int32_t k = static_cast<std::int32_t>(xc * 1.44269504f + 64.5f) - 64;
    const float kf = static_cast<float>(k);
    const float r = (xc - kf * 0.693359375f) + kf * 2.12194440e-4f;
    float p = 1.0f / 120.0f;
    p = p * r + 1.0f / 24.0f;
    p = p * r + 1.0f / 6.0f;
    p = p * r + 0.5f;
    p = p * r + 1.0f;
    p = p * r + 1.0f;
    const std::int32_t bits = (k + 127) << 23;
    float scale;
    std::memcpy(&scale, &bits, sizeof(scale));
    return p * scale;
}
#endif

// Device currents (NPN convention: ic, ib) and their derivatives for junction voltages w
template <typename R>
struct Dev {
    R is, isbf, isbr, ise, ivt, ivte, ivaf, vcrit;
    bool nobc = false;
    void set(const Bjt& b, double vt, double vcmax) {
        is = R(b.Is), isbf = R(b.Is / b.BF), isbr = R(b.Is / b.BR), ise = R(b.Ise), ivt = R(1 / vt), ivte = R(1 / (b.Ne * vt)),
        ivaf = R(1 / b.VAF), vcrit = R(std::min(vt * std::log(vt / (std::sqrt(2.0) * b.Is)), vcmax));
    }
    void eval(R vbe, R vbc, R& ic, R& ib, R d[4]) const {
        const R ef = fexp(R(vbe * ivt)), er = nobc ? R(0) : fexp(R(vbc * ivt)), ee = fexp(R(vbe * ivte));
        const R early = R(1) - vbc * ivaf, dearly = -ivaf;  // |vbc| stays far below VAF
        const R icc = is * (ef - er) * early;
        const R ibc = isbr * (er - 1);
        ic = icc - ibc;
        ib = isbf * (ef - 1) + ise * (ee - 1) + ibc;
        d[0] = is * ivt * ef * early;                                    // dic/dvbe
        d[1] = -is * ivt * er * early + is * (ef - er) * dearly - isbr * ivt * er;  // dic/dvbc
        d[2] = isbf * ivt * ef + ise * ivte * ee;                         // dib/dvbe
        d[3] = isbr * ivt * er;                                           // dib/dvbc
    }
};

template <typename R>
inline R pnjlim(R vnew, R vold, R vt, R vcrit) {
    if (vnew > vcrit && std::fabs(vnew - vold) > 2 * vt) {
        if (vold > 0) {
            const R arg = 1 + (vnew - vold) / vt;
            vnew = arg > 0 ? vold + vt * std::log(arg) : vcrit;
        } else
            vnew = vt * std::log(vnew / vt);
    }
    return vnew;
}

struct Stats {
    long steps = 0, its = 0, maxit = 0, fails = 0, fails2 = 0, fails3 = 0, builds = 0, calls = 0, finishes = 0;
    long hist[32] = {};
};

template <typename R>
struct LinR {
    R P0[NP], Pu[NP], Px[NP][NC], K[NP][NP], Q0[NO], Qu[NO], Qx[NO][NC], Qi[NO][NP], gc[NC];
    template <typename U>
    void from(const LinT<U>& L) {
        for (int r = 0; r < NP; ++r) {
            P0[r] = R(L.P0[r]), Pu[r] = R(L.Pu[r]);
            for (int k = 0; k < NC; ++k) Px[r][k] = R(L.Px[r][k]);
            for (int k = 0; k < NP; ++k) K[r][k] = R(L.K[r][k]);
        }
        for (int r = 0; r < NO; ++r) {
            Q0[r] = R(L.Q0[r]), Qu[r] = R(L.Qu[r]);
            for (int k = 0; k < NC; ++k) Qx[r][k] = R(L.Qx[r][k]);
            for (int k = 0; k < NP; ++k) Qi[r][k] = R(L.Qi[r][k]);
        }
        for (int k = 0; k < NC; ++k) gc[k] = R(L.gc[k]);
    }
};

// The light engine. State: capacitor voltages and currents (the same for the trapezoid and backward Euler), junction voltages.
// A step is a trapezoid step; when its Newton does not converge within max_it, the step is redone as backward-Euler substeps
// (SUB1 of them, each split again into SUB2 if needed), which damp the fast regenerative edges of the circuit.
template <typename R>
class Core {
public:
#ifndef FFL_SUB1
#define FFL_SUB1 4
#endif
#ifndef FFL_SUB2
#define FFL_SUB2 4
#endif
    static constexpr int SUB1 = FFL_SUB1, SUB2 = FFL_SUB2;
    Params prm;
    Stats st;
    int max_it = 10, sub_it = 4;  // 10: in self-oscillation the trapezoid step converges in 4-8 iterations; refusing at 6 cost 3-6% of steps as substeps
    int fallback_budget = 1 << 30;  // refused steps still redone as substeps (the caller refills it each block); then the last iterate stands
    double tol = 3e-3, predict = 0.02;
    double tol_newton = 1e-2;  // accepted change after a full Newton iteration: what is left is about change^2 / 2 vt (2 mV)
    double vcrit_max = 0;  // the limiter acts on any forward step: at 0.1 V an overshoot walked back by one vt per iteration
    int chord_max = 99;  // the first iteration reuses the last factorization only if the last step took at most this many
    bool trace = false;
    bool chord = true;
    bool half_first = false;
    bool no_sub2 = false;  // a substep that does not converge is accepted instead of split in SUB2 (bounds the worst step)
    int nobc = 0;  // experiment: bit q removes the base-collector junction of transistor q
    R* probe = nullptr;  // debug: the diagonal of K D (how much each junction's own nonlinearity acts on it)

    void set(const double kn[5], double h) {
#ifdef FFL_BUILD_FLOAT
        LinT<float> L;
#else
        Lin L;
#endif
        for (int q = 0; q < 3; ++q) dev_[q].set(prm.q[q], prm.vt, vcrit_max), dev_[q].nobc = (nobc >> q) & 1;
        vt_ = R(prm.vt), tol_ = R(tol), toln_ = R(tol_newton), pred_ = R(predict);
        Lin Ld;  // the rest point once, in double (not per knob move)
        build(prm, kn, 0, Ld);  // DC: capacitors open
        LinR<R> dc;
        dc.from(Ld);
        const double w[NP] = {0.6, -4, 0.15, -0.1, 0.15, -4};
        for (int i = 0; i < NP; ++i) w_[i] = R(w[i]);
        R x[NC] = {};
        solve(dc, 0, x, 400);
        for (int k = 0; k < NC; ++k) {
            R v = dc.Q0[k];
            for (int j = 0; j < NP; ++j) v += dc.Qi[k][j] * i_[j];
            vc_[k] = v, ic_[k] = 0;
        }
        build(slowed(kn, 1), kn, h, L), tr_.from(L);                 // trapezoid, step h: gc = 2C/h
        build(slowed(kn, 1.5), kn, 2 * h / SUB1, L), be1_.from(L);     // backward Euler, h/SUB1: gc = C/(h/SUB1)
        build(slowed(kn, 1.5), kn, 2 * h / (SUB1 * SUB2), L), be2_.from(L);
        u_ = 0;
        lu_ok_ = false;
        std::memcpy(wp_, w_, sizeof w_);
    }

    // The parts with a larger base-collector capacitance on the last transistor: from drive 9 it switches too fast for a step at 48 kHz
    // (spikes up to 20 V). Twice from drive 8.5 to 9, `more` times that in the substeps; lower drives need none and would lose pitch
    Params slowed(const double kn[5], double more) const {
        Params p = prm;
        const double much = std::fmin(std::fmax((kn[3] - 8.5) / 0.5, 0.0), 1.0);
        p.cbc3 *= (1 + much) * (1 + (more - 1) * much);
        return p;
    }

    // New knobs without touching the state (capacitors, junctions): only the matrices of the steps change
    void retune(const double kn[5], double h) { retuneStep(kn, h), retuneFallback(kn, h); }
    void retuneStep(const double kn[5], double h) {
        LinT<float> L;
        build(slowed(kn, 1), kn, h, L), tr_.from(L);
        lu_ok_ = false;
    }
    void retuneFallback(const double kn[5], double h) {
        LinT<float> L;
        build(slowed(kn, 1.5), kn, 2 * h / SUB1, L), be1_.from(L);
        build(slowed(kn, 1.5), kn, 2 * h / (SUB1 * SUB2), L), be2_.from(L);
    }

    FFL_HOT R step(R u) {
        ++st.calls;
        const R u0 = u_;
        u_ = u;
        R wk[NP];
        std::memcpy(wk, w_, sizeof w_);
        R x[NC];
        for (int k = 0; k < NC; ++k) x[k] = tr_.gc[k] * vc_[k] + ic_[k];
        for (int k = 0; k < NP; ++k) {  // start from the last solution plus its last change, within pred_
            const R d = std::fmin(std::fmax(w_[k] - wp_[k], -pred_), pred_);
            wp_[k] = w_[k];
            w_[k] += d;
        }
        FFL_PROF(7);
        if (solve(tr_, u, x, max_it)) { const R o = finish(tr_, u, x); FFL_PROF(5); return o; }
        return refused(u0, u, wk);
    }
    const R* w() const { return w_; }

    // The whole solver state, to replay a limit cycle and come back to the exact point of it
    struct State {
        R vc[NC], ic[NC], w[NP], wp[NP], i[NP], u;
    };
    void save(State& s) const {
        std::memcpy(s.vc, vc_, sizeof vc_), std::memcpy(s.ic, ic_, sizeof ic_), std::memcpy(s.w, w_, sizeof w_);
        std::memcpy(s.wp, wp_, sizeof wp_), std::memcpy(s.i, i_, sizeof i_), s.u = u_;
    }
    void load(const State& s) {
        std::memcpy(vc_, s.vc, sizeof vc_), std::memcpy(ic_, s.ic, sizeof ic_), std::memcpy(w_, s.w, sizeof w_);
        std::memcpy(wp_, s.wp, sizeof wp_), std::memcpy(i_, s.i, sizeof i_), u_ = s.u;
        lu_ok_ = false;
    }
    // Largest gaps between the state now and s: junction voltages and capacitor voltages (volts)
    void gaps(const State& s, R& gw, R& gc) const {
        gw = 0, gc = 0;
        for (int k = 0; k < NP; ++k) gw = std::fmax(gw, std::fabs(w_[k] - s.w[k]));
        for (int k = 0; k < NC; ++k) gc = std::fmax(gc, std::fabs(vc_[k] - s.vc[k]));
    }
    R distance(const State& s) const {
        R d = 0;
        for (int k = 0; k < NP; ++k) d = std::fmax(d, std::fabs(w_[k] - s.w[k]));
        for (int k = 0; k < NC; ++k) d = std::fmax(d, std::fabs(vc_[k] - s.vc[k]));
        return d;
    }

private:
    LinR<R> tr_, be1_, be2_;
    R lu_[NP][NP], inv_[NP];
    bool lu_ok_ = false;
    int last_it_ = 0;
    R vc_[NC], ic_[NC], w_[NP], wp_[NP] = {}, i_[NP], vt_, tol_, toln_, pred_, u_ = 0;
    Dev<R> dev_[3];

    void save(R* w, R* v, R* i) const { std::memcpy(w, w_, sizeof w_), std::memcpy(v, vc_, sizeof vc_), std::memcpy(i, ic_, sizeof ic_); }
    void restore(const R* w, const R* v, const R* i) { std::memcpy(w_, w, sizeof w_), std::memcpy(vc_, v, sizeof vc_), std::memcpy(ic_, i, sizeof ic_); }

    // The trapezoid step did not converge: redo it as backward-Euler substeps (rare, out of the hot path)
    FFL_NOINLINE FFL_SECTION R refused(R u0, R u, const R* wk) {
        if (fallback_budget <= 0) {  // over the block's share: keep the last (limited) iterate rather than run late
            ++st.fails3;
            R x[NC];
            for (int k = 0; k < NC; ++k) x[k] = tr_.gc[k] * vc_[k] + ic_[k];
            return finish(tr_, u, x);
        }
        --fallback_budget;
        std::memcpy(w_, wk, sizeof w_);
        std::memcpy(wp_, wk, sizeof wp_);
        ++st.fails;
        R out = 0, x[NC], w2[NP], v2[NC], i2[NC];
        if (half_first) {
            // Two trapezoid half steps first: the matrices of be1_ (gc = 4C/h) are those of a trapezoid at h/2
            save(w2, v2, i2);
            bool ok = true;
            for (int j = 1; j <= 2 && ok; ++j) {
                const R uj = u0 + (u - u0) * R(j) / R(2);
                for (int k = 0; k < NC; ++k) x[k] = be1_.gc[k] * vc_[k] + ic_[k];
                ok = solve(be1_, uj, x, sub_it);
                if (ok) out = finish(be1_, uj, x), ++st.finishes;
            }
            if (ok) return out;
            restore(w2, v2, i2);
        }
        for (int j = 1; j <= SUB1; ++j) {
            const R uj = u0 + (u - u0) * R(j) / R(SUB1);
            for (int k = 0; k < NC; ++k) x[k] = be1_.gc[k] * vc_[k];
            save(w2, v2, i2);
            if (solve(be1_, uj, x, sub_it)) {
                out = finish(be1_, uj, x), ++st.finishes;
                continue;
            }
            if (no_sub2) {  // no smaller substep: accept the iterate, within what the supply allows
                out = finish(be1_, uj, x), ++st.finishes, ++st.fails2;
                out = bound(out, w2, v2);
                continue;
            }
            restore(w2, v2, i2);
            ++st.fails2;
            const R ua = u0 + (u - u0) * R(j - 1) / R(SUB1);
            for (int m = 1; m <= SUB2; ++m) {
                const R um = ua + (uj - ua) * R(m) / R(SUB2);
                for (int k = 0; k < NC; ++k) x[k] = be2_.gc[k] * vc_[k];
                if (!solve(be2_, um, x, sub_it)) ++st.fails3;  // accepted as it is
                out = finish(be2_, um, x), ++st.finishes;
            }
        }
        return out;
    }

    // An iterate that did not converge can hold currents that no circuit gives, and the next steps would start from them (the output went to
    // 1e13 V at a knob corner): a capacitor beyond the supply keeps its last voltage, junctions far out go back, the output is clipped
    static constexpr R kRail = 10;
    FFL_NOINLINE FFL_SECTION R bound(R out, const R* w, const R* v) {
        for (int k = 0; k < NC; ++k)
            if (!(std::fabs(vc_[k]) < kRail)) vc_[k] = v[k], ic_[k] = 0, ++st.fails3;
        bool wild = false;
        for (int k = 0; k < NP; ++k) wild |= !(std::fabs(w_[k]) < 2 * kRail);
        if (wild) std::memcpy(w_, w, sizeof w_);
        return std::fmin(std::fmax(out, -kRail), kRail);
    }

    // Capacitor voltages and currents, and the output, from the solved junction currents i_
    FFL_HOT R finish(const LinR<R>& L, R u, const R* x) {
        R v[NO];
        FFL_UNROLL
        for (int r = 0; r < NO; ++r) v[r] = L.Q0[r] + L.Qu[r] * u;
        FFL_UNROLL
        for (int k = 0; k < NC; ++k) {
            const R xk = x[k];
            FFL_UNROLL
            for (int r = 0; r < NO; ++r) v[r] += L.Qx[r][k] * xk;
        }
        FFL_UNROLL
        for (int k = 0; k < NP; ++k) {
            const R ik = i_[k];
            FFL_UNROLL
            for (int r = 0; r < NO; ++r) v[r] += L.Qi[r][k] * ik;
        }
        FFL_UNROLL
        for (int r = 0; r < NC; ++r) vc_[r] = v[r], ic_[r] = L.gc[r] * v[r] - x[r];
        return v[NC];
    }
    // Newton on the junction voltages: F(w) = P0 + Pu u + Px x + K i(w) - w = 0. On success i_ holds the currents at the
    // solution, from the last evaluation corrected to first order by the last change of w.
    FFL_HOT bool solve(const LinR<R>& L, R u, const R* x, int maxit) {
        // Every sum below runs over its terms in the same order as one row at a time, but the rows go side by side: the P4's
        // multiply-add takes 3 cycles to give its result, and one row alone would wait on each of its own
        R p[NP];
        FFL_UNROLL
        for (int r = 0; r < NP; ++r) p[r] = L.P0[r] + L.Pu[r] * u;
        FFL_UNROLL
        for (int k = 0; k < NC; ++k) {
            const R xk = x[k];
            FFL_UNROLL
            for (int r = 0; r < NP; ++r) p[r] += L.Px[r][k] * xk;
        }
        FFL_PROF(0);
        const bool tr = &L == &tr_;
        if (!tr) lu_ok_ = false;
        FFL_UNROLL
        for (int it = 1; it <= maxit; ++it) {
            R d[12], b[NP];
            FFL_UNROLL
            for (int q = 0; q < 3; ++q) dev_[q].eval(w_[2 * q], w_[2 * q + 1], i_[2 * q], i_[2 * q + 1], d + 4 * q);
            FFL_PROF(1);
            FFL_UNROLL
            for (int r = 0; r < NP; ++r) b[r] = p[r] - w_[r];
            FFL_UNROLL
            for (int k = 0; k < NP; ++k) {
                const R ik = i_[k];
                FFL_UNROLL
                for (int r = 0; r < NP; ++r) b[r] += L.K[r][k] * ik;
            }
            FFL_UNROLL
            for (int r = 0; r < NP; ++r) b[r] = -b[r];
            // Chord step: the first iteration of a trapezoid step reuses the last factorization (the junctions change little
            // in 10 us); the next ones, and any step after a refusal, factor the Jacobian at the current point
            const bool reuse = chord && tr && it == 1 && lu_ok_ && last_it_ <= chord_max;
            if (!reuse) {
                ++st.builds;
                R J[NP][NP];
                FFL_UNROLL
                for (int r = 0; r < NP; ++r) {
                    FFL_UNROLL
                    for (int q = 0; q < 3; ++q) {
                        const R a = L.K[r][2 * q], c = L.K[r][2 * q + 1];
                        J[r][2 * q] = a * d[4 * q] + c * d[4 * q + 2];
                        J[r][2 * q + 1] = a * d[4 * q + 1] + c * d[4 * q + 3];
                    }
                    J[r][r] -= 1;
                }
                FFL_UNROLL
                for (int c = 0; c < NP; ++c) {  // no pivoting: the diagonal holds the -1 of each junction
                    const R inv = 1 / J[c][c];
                    inv_[c] = inv;
                    FFL_UNROLL
                    for (int j = c + 1; j < NP; ++j) lu_[c][j] = J[c][j] *= inv;
                    FFL_UNROLL
                    for (int r = c + 1; r < NP; ++r) {
                        const R f = J[r][c];
                        lu_[r][c] = f;
                        FFL_UNROLL
                        for (int j = c + 1; j < NP; ++j) J[r][j] -= f * J[c][j];
                    }
                }
                lu_ok_ = tr;
            }
            FFL_PROF(2);
            FFL_UNROLL
            for (int c = 0; c < NP; ++c) {
                b[c] *= inv_[c];
                FFL_UNROLL
                for (int r = c + 1; r < NP; ++r) b[r] -= lu_[r][c] * b[c];
            }
            R dw[NP];
            FFL_UNROLL
            for (int r = NP - 1; r >= 0; --r) {
                R t = b[r];
                FFL_UNROLL
                for (int j = r + 1; j < NP; ++j) t -= lu_[r][j] * dw[j];
                dw[r] = t;
            }
            FFL_PROF(3);
            R big = 0;
            FFL_UNROLL
            for (int k = 0; k < NP; ++k) {
                const R old = w_[k];
                w_[k] = pnjlim(old + dw[k], old, vt_, dev_[k / 2].vcrit);
                dw[k] = w_[k] - old;
                big = std::fmax(big, std::fabs(dw[k]));
            }
            FFL_PROF(4);
            if (trace) { printf("  it %d big %.3g w:", it, double(big)); for (int k = 0; k < NP; ++k) printf(" %.4f", double(w_[k])); printf("\n"); }
            if (probe) for (int r = 0; r < NP; ++r) { const int q = r / 2; const R dd = (r % 2) ? L.K[r][r - 1] * d[4 * q + 1] + L.K[r][r] * d[4 * q + 3] : L.K[r][r] * d[4 * q] + L.K[r][r + 1] * d[4 * q + 2]; probe[r] = dd; }
            if (big < (reuse ? tol_ : toln_)) {
                last_it_ = it;
                FFL_UNROLL
                for (int q = 0; q < 3; ++q) {
                    i_[2 * q] += d[4 * q] * dw[2 * q] + d[4 * q + 1] * dw[2 * q + 1];
                    i_[2 * q + 1] += d[4 * q + 2] * dw[2 * q] + d[4 * q + 3] * dw[2 * q + 1];
                }
                if (maxit < 100) ++st.steps, st.its += it, st.maxit = std::max(st.maxit, long(it)), ++st.hist[std::min(it, 31)];
                return true;
            }
        }
        if (maxit < 100) ++st.steps, st.its += maxit, ++st.hist[31];
        return false;
    }
};

}  // namespace ffl
