// Transient solver: the linear network is reduced to the 6 transistor junction ports, so Newton only iterates on 6 unknowns.
// The per-sample path is generic on the scalar type R (float or double); the setup (matrix inversion, DC point) always runs in double.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

#include "fuzz_model.hpp"

// Full unrolling of the small fixed-size loops of the solver (GCC keeps them as loops otherwise; clang unrolls on its own)
#if defined(__GNUC__) && !defined(__clang__)
#define FUZZ_UNROLL _Pragma("GCC unroll 8")
#else
#define FUZZ_UNROLL
#endif

// Profiling hook: a benchmark can define FUZZ_PROF(k) to charge the time since the previous hook to section k of a step
// (0 set-up, 1 device evaluation, 2 Newton matrix, 3 rounding-floor test, 4 solve, 5 update, 6 state update, 7 outside the circuit)
#ifndef FUZZ_PROF
#define FUZZ_PROF(k)
#endif

namespace fuzz {

#ifdef FUZZ_STATS
inline long g_newton_calls = 0, g_newton_its = 0, g_lin_builds = 0, g_be_steps = 0, g_swaps = 0, g_floor_exits = 0, g_pot_updates = 0, g_solves = 0;
#endif

// Branchless exp (range reduction + degree-9 polynomial, rel. error ~1e-11), linear continuation above 60, floor at exp(-60)
FUZZ_HOT double fast_exp(double x) {
    const double xc = std::fmin(std::fmax(x, -60.0), 60.0);
    const double kf = std::floor(xc * 1.4426950408889634 + 0.5);
    const double r = (xc - kf * 6.93147180369123816490e-01) - kf * 1.90821492927058770002e-10;
    double p = 1.0 / 362880.0;
    p = p * r + 1.0 / 40320.0;
    p = p * r + 1.0 / 5040.0;
    p = p * r + 1.0 / 720.0;
    p = p * r + 1.0 / 120.0;
    p = p * r + 1.0 / 24.0;
    p = p * r + 1.0 / 6.0;
    p = p * r + 0.5;
    p = p * r + 1.0;
    p = p * r + 1.0;
    const std::int64_t bits = (static_cast<std::int64_t>(kf) + 1023) << 52;
    double scale;
    std::memcpy(&scale, &bits, sizeof(scale));
    return p * scale * (1.0 + std::fmax(x - 60.0, 0.0));
}

// Single-precision version (degree-7 polynomial, rel. error ~1e-7), linear continuation above 60, floor at exp(-30) to stay clear of denormals
FUZZ_HOT float fast_exp(float x) {
    const float xc = std::fmin(std::fmax(x, -30.0f), 60.0f);
    const std::int32_t k = static_cast<std::int32_t>(xc * 1.44269504f + 64.5f) - 64; // nearest integer (the offset makes the truncation a floor)
    const float kf = static_cast<float>(k);
    const float r = (xc - kf * 0.693359375f) + kf * 2.12194440e-4f;
    float p = 1.0f / 5040.0f;
    p = p * r + 1.0f / 720.0f;
    p = p * r + 1.0f / 120.0f;
    p = p * r + 1.0f / 24.0f;
    p = p * r + 1.0f / 6.0f;
    p = p * r + 0.5f;
    p = p * r + 1.0f;
    p = p * r + 1.0f;
    const std::int32_t bits = (k + 127) << 23;
    float scale;
    std::memcpy(&scale, &bits, sizeof(scale));
    return p * scale * (1.0f + std::fmax(x - 60.0f, 0.0f));
}

// SPICE junction voltage limiting
template <typename R>
inline R pnjlim(R vnew, R vold, R vt, R vcrit, bool& limited) {
    if (vnew > vcrit && std::fabs(vnew - vold) > R(2) * vt) {
        limited = true;
        if (vold > R(0)) {
            const R arg = R(1) + (vnew - vold) / vt;
            return arg > R(0) ? vold + vt * std::log(arg) : vcrit;
        }
        return vt * std::log(vnew / vt);
    }
    return vnew;
}

// LU solve of the 6x6 Newton system [A | b] (b in the last column): reciprocal pivots, rows swapped only when the diagonal is weak
template <typename R>
FUZZ_HOT bool solve6(R A[NP][NP + 1], R x[NP]) {
    R rp[NP];
    FUZZ_UNROLL
    for (int k = 0; k < NP; ++k) {
        R mx = R(0);
        FUZZ_UNROLL
        for (int i = k + 1; i < NP; ++i) mx = std::fmax(mx, std::fabs(A[i][k]));
        if (std::fabs(A[k][k]) < R(0.01) * mx) {
            // threshold pivoting: multipliers stay below 100 and swaps are rare (an active transistor makes the diagonal weak, not singular)
            int p = k + 1;
            for (int i = k + 2; i < NP; ++i)
                if (std::fabs(A[i][k]) > std::fabs(A[p][k])) p = i;
            for (int j = k; j <= NP; ++j) std::swap(A[k][j], A[p][j]);
#ifdef FUZZ_STATS
            ++g_swaps;
#endif
        }
        if (std::fabs(A[k][k]) < std::numeric_limits<R>::min()) return false;
        const R r = R(1) / A[k][k];
        rp[k] = r;
        FUZZ_UNROLL
        for (int i = k + 1; i < NP; ++i) {
            const R f = A[i][k] * r;
            FUZZ_UNROLL
            for (int j = k + 1; j <= NP; ++j) A[i][j] -= f * A[k][j];
        }
    }
    FUZZ_UNROLL
    for (int i = NP - 1; i >= 0; --i) {
        R s = A[i][NP];
        FUZZ_UNROLL
        for (int j = i + 1; j < NP; ++j) s -= A[i][j] * x[j];
        x[i] = s * rp[i];
    }
    return true;
}

// Matrix inverse by Gauss-Jordan with partial pivoting (setup only, double precision)
inline bool invert(const double A0[N][N], double inv[N][N]) {
    double A[N][2 * N];
    for (int i = 0; i < N; ++i) {
        for (int j = 0; j < N; ++j) {
            A[i][j] = A0[i][j];
            A[i][N + j] = (i == j) ? 1.0 : 0.0;
        }
    }
    for (int k = 0; k < N; ++k) {
        int p = k;
        double mx = std::fabs(A[k][k]);
        for (int i = k + 1; i < N; ++i)
            if (std::fabs(A[i][k]) > mx) { mx = std::fabs(A[i][k]); p = i; }
        if (mx < 1e-300) return false;
        if (p != k)
            for (int j = 0; j < 2 * N; ++j) std::swap(A[k][j], A[p][j]);
        const double piv = 1.0 / A[k][k];
        for (int j = 0; j < 2 * N; ++j) A[k][j] *= piv;
        for (int i = 0; i < N; ++i) {
            if (i == k) continue;
            const double f = A[i][k];
            if (f != 0.0)
                for (int j = 0; j < 2 * N; ++j) A[i][j] -= f * A[k][j];
        }
    }
    for (int i = 0; i < N; ++i)
        for (int j = 0; j < N; ++j) inv[i][j] = A[i][N + j];
    return true;
}

constexpr int NW = 2 + NCAP; // inputs of the linear network: constant term (sources), input current, capacitor companion currents
constexpr int NI = NW + NP;  // all inputs of a time step: the network inputs w, then the device currents J
constexpr int NMODEL = 6;    // linear models of a circuit: trapezoid at h, then backward Euler at h/4, h/8 .. h/64
// Newton stops when the error it predicts on each junction voltage is below FUZZ_TOL * (1e-9 + rel |u|) volts, where rel is 1e-7,
// or FUZZ_TOL_ULP units of rounding of the scalar type if that is more (single precision): the rounding-floor test accepts as much
#ifndef FUZZ_TOL
#define FUZZ_TOL 1
#endif
#ifndef FUZZ_TOL_ULP
#define FUZZ_TOL_ULP 4
#endif
// Largest extrapolation of a junction voltage for the Newton starting point, in volts (0 = start from the last solution)
#ifndef FUZZ_PREDICT_MAX
#define FUZZ_PREDICT_MAX 0.005
#endif
// Newton iteration caps: a step that has not converged by then almost never does (it cycles), so it is retried with smaller substeps right away.
// Substeps start at h/4: h/2 practically never succeeds where the trapezoid step failed.
#ifndef FUZZ_TRAP_MAX_IT
#define FUZZ_TRAP_MAX_IT 16
#endif
#ifndef FUZZ_BE_MAX_IT
#define FUZZ_BE_MAX_IT 20
#endif

// Independent directions of the pot updates, as combinations of node injections. COMP and the two DRIVE halves form a loop
// (VS - NC3 - NWD), so they only span two directions: their sum towards NC3 and the DRIVE supply side itself. Keeping the
// three branches separate would make the update nearly singular when COMP and DRIVE short NC3 to both ends of C3.
constexpr int NUP = 6;
struct UpDir {
    int n[3];
    double w[3];
};
constexpr UpDir UP[NUP] = {
    {{VP, VS, GND}, {1.0, -1.0, 0.0}},   // STAB
    {{NG, GND, GND}, {1.0, 0.0, 0.0}},   // GATE
    {{VS, NWD, NC3}, {1.0, 1.0, -2.0}},  // COMP + DRIVE collector side
    {{VS, NWD, GND}, {1.0, -1.0, 0.0}},  // DRIVE supply side
    {{NV1, NWV, GND}, {1.0, -1.0, 0.0}}, // VOLUME top
    {{NWV, GND, GND}, {1.0, 0.0, 0.0}},  // VOLUME bottom
};

// Linear part for one step size, reduced to what a time step needs (no full node solve).
// Every table has NI columns and an output is table[.][0..NW) * w - table[.][NW..NI) * J.
// Capacitor voltages are deviations from reference voltages, whose contribution is folded into column 0.
// Capacitors are advanced from their current (v += i / geq), not from their new voltage: the slow modes of the
// circuit (seconds) move by ~1e-6 of the voltage per step, which a voltage table cannot resolve in single precision.
// The tables are computed once for a baseline network (every pot branch at POT_BASE) and corrected for the actual pots by a rank-NUP update.
template <typename R>
struct LinT {
    bool base_ok = false;  // baseline tables computed for the current step size
    bool valid = false;    // current tables match the current pots
    unsigned node_ok = 0;  // node rows already corrected for the current pots (bit mask)
    R geq[NCAP], rgeq[NCAP];
    R kq;                  // charge to current factor of the integration rule: 2/h (trapezoid) or 1/h (backward Euler)
    R U[NP][NI], C[NCAP][NI], Nd[N][NI];         // current: junction voltages, capacitor currents, node voltages
    R U0[NP][NI], C0[NCAP][NI], Nd0[N][NI];      // baseline
    R Pu[NP][NUP], Pc[NCAP][NUP], Pn[N][NUP];    // baseline outputs per unit current pushed along a pot update direction
    R Pin[NUP][NI];                              // baseline voltages along the pot update directions per unit input
    R S[NUP][NUP];                               // baseline impedance matrix seen along the pot update directions
    R T[NUP][NI];                                // correction currents per unit input, for the current pots
};

// Baseline tables of one step size for network st (always computed in double); vref = capacitor reference voltages (null = zero), dc = capacitors open
template <typename R>
inline void build_base(LinT<R>& L, const Static& st, double h, bool be, bool dc, const double* vref) {
    double A[N][N], Ainv[N][N], geq[NCAP];
    double tab[N][NI + NUP]; // node voltages per unit input, device current and pot update current
    std::memcpy(A, st.G, sizeof(A));
    for (int k = 0; k < NCAP; ++k) {
        geq[k] = dc ? 0.0 : (be ? 1.0 : 2.0) * st.caps[k].c / h;
        const int a = st.caps[k].a, b = st.caps[k].b;
        const double g = geq[k];
        if (a >= 0) A[a][a] += g;
        if (b >= 0) A[b][b] += g;
        if (a >= 0 && b >= 0) { A[a][b] -= g; A[b][a] -= g; }
        L.geq[k] = R(g);
        L.rgeq[k] = R(dc ? 0.0 : 1.0 / g);
    }
    L.kq = R(dc ? 0.0 : (be ? 1.0 : 2.0) / h);
#ifdef FUZZ_STATS
    ++g_lin_builds;
#endif
    invert(A, Ainv);
    auto col = [&](int i, int a, int b) { return (a >= 0 ? Ainv[i][a] : 0.0) - (b >= 0 ? Ainv[i][b] : 0.0); };
    for (int i = 0; i < N; ++i) {
        // network inputs: constant term, input current at NIN, one companion current per capacitor (from b to a)
        double s = 0.0;
        for (int j = 0; j < N; ++j) s += Ainv[i][j] * st.src[j];
        tab[i][1] = Ainv[i][NIN];
        for (int k = 0; k < NCAP; ++k) {
            tab[i][2 + k] = col(i, st.caps[k].a, st.caps[k].b);
            if (vref) s += tab[i][2 + k] * geq[k] * vref[k]; // companion current of the reference voltage
        }
        tab[i][0] = s;
        // device currents: (Ec - Ee) for the collector current, (Eb - Ee) for the base current
        for (int q = 0; q < NQ; ++q) {
            tab[i][NW + 2 * q] = col(i, QN[q][0], QN[q][2]);
            tab[i][NW + 2 * q + 1] = col(i, QN[q][1], QN[q][2]);
        }
        for (int k = 0; k < NUP; ++k) {
            double t = 0.0;
            for (int m = 0; m < 3; ++m)
                if (UP[k].n[m] >= 0) t += UP[k].w[m] * Ainv[i][UP[k].n[m]];
            tab[i][NI + k] = t;
        }
    }
    // outputs are differences of node rows, taken in double before the conversion
    auto diff = [&](int a, int b, int j) { return (a >= 0 ? tab[a][j] : 0.0) - (b >= 0 ? tab[b][j] : 0.0); };
    for (int j = 0; j < NI + NUP; ++j) {
        const bool in = j < NI;
        const int jp = j - NI;
        for (int q = 0; q < NQ; ++q) {
            // junction ports: vbe = vb - ve, vbc = vb - vc
            const double ube = diff(QN[q][1], QN[q][2], j), ubc = diff(QN[q][1], QN[q][0], j);
            if (in) { L.U0[2 * q][j] = R(ube); L.U0[2 * q + 1][j] = R(ubc); }
            else { L.Pu[2 * q][jp] = R(ube); L.Pu[2 * q + 1][jp] = R(ubc); }
        }
        for (int k = 0; k < NCAP; ++k) {
            // capacitor currents: geq * (new voltage deviation) - own companion current, taken in double
            const double vc = diff(st.caps[k].a, st.caps[k].b, j) - (j == 0 && vref ? vref[k] : 0.0);
            const double ic = geq[k] * vc - (j == 2 + k ? 1.0 : 0.0);
            if (in) L.C0[k][j] = R(ic);
            else L.Pc[k][jp] = R(ic);
        }
        for (int i = 0; i < N; ++i) {
            if (in) L.Nd0[i][j] = R(tab[i][j]);
            else L.Pn[i][jp] = R(tab[i][j]);
        }
        for (int k = 0; k < NUP; ++k) {
            double vp = 0.0;
            for (int m = 0; m < 3; ++m)
                if (UP[k].n[m] >= 0) vp += UP[k].w[m] * tab[UP[k].n[m]][j];
            if (in) L.Pin[k][j] = R(vp);
            else L.S[k][jp] = R(vp);
        }
    }
    L.base_ok = true;
    L.valid = false;
}

// Use the baseline tables as they are (the network given to build_base already had the actual pots)
template <typename R>
inline void use_base(LinT<R>& L) {
    std::memcpy(L.U, L.U0, sizeof(L.U));
    std::memcpy(L.C, L.C0, sizeof(L.C));
    std::memcpy(L.Nd, L.Nd0, sizeof(L.Nd));
    L.node_ok = ~0u;
    L.valid = true;
}

// Correct the baseline tables for the actual pots; rho[k] is the resistance put in parallel with baseline pot branch k.
// Woodbury update with K = S + Rup, symmetric positive definite, solved by Cholesky. No 17x17 inversion, no double.
template <typename R>
inline bool update_pots(LinT<R>& L, const R rho[NPOT]) {
    // Rup: resistance matrix of the pots along the update directions (diagonal, except the COMP/DRIVE loop)
    R Rup[NUP][NUP] = {};
    Rup[0][0] = rho[0];
    Rup[1][1] = rho[1];
    Rup[4][4] = rho[5];
    Rup[5][5] = rho[6];
    const R rc = rho[2], rs = rho[3], rk = rho[4]; // COMP, DRIVE supply side, DRIVE collector side
    const R inv = R(1) / (rc + rs + rk);
    Rup[2][2] = (rs * rk + rc * rs + R(4) * rc * rk) * inv;
    Rup[3][3] = rs * (rc + rk) * inv;
    Rup[2][3] = Rup[3][2] = rs * (rc - rk) * inv;
    R K[NUP][NUP], dinv[NUP];
    for (int i = 0; i < NUP; ++i) {
        for (int j = 0; j <= i; ++j) {
            R s = L.S[i][j] + Rup[i][j];
            for (int k = 0; k < j; ++k) s -= K[i][k] * K[j][k];
            if (i == j) {
                if (!(s > R(0))) return false;
                K[i][i] = std::sqrt(s);
                dinv[i] = R(1) / K[i][i];
            } else {
                K[i][j] = s * dinv[j];
            }
        }
    }
    for (int c = 0; c < NI; ++c) {
        R y[NUP];
        for (int i = 0; i < NUP; ++i) {
            R s = L.Pin[i][c];
            for (int k = 0; k < i; ++k) s -= K[i][k] * y[k];
            y[i] = s * dinv[i];
        }
        for (int i = NUP - 1; i >= 0; --i) {
            R s = y[i];
            for (int k = i + 1; k < NUP; ++k) s -= K[k][i] * L.T[k][c];
            L.T[i][c] = s * dinv[i];
        }
    }
    for (int i = 0; i < NP; ++i) {
        for (int c = 0; c < NI; ++c) {
            R s = L.U0[i][c];
            for (int k = 0; k < NUP; ++k) s -= L.Pu[i][k] * L.T[k][c];
            L.U[i][c] = s;
        }
    }
    for (int i = 0; i < NCAP; ++i) {
        for (int c = 0; c < NI; ++c) {
            R s = L.C0[i][c];
            for (int k = 0; k < NUP; ++k) s -= L.Pc[i][k] * L.T[k][c];
            L.C[i][c] = s;
        }
    }
    L.node_ok = 0; // node rows are corrected on demand
    L.valid = true;
#ifdef FUZZ_STATS
    ++g_pot_updates;
#endif
    return true;
}

// Node row i of the current tables (corrected on first use after a pot update)
template <typename R>
FUZZ_HOT const R* node_row(LinT<R>& L, int i) {
    if (!((L.node_ok >> i) & 1u)) {
        for (int c = 0; c < NI; ++c) {
            R s = L.Nd0[i][c];
            for (int k = 0; k < NUP; ++k) s -= L.Pn[i][k] * L.T[k][c];
            L.Nd[i][c] = s;
        }
        L.node_ok |= 1u << i;
    }
    return L.Nd[i];
}

// Per-transistor constants, precomputed once per static update
template <typename R>
struct DevK {
    R Is, is_bf, is_br, Ise, Isc, ivf, ivr, ive, ivc, vtf, vtr, tfis, tris, cbe, cbc, ivaf, pol;
    R is_ivf, is_ivr, is_ivaf, isbf_ivf, isbr_ivr, ise_ive, tfis_ivf, tris_ivr; // products used by the derivatives
    bool has_isc;
};

template <typename R>
inline DevK<R> make_devk(const BjtParams& p, double vt) {
    DevK<R> k;
    k.Is = R(p.Is);
    k.is_bf = R(p.Is / p.BF);
    k.is_br = R(p.Is / p.BR);
    k.Ise = R(p.Ise);
    k.Isc = R(p.Isc);
    k.vtf = R(p.Nf * vt);
    k.vtr = R(p.Nr * vt);
    k.ivf = R(1.0 / (p.Nf * vt));
    k.ivr = R(1.0 / (p.Nr * vt));
    k.ive = R(1.0 / (p.Ne * vt));
    k.ivc = R(1.0 / (p.Nc * vt));
    k.tfis = R(p.TF * p.Is);
    k.tris = R(p.TR * p.Is);
    k.cbe = R(p.Cbe);
    k.cbc = R(p.Cbc);
    k.ivaf = R(1.0 / p.VAF);
    k.pol = R(p.pol);
    k.has_isc = p.Isc != 0.0;
    k.is_ivf = R(p.Is / (p.Nf * vt));
    k.is_ivr = R(p.Is / (p.Nr * vt));
    k.is_ivaf = R(p.Is / p.VAF);
    k.isbf_ivf = R(p.Is / p.BF / (p.Nf * vt));
    k.isbr_ivr = R(p.Is / p.BR / (p.Nr * vt));
    k.ise_ive = R(p.Ise / (p.Ne * vt));
    k.tfis_ivf = R(p.TF * p.Is / (p.Nf * vt));
    k.tris_ivr = R(p.TR * p.Is / (p.Nr * vt));
    return k;
}

template <typename R>
struct BjtEval {
    R ic, ib, dic_be, dic_bc, dib_be, dib_bc, qbe, qbc, gqbe, gqbc;
};

// Static + dynamic (stored charge) device currents in the NPN convention, from precomputed exponentials
template <typename R>
FUZZ_HOT BjtEval<R> bjt_eval(R vbe, R vbc, const DevK<R>& k, R ef, R er, R ee, R kq, R c1, const R qs[4]) {
    R early = R(1) - vbc * k.ivaf;
    if (early < R(0.1)) early = R(0.1);
    const R icc = k.Is * (ef - er) * early;
    const R dicc_dbe = k.is_ivf * ef * early;
    const R dicc_dbc = -k.is_ivr * er * early - k.is_ivaf * (ef - er);
    const R gmin = R(1e-12);
    R ibe = k.is_bf * (ef - R(1)) + k.Ise * (ee - R(1)) + gmin * vbe;
    R dibe = k.isbf_ivf * ef + k.ise_ive * ee + gmin;
    R ibc = k.is_br * (er - R(1)) + gmin * vbc;
    R dibc = k.isbr_ivr * er + gmin;
    if (k.has_isc) {
        const R ec = fast_exp(vbc * k.ivc);
        ibc += k.Isc * (ec - R(1));
        dibc += k.Isc * ec * k.ivc;
    }
    BjtEval<R> r;
    r.ic = icc - ibc;
    r.ib = ibe + ibc;
    r.dic_be = dicc_dbe;
    r.dic_bc = dicc_dbc - dibc;
    r.dib_be = dibe;
    r.dib_bc = dibc;
    // stored charges as nonlinear capacitors (trapezoid or backward Euler): diffusion charge TF*If, TR*Ir plus the junction capacitance
    r.qbe = k.tfis * (ef - R(1)) + k.cbe * vbe;
    r.qbc = k.tris * (er - R(1)) + k.cbc * vbc;
    r.gqbe = k.tfis_ivf * ef + k.cbe;
    r.gqbc = k.tris_ivr * er + k.cbc;
    if (kq > R(0)) {
        const R gbe = kq * r.gqbe;
        const R gbc = kq * r.gqbc;
        const R iqe = kq * (r.qbe - qs[0]) - c1 * qs[2];
        const R iqc = kq * (r.qbc - qs[1]) - c1 * qs[3];
        r.ib += iqe + iqc;
        r.dib_be += gbe;
        r.dib_bc += gbc;
        r.ic -= iqc;
        r.dic_bc -= gbc;
    }
    return r;
}

inline double node_or_gnd(const double* v, int n) { return n >= 0 ? v[n] : 0.0; }

// Stateless numerical core: device evaluation and the Newton iteration
template <typename R>
class CoreT {
public:
    // Device constants from the transistor parameters and temperature of st
    void set_devices(const Static& st) {
        for (int i = 0; i < NQ; ++i) {
            vcrit_[i] = R(st.vt * st.q[i].Nf * std::log(st.vt * st.q[i].Nf / (1.41421356 * st.q[i].Is)));
            dk_[i] = make_devk<R>(st.q[i], st.vt);
        }
    }

    // Device currents J (real polarity), derivatives Dd[q] = {dic_be, dic_bc, dib_be, dib_bc}, stored charges qb and their derivatives qg at junctions u
    FUZZ_HOT void eval(const R u[NP], R kq, R c1, const R qs[NQ][4], R J[NP], R Dd[NQ][4], R qb[NQ][2], R qg[NQ][2]) const {
        R arg[3 * NQ], ex[3 * NQ];
        for (int q = 0; q < NQ; ++q) {
            const R vbe = dk_[q].pol * u[2 * q], vbc = dk_[q].pol * u[2 * q + 1];
            arg[3 * q] = vbe * dk_[q].ivf;
            arg[3 * q + 1] = vbc * dk_[q].ivr;
            arg[3 * q + 2] = vbe * dk_[q].ive;
        }
        for (int i = 0; i < 3 * NQ; ++i) ex[i] = fast_exp(arg[i]); // independent iterations: vectorizable
        for (int q = 0; q < NQ; ++q) {
            const R pol = dk_[q].pol;
            const BjtEval<R> r = bjt_eval<R>(pol * u[2 * q], pol * u[2 * q + 1], dk_[q], ex[3 * q], ex[3 * q + 1], ex[3 * q + 2], kq, c1, qs[q]);
            J[2 * q] = pol * r.ic;
            J[2 * q + 1] = pol * r.ib;
            Dd[q][0] = r.dic_be;
            Dd[q][1] = r.dic_bc;
            Dd[q][2] = r.dib_be;
            Dd[q][3] = r.dib_bc;
            qb[q][0] = r.qbe;
            qb[q][1] = r.qbc;
            qg[q][0] = r.gqbe;
            qg[q][1] = r.gqbc;
        }
    }

    // Newton on the 6 junction voltages u (real polarity) for network inputs w. Returns the device currents J and the stored charges qb.
    // floor_row: equation that last failed the rounding-floor test (tried first the next time), kept by the caller between calls.
    FUZZ_HOT bool newton(const LinT<R>& L, const R w[NW], R u[NP], const R qs[NQ][4], R kq, R c1, int max_it, R J[NP], R qb[NQ][2], int& floor_row) const {
        R u0[NP];
        FUZZ_UNROLL
        for (int i = 0; i < NP; ++i) {
            R s = R(0);
            FUZZ_UNROLL
            for (int j = 0; j < NW; ++j) s += L.U[i][j] * w[j];
            u0[i] = s;
        }
#ifdef FUZZ_STATS
        ++g_newton_calls;
#endif
        R Dd[NQ][4], qg[NQ][2];
        const R rel = std::fmax(R(1e-7), R(FUZZ_TOL_ULP) * std::numeric_limits<R>::epsilon());
        for (int it = 0; it < max_it; ++it) {
#ifdef FUZZ_STATS
            ++g_newton_its;
#endif
            FUZZ_PROF(0);
            eval(u, kq, c1, qs, J, Dd, qb, qg);
            FUZZ_PROF(1);
            // Newton matrix I + Z dJ/du with the residual as last column; dJ/du is block diagonal (one 2x2 block per transistor)
            R A[NP][NP + 1];
            FUZZ_UNROLL
            for (int i = 0; i < NP; ++i) {
                const R* z = &L.U[i][NW]; // port impedance row
                R f = u[i] - u0[i];
                FUZZ_UNROLL
                for (int j = 0; j < NP; ++j) f += z[j] * J[j];
                FUZZ_UNROLL
                for (int q = 0; q < NQ; ++q) {
                    A[i][2 * q] = z[2 * q] * Dd[q][0] + z[2 * q + 1] * Dd[q][2];
                    A[i][2 * q + 1] = z[2 * q] * Dd[q][1] + z[2 * q + 1] * Dd[q][3];
                }
                A[i][i] += R(1);
                A[i][NP] = f;
            }
            FUZZ_PROF(2);
            // is the residual already at its rounding level? (rounding of its own terms, and of u seen through the Jacobian)
            // the equation that said no the last time goes first: before convergence it usually settles the question alone
            bool at_floor = it >= 1;
            if (at_floor) {
                R aJ[NP], au[NP];
                for (int j = 0; j < NP; ++j) {
                    aJ[j] = std::fabs(J[j]);
                    au[j] = std::fabs(u[j]);
                }
                for (int n = 0; at_floor && n < NP; ++n) {
                    const int i = n == 0 ? floor_row : (n <= floor_row ? n - 1 : n);
                    const R* z = &L.U[i][NW];
                    R mag = std::fabs(u0[i]);
                    FUZZ_UNROLL
                    for (int j = 0; j < NP; ++j) mag += std::fabs(z[j]) * aJ[j] + std::fabs(A[i][j]) * au[j];
                    at_floor = std::fabs(A[i][NP]) <= R(4) * std::numeric_limits<R>::epsilon() * mag;
                    if (!at_floor) floor_row = i;
                }
            }
            FUZZ_PROF(3);
            if (at_floor) {
                // u solves the equations to working precision (matters in single precision, where the step criterion can be out of reach)
#ifdef FUZZ_STATS
                ++g_floor_exits;
#endif
                return true;
            }
            R d[NP];
            if (!solve6<R>(A, d)) break;
            FUZZ_PROF(4);
#ifdef FUZZ_STATS
            ++g_solves;
#endif
            R big = R(0);
            for (int i = 0; i < NP; ++i) big = std::fmax(big, std::fabs(d[i]));
            const R scale = big > R(2) ? R(2) / big : R(1); // damp huge updates
            bool limited = false, small = true;
            for (int q = 0; q < NQ; ++q) {
                const R pol = dk_[q].pol;
                for (int j = 0; j < 2; ++j) {
                    const int i = 2 * q + j;
                    const R vt = j == 0 ? dk_[q].vtf : dk_[q].vtr;
                    const R step = scale * d[i];
                    const R unew = u[i] - step;
                    bool l = false;
                    const R vn = pnjlim<R>(pol * unew, pol * u[i], vt, vcrit_[q], l);
                    limited |= l;
                    const R tol = R(FUZZ_TOL) * (R(1e-9) + rel * std::fabs(unew));
                    // quadratic convergence: the error left after this step is about step^2 / (2 vt)
                    small &= step * step < R(2) * vt * tol;
                    u[i] = pol * vn;
                }
            }
            FUZZ_PROF(5);
            if (small && !limited && scale == R(1)) {
                // converged: the last step is within the linear range of the devices, so currents and charges follow to first order
                // (no re-evaluation)
                for (int q = 0; q < NQ; ++q) {
                    const R dbe = d[2 * q], dbc = d[2 * q + 1], pol = dk_[q].pol;
                    J[2 * q] -= Dd[q][0] * dbe + Dd[q][1] * dbc;
                    J[2 * q + 1] -= Dd[q][2] * dbe + Dd[q][3] * dbc;
                    qb[q][0] -= pol * qg[q][0] * dbe;
                    qb[q][1] -= pol * qg[q][1] * dbc;
                }
                return true;
            }
        }
        // not converged: exact currents and charges at the last junction voltages
        eval(u, kq, c1, qs, J, Dd, qb, qg);
        return false;
    }

    // DC operating point of network st by source stepping (capacitors open): node voltages v, junction voltages u, stored charges q
    bool dc_solve(const Static& st, double v[N], double u[NP], double q[NQ][2]) const {
        LinT<R> dc;
        build_base(dc, st, 0.0, false, true, nullptr);
        use_base(dc);
        R uu[NP] = {}, J[NP] = {}, w[NW] = {}, qb[NQ][2];
        int floor_row = 0;
        const R qs0[NQ][4] = {};
        bool ok = true;
        for (int s = 1; s <= 20; ++s) {
            w[0] = R(s) / R(20);
            ok = newton(dc, w, uu, qs0, R(0), R(0), 200, J, qb, floor_row);
        }
        for (int i = 0; i < N; ++i) {
            double s = 0.0;
            for (int j = 0; j < NW; ++j) s += double(dc.Nd[i][j]) * double(w[j]);
            for (int j = 0; j < NP; ++j) s -= double(dc.Nd[i][NW + j]) * double(J[j]);
            v[i] = s;
        }
        for (int i = 0; i < NP; ++i) u[i] = double(uu[i]);
        for (int i = 0; i < NQ; ++i) {
            q[i][0] = double(qb[i][0]);
            q[i][1] = double(qb[i][1]);
        }
        return ok;
    }

private:
    DevK<R> dk_[NQ];
    R vcrit_[NQ] = {};
};

// The circuit with its dynamic state, advanced one sample at a time
template <typename R>
class CircuitT {
public:
    // Parameters changed (temperature, battery, parts): device constants now, linear models rebuilt on their next use
    FUZZ_COLD void set_params(const Params& p) {
        params_ = p;
        double rb[NPOT];
        for (double& r : rb) r = POT_BASE;
        build_network(p, rb, base_);
        core_.set_devices(base_);
        in_gain_ = R(base_.in_gain);
        invalidate_base();
    }

    void set_knobs(const Knobs& k) {
        R kn[NKNOB];
        knob_array(k, kn);
        set_knobs(kn);
    }

    // Knobs moved (V, G, C, D, S): only the pot values change; each linear model gets a cheap low-rank correction on its next use
    FUZZ_NOINLINE void set_knobs(const R kn[NKNOB]) {
        for (int i = 0; i < NKNOB; ++i) kn_[i] = kn[i];
        R r[NPOT];
        pot_resistances<R>(params_, kn, r);
        const R rb = R(POT_BASE);
        for (int i = 0; i < NPOT; ++i) {
            const R ri = std::fmin(r[i], R(0.95) * rb);
            rho_[i] = ri * rb / (rb - ri); // resistance in parallel with the baseline branch
        }
        for (auto& l : lin_) l.valid = false;
    }

    // Recompute every linear model from scratch at each knob change (reference for validation, slow)
    void set_exact_restamp(bool on) {
        exact_ = on;
        invalidate_base();
    }

    R in_gain() const { return in_gain_; }

    // DC operating point (always solved in double), then clear the dynamic state; capacitor voltages become deviations from this point
    FUZZ_COLD bool dc_point() {
        Static st;
        build_static(params_, knobs(), st);
        CoreT<double> ref;
        ref.set_devices(st);
        double u[NP], q[NQ][2];
        const bool ok = ref.dc_solve(st, v_, u, q);
        for (int k = 0; k < NCAP; ++k) {
            vref_[k] = node_or_gnd(v_, st.caps[k].a) - node_or_gnd(v_, st.caps[k].b);
            cap_v_[k] = cap_i_[k] = R(0);
        }
        for (int i = 0; i < NP; ++i) u_[i] = up_[i] = R(u[i]);
        for (int i = 0; i < NQ; ++i) {
            qs_[i][0] = R(q[i][0]);
            qs_[i][1] = R(q[i][1]);
            qs_[i][2] = qs_[i][3] = R(0);
        }
        last_ = 0;
        invalidate_base(); // the reference voltages are part of the baseline tables
        return ok;
    }

    // Set the sample length h and build every linear model now (the only double-precision work), so that no audio step has to
    FUZZ_COLD void prepare(double h) {
        if (h != h_) invalidate_base();
        h_ = h;
        for (int id = 1; id <= NMODEL; ++id) ensure(id);
    }

    // Advance one sample (length set by prepare) with an input current injected at the input node
    FUZZ_HOT bool step(R inject) {
        if (advance(1, inject, FUZZ_TRAP_MAX_IT, false)) return true;
        return step_substeps(inject);
    }

    // The trapezoid step failed and left the state untouched: retry with backward-Euler substeps (rare, kept out of the hot path)
    FUZZ_COLD bool step_substeps(R inject) {
        Saved sv;
        std::memcpy(sv.cap_v, cap_v_, sizeof(cap_v_));
        std::memcpy(sv.cap_i, cap_i_, sizeof(cap_i_));
        std::memcpy(sv.u, u_, sizeof(u_));
        std::memcpy(sv.qs, qs_, sizeof(qs_));
        bool good = false;
        int id = 2;
        for (int nsub = 4; nsub <= 64 && !good; nsub *= 2, ++id) {
            std::memcpy(cap_v_, sv.cap_v, sizeof(cap_v_));
            std::memcpy(cap_i_, sv.cap_i, sizeof(cap_i_));
            std::memcpy(u_, sv.u, sizeof(u_));
            std::memcpy(qs_, sv.qs, sizeof(qs_));
#ifdef FUZZ_STATS
            ++g_be_steps;
#endif
            good = true;
            for (int j = 0; j < nsub && good; ++j) good = advance(id, inject, FUZZ_BE_MAX_IT, true);
        }
        std::memcpy(up_, u_, sizeof(up_)); // no extrapolation across the substeps
        return good;
    }

    // Voltage of one node after the last step (computed on demand)
    FUZZ_HOT R node(int i) const {
        if (last_ == 0) return R(v_[i]);
        const R* row = node_row(lin_[last_ - 1], i);
        R s = R(0);
        FUZZ_UNROLL
        for (int j = 0; j < NW; ++j) s += row[j] * w_[j];
        FUZZ_UNROLL
        for (int j = 0; j < NP; ++j) s -= row[NW + j] * J_[j];
        return s;
    }

private:
    struct Saved {
        R cap_v[NCAP], cap_i[NCAP], u[NP], qs[NQ][4];
    };

    CoreT<R> core_;
    Params params_;
    R kn_[NKNOB] = {R(0), R(0), R(5), R(5), R(3.7)}; // knob positions V, G, C, D, S
    Static base_;                  // network with every pot branch at POT_BASE
    R rho_[NPOT] = {};             // resistance in parallel with each baseline pot branch for the current knobs
    R in_gain_ = R(0);
    bool exact_ = false;
    mutable LinT<R> lin_[NMODEL];  // model 1 = trapezoid at h, models 2.. = backward Euler at h/4 .. h/64; node rows are filled lazily by node()
    double v_[N] = {};       // node voltages of the DC point
    double vref_[NCAP] = {}; // capacitor reference voltages (DC point)
    R cap_v_[NCAP] = {}, cap_i_[NCAP] = {}; // capacitor voltages (deviation from the reference) and currents
    R u_[NP] = {}, up_[NP] = {};            // junction voltages after the last step and before it
    R qs_[NQ][4] = {};                      // stored charges of the transistors and their currents
    R w_[NW] = {}, J_[NP] = {};             // network inputs and device currents of the last step
    int floor_row_ = 0;                     // equation that last failed the rounding-floor test of Newton
    int last_ = 0;                          // model of the last step: 0 = DC point, 1 = trapezoid, 2.. = backward-Euler substeps
    double h_ = 0.0;                        // sample length

    void invalidate_base() {
        for (auto& l : lin_) l.base_ok = l.valid = false;
    }

    Knobs knobs() const {
        Knobs k;
        k.V = double(kn_[0]); k.G = double(kn_[1]); k.C = double(kn_[2]); k.D = double(kn_[3]); k.S = double(kn_[4]);
        return k;
    }

    // Make the tables of model id match the current pots (and build its baseline if it is missing)
    FUZZ_NOINLINE void ensure(int id) {
        LinT<R>& L = lin_[id - 1];
        if (L.valid) return;
        const bool be = id > 1;
        const double hh = be ? h_ / double(1 << id) : h_;
        if (!exact_) {
            if (!L.base_ok) build_base(L, base_, hh, be, false, vref_);
            if (update_pots(L, rho_)) return;
        }
        // exact path (validation, or numerical trouble in the update): full rebuild with the actual pots
        Static st;
        build_static(params_, knobs(), st);
        build_base(L, st, hh, be, false, vref_);
        use_base(L);
        L.base_ok = false; // these tables are not the baseline
    }

    // One integration step with model id (1 = trapezoid, 2.. = backward-Euler substeps).
    // A step that fails leaves the state untouched, unless commit_failed asks for its best effort.
    FUZZ_HOT bool advance(int id, R inject, int max_it, bool commit_failed) {
        FUZZ_PROF(7);
        LinT<R>& L = lin_[id - 1];
        if (!L.valid) ensure(id);
        const R kq = L.kq;
        const bool trap = id == 1;
        const R c1 = trap ? R(1) : R(0);
        R w[NW];
        w[0] = R(1);
        w[1] = inject;
        for (int k = 0; k < NCAP; ++k) w[2 + k] = L.geq[k] * cap_v_[k] + c1 * cap_i_[k];
        // Newton starts from the junction voltages extrapolated from the last two steps (by at most FUZZ_PREDICT_MAX: edges are not linear)
        R u[NP], J[NP], qb[NQ][2];
        for (int i = 0; i < NP; ++i) {
            const R d = trap ? u_[i] - up_[i] : R(0);
            u[i] = u_[i] + std::fmin(std::fmax(d, R(-FUZZ_PREDICT_MAX)), R(FUZZ_PREDICT_MAX));
        }
        const bool ok = core_.newton(L, w, u, qs_, kq, c1, max_it, J, qb, floor_row_);
        if (!ok && !commit_failed) return false;
        // capacitors: current from the network, then the voltage moves by the charge received
        FUZZ_UNROLL
        for (int k = 0; k < NCAP; ++k) {
            R ic = R(0);
            FUZZ_UNROLL
            for (int j = 0; j < NW; ++j) ic += L.C[k][j] * w[j];
            FUZZ_UNROLL
            for (int j = 0; j < NP; ++j) ic -= L.C[k][NW + j] * J[j];
            cap_v_[k] += (ic + c1 * cap_i_[k]) * L.rgeq[k];
            cap_i_[k] = ic;
        }
        for (int q = 0; q < NQ; ++q) {
            const R iqe = kq * (qb[q][0] - qs_[q][0]) - c1 * qs_[q][2];
            const R iqc = kq * (qb[q][1] - qs_[q][1]) - c1 * qs_[q][3];
            qs_[q][0] = qb[q][0];
            qs_[q][1] = qb[q][1];
            qs_[q][2] = iqe;
            qs_[q][3] = iqc;
        }
        for (int i = 0; i < NP; ++i) {
            up_[i] = u_[i];
            u_[i] = u[i];
        }
        std::memcpy(w_, w, sizeof(w_));
        std::memcpy(J_, J, sizeof(J_));
        last_ = id;
        FUZZ_PROF(6);
        return ok;
    }
};

using Circuit = CircuitT<double>;

} // namespace fuzz
