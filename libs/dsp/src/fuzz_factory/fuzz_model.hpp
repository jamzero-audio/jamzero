// Static description of the Fuzz Factory circuit: parameters, pot laws and the linear nodal matrix.
#pragma once
#include <array>
#include <cmath>
#include <vector>

// Setup code (double precision) is kept out of line, so the audio path stays small and free of double arithmetic.
// The per-sample path is always inlined into its caller: out of line, its arrays cannot stay in registers (about 2x slower on RISC-V).
#if defined(__GNUC__) || defined(__clang__)
#define FUZZ_COLD __attribute__((noinline, cold))
#define FUZZ_NOINLINE __attribute__((noinline))
#define FUZZ_HOT inline __attribute__((always_inline))
#else
#define FUZZ_COLD
#define FUZZ_NOINLINE
#define FUZZ_HOT inline
#endif

namespace fuzz {

constexpr int N = 17;      // circuit nodes (ground is implicit)
constexpr int NQ = 3;      // transistors
constexpr int NP = 2 * NQ; // junction ports / device currents
constexpr int GND = -1;

enum Node : int { VP, VS, NIN, NB1, BI1, NC1, NB2, BI2, NB3, BI3, NG, NC3, NE3, NV1, NWV, NOUT, NWD };

constexpr double KB = 1.380649e-23;
constexpr double QE = 1.602176634e-19;

// Gummel-Poon parameters of one transistor; pol = +1 NPN, -1 PNP
struct BjtParams {
    double Is, Nf, BF, Nr, BR, Ise, Ne, Isc, Nc, VAF, RB, Cbe, Cbc, pol, TF, TR, Eg;
};

// 2N3904 (Q1), values from the datasheet SPICE model
inline BjtParams si2n3904() {
    return {6.734e-15, 1.0, 416.0, 1.0, 0.74, 6.734e-15, 1.259, 0.0, 2.0, 74.0, 10.0, 4.493e-12, 3.638e-12, 1.0, 301.2e-12, 239.5e-9, 1.11};
}

// AC128 germanium PNP (Q2/Q3), Hagerman SPICE model with the values fitted on the real pedal
inline BjtParams ac128(double bf = 89.85, double is = 8.223e-7, double ise = 1.038e-7) {
    return {is, 1.0, bf, 1.0, 0.1, ise, 1.5, 0.0, 2.0, 30.0, 1.0, 2e-12, 100e-12, -1.0, 106e-9, 10e-6, 0.67};
}

struct Params {
    double vbat = 9.0, rbat = 1.0, rsrc = 2000.0, rload = 1e6, temp_c = 25.0;
    double k_in = 4.0;                       // volts at the circuit input for a digital full scale of 1.0
    BjtParams q[NQ] = {si2n3904(), ac128(), ac128()};
    // pot laws (power-law exponents) and part scales fitted on the real pedal
    double tS = 2.277, tG = 0.5637, tC = 1.0, tD = 2.224, tV = 1.0, RG = 0.8629;
    double c1_scale = 0.996, c3_scale = 2.356;
};

struct Knobs {
    double V = 0.0, G = 0.0, C = 5.0, D = 5.0, S = 3.7; // knob positions, 0..10
};

constexpr int NKNOB = 5;

// Knob positions as an array (V, G, C, D, S) in the scalar type of the caller
template <typename R>
inline void knob_array(const Knobs& k, R kn[NKNOB]) {
    kn[0] = R(k.V); kn[1] = R(k.G); kn[2] = R(k.C); kn[3] = R(k.D); kn[4] = R(k.S);
}

inline double thermal_voltage(double temp_c) { return KB * (temp_c + 273.15) / QE; }

// Scale saturation currents and gain with temperature (SPICE-like XTI = 3, XTB = 1.5)
inline BjtParams scale_temperature(BjtParams p, double temp_c, double tnom = 25.0) {
    const double t = temp_c + 273.15, t0 = tnom + 273.15;
    const double vt0 = thermal_voltage(tnom);
    const double factor = std::pow(t / t0, 3.0) * std::exp(p.Eg / vt0 * (1.0 - t0 / t));
    p.Is *= factor;
    p.Isc *= factor;
    p.Ise *= std::sqrt(factor);
    p.BF *= std::pow(t / t0, 1.5);
    return p;
}

struct Cap {
    int a, b;
    double c;
};

constexpr int NCAP = 5; // capacitors of the linear network (the junction capacitances belong to the transistor charge model)

// Everything that depends on the knobs: the linear conductance matrix, source vector and capacitors
struct Static {
    double G[N][N];
    double src[N];
    Cap caps[NCAP];
    BjtParams q[NQ];
    double vt;
    double in_gain;
};

// Transistor terminals: collector, internal base, emitter
constexpr int QN[NQ][3] = {{NC1, BI1, GND}, {NB3, BI2, VS}, {NE3, BI3, NC3}};
constexpr int Q_EXT_BASE[NQ] = {NB1, NB2, NB3};

// Knob position 0..10 to a 0..1 fraction
template <typename R>
inline R x01(R k) { return k < R(0) ? R(0) : (k > R(10) ? R(1) : k / R(10)); }

// Variable resistor branches: STAB, GATE, COMP, DRIVE (supply side, collector side), VOLUME (top, bottom)
constexpr int NPOT = 7;
constexpr int POT_NODES[NPOT][2] = {{VP, VS}, {NG, GND}, {VS, NC3}, {VS, NWD}, {NWD, NC3}, {NV1, NWV}, {NWV, GND}};
constexpr double POT_BASE = 20e3; // baseline resistance of every pot branch for the fast knob updates (above any reachable value)

// Resistance of every pot branch for knobs kn = (V, G, C, D, S) (GATE reversed, STAB/COMP direct, as fitted); R = float keeps it cheap on targets without a double FPU
template <typename R>
inline void pot_resistances(const Params& p, const R kn[NKNOB], R r[NPOT]) {
    auto law = [](R x, double e) { return e == 1.0 ? x : std::pow(x, R(e)); }; // linear tapers skip the pow
    const R sS = x01(kn[4]), gG = R(1) - x01(kn[1]), cC = x01(kn[2]);
    const R d = law(x01(kn[3]), p.tD);
    const R v = law(x01(kn[0]), p.tV);
    const R full = R(10e3), tiny = R(1e-3);
    r[0] = std::fmax(full * law(R(1) - sS, p.tS), tiny);
    r[1] = full * R(p.RG) * law(gG, p.tG) + tiny;
    r[2] = full * law(cC, p.tC) + tiny;
    r[3] = full * d + tiny;
    r[4] = full * (R(1) - d) + tiny;
    r[5] = full * (R(1) - v) + tiny;
    r[6] = full * v + tiny;
}

// Build the linear part of the circuit for given pot branch resistances
inline void build_network(const Params& p, const double r[NPOT], Static& s) {
    for (int i = 0; i < N; ++i) {
        s.src[i] = 0.0;
        for (int j = 0; j < N; ++j) s.G[i][j] = 0.0;
    }
    auto res = [&](int a, int b, double rr) {
        const double g = 1.0 / std::fmax(rr, 1e-3);
        if (a >= 0) s.G[a][a] += g;
        if (b >= 0) s.G[b][b] += g;
        if (a >= 0 && b >= 0) {
            s.G[a][b] -= g;
            s.G[b][a] -= g;
        }
    };
    res(VP, GND, p.rbat);
    s.src[VP] += p.vbat / p.rbat;
    res(NIN, GND, 1e6);    // R13
    res(NIN, GND, p.rsrc); // source impedance (norton)
    res(VS, NC1, 10e3);    // R3
    res(NB1, NC1, 220e3);  // R5
    res(NB2, NC3, 47e3);   // R2
    res(NB3, NG, 470.0);   // R6
    res(NE3, NV1, 5100.0); // R7
    res(NOUT, GND, 220e3); // R11
    res(NOUT, GND, p.rload);
    for (int k = 0; k < NPOT; ++k) res(POT_NODES[k][0], POT_NODES[k][1], r[k]);

    for (int i = 0; i < NQ; ++i) {
        s.q[i] = scale_temperature(p.q[i], p.temp_c);
        res(Q_EXT_BASE[i], QN[i][1], s.q[i].RB);
    }
    int n = 0;
    s.caps[n++] = {VP, GND, 47e-6};
    s.caps[n++] = {NIN, NB1, 10e-6};
    s.caps[n++] = {NC1, NB2, 100e-9 * p.c1_scale};
    s.caps[n++] = {NWD, VS, 10e-6 * p.c3_scale};
    s.caps[n++] = {NWV, NOUT, 10e-6};
    s.vt = thermal_voltage(p.temp_c);
    s.in_gain = p.k_in / p.rsrc;
}

// Build the linear part of the circuit for a knob setting
inline void build_static(const Params& p, const Knobs& k, Static& s) {
    double kn[NKNOB], r[NPOT];
    knob_array(k, kn);
    pot_resistances<double>(p, kn, r);
    build_network(p, r, s);
}

} // namespace fuzz
