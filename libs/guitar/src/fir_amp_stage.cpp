// The oversampled part of the FIR amp's tube stage, most of its cost. The ESP32-P4 has its own version for one input
// (platforms/esp32p4/main/fir_amp_stage_p4.cpp); a change of the arithmetic here goes there too.
#include "fir_amp_stage.hpp"

#include "jamzero/dsp/min_max.hpp"

namespace jamzero::guitar::firamp {

namespace {

using dsp::lower;
using dsp::upper;

StageKernel stageKernel = nullptr;

// y[t - 1] = curve(drive x input) x undo at t = 1..Over, added to what `y` holds when Add is true
template <int Over, bool Add>
inline void curveValues(const Curve& curve, Ramp drive, Ramp input, Ramp undo, float* y) noexcept {
    // drive x input = a + b t + c t^2
    const float a = drive.at * input.at, b = drive.at * input.step + drive.step * input.at, c = drive.step * input.step;
    const float u = undo.at, uStep = undo.step, zero = 0.0f;
    const float topUp = curve.topUp, floor = -curve.topDown, kneeUp = curve.kneeUp, kneeDown = -curve.kneeDown;
    const float bendUp = curve.bendUp, bendDown = curve.bendDown;
    float t0 = 1.0f, t1 = 2.0f, t2 = 3.0f, t3 = 4.0f;
#pragma GCC unroll 4
    for (int m = 0; m < Over; m += 4, y += 4) {
        float x0 = c * t0 + b, x1 = c * t1 + b, x2 = c * t2 + b, x3 = c * t3 + b;
        x0 = x0 * t0 + a; x1 = x1 * t1 + a; x2 = x2 * t2 + a; x3 = x3 * t3 + a;
        x0 = lower(x0, topUp); x1 = lower(x1, topUp); x2 = lower(x2, topUp); x3 = lower(x3, topUp);
        x0 = upper(x0, floor); x1 = upper(x1, floor); x2 = upper(x2, floor); x3 = upper(x3, floor);
        float p0 = x0 - kneeUp, p1 = x1 - kneeUp, p2 = x2 - kneeUp, p3 = x3 - kneeUp;
        float n0 = kneeDown - x0, n1 = kneeDown - x1, n2 = kneeDown - x2, n3 = kneeDown - x3;
        p0 = upper(p0, zero); p1 = upper(p1, zero); p2 = upper(p2, zero); p3 = upper(p3, zero);
        n0 = upper(n0, zero); n1 = upper(n1, zero); n2 = upper(n2, zero); n3 = upper(n3, zero);
        p0 = p0 * p0; p1 = p1 * p1; p2 = p2 * p2; p3 = p3 * p3;
        n0 = n0 * n0; n1 = n1 * n1; n2 = n2 * n2; n3 = n3 * n3;
        x0 = x0 - p0 * bendUp; x1 = x1 - p1 * bendUp; x2 = x2 - p2 * bendUp; x3 = x3 - p3 * bendUp;
        x0 = x0 + n0 * bendDown; x1 = x1 + n1 * bendDown; x2 = x2 + n2 * bendDown; x3 = x3 + n3 * bendDown;
        p0 = u + uStep * t0; p1 = u + uStep * t1; p2 = u + uStep * t2; p3 = u + uStep * t3;
        if (Add) {
            n0 = y[0]; n1 = y[1]; n2 = y[2]; n3 = y[3];
            x0 = x0 * p0 + n0; x1 = x1 * p1 + n1; x2 = x2 * p2 + n2; x3 = x3 * p3 + n3;
        } else {
            x0 = x0 * p0; x1 = x1 * p1; x2 = x2 * p2; x3 = x3 * p3;
        }
        t0 += 4.0f; t1 += 4.0f; t2 += 4.0f; t3 += 4.0f;
        y[0] = x0; y[1] = x1; y[2] = x2; y[3] = x3;
    }
}

// Runs the low-passes over the values of one sample and returns their last output
template <int Over>
inline float decimate(const Decimator& filter, std::array<float, 4>& state, const float* y) noexcept {
    const float s0 = state[0], s1 = state[1], s2 = state[2], s3 = state[3];
    const float* k = filter.fromState[0].data();
    float z0 = k[0] * s0, z1 = k[4] * s0, z2 = k[8] * s0, z3 = k[12] * s0;
    z0 += k[1] * s1; z1 += k[5] * s1; z2 += k[9] * s1; z3 += k[13] * s1;
    z0 += k[2] * s2; z1 += k[6] * s2; z2 += k[10] * s2; z3 += k[14] * s2;
    z0 += k[3] * s3; z1 += k[7] * s3; z2 += k[11] * s3; z3 += k[15] * s3;
    k = filter.fromValue[0].data();
#pragma GCC unroll 4
    for (int m = 0; m < Over; m += 4, y += 4, k += 16) {
        const float y0 = y[0], y1 = y[1], y2 = y[2], y3 = y[3];
        float k0 = k[0], k1 = k[1], k2 = k[2], k3 = k[3];
        z0 += y0 * k0; z1 += y0 * k1; z2 += y0 * k2; z3 += y0 * k3;
        k0 = k[4]; k1 = k[5]; k2 = k[6]; k3 = k[7];
        z0 += y1 * k0; z1 += y1 * k1; z2 += y1 * k2; z3 += y1 * k3;
        k0 = k[8]; k1 = k[9]; k2 = k[10]; k3 = k[11];
        z0 += y2 * k0; z1 += y2 * k1; z2 += y2 * k2; z3 += y2 * k3;
        k0 = k[12]; k1 = k[13]; k2 = k[14]; k3 = k[15];
        z0 += y3 * k0; z1 += y3 * k1; z2 += y3 * k2; z3 += y3 * k3;
    }
    state = {z0, z1, z2, z3};
    return filter.output[0] * z1 + filter.output[1] * z3 + filter.output[2] * y[-1];
}

template <bool Two>
void stage(const Curve& curve, const Decimator& filter, std::array<float, 4>& state, Ramp drive, Ramp undo,
           const float* first, const float* second, std::array<float, 2>& before, float* out) noexcept {
    constexpr int kOver = Two ? 8 : 16;
    constexpr float kStep = 1.0f / kOver;
    float y[kOver];
    std::array<float, 4> z = state;
    float from0 = before[0], from1 = before[1];
    for (int i = 0; i < kSamples; ++i) {
        curveValues<kOver, false>(curve, drive, {from0, (first[i] - from0) * kStep}, undo, y);
        from0 = first[i];
        if (Two) {
            curveValues<kOver, true>(curve, drive, {from1, (second[i] - from1) * kStep}, undo, y);
            from1 = second[i];
        }
        drive.at += drive.step * kOver;
        undo.at += undo.step * kOver;
        out[i] = decimate<kOver>(filter, z, y);
    }
    state = z;
    before = {from0, from1};
}

}  // namespace

Decimator Decimator::design(const dsp::BiquadCoeffs& first, const dsp::BiquadCoeffs& second, int over) noexcept {
    // One step of the two low-passes on the states {z1, z2 of the first, z1, z2 of the second}
    auto step = [&](std::array<float, 4>& state, float x) {
        dsp::BiquadState a{state[0], state[1]}, b{state[2], state[3]};
        dsp::processBiquad(second, b, dsp::processBiquad(first, a, x));
        state = {a.z1, a.z2, b.z1, b.z2};
    };
    Decimator d;
    for (size_t from = 0; from < 4; ++from) {
        std::array<float, 4> z{};
        z[from] = 1.0f;
        for (int m = 0; m < over; ++m) step(z, 0.0f);
        for (size_t to = 0; to < 4; ++to) d.fromState[to][from] = z[to];
    }
    // The response to a value, read as many steps later as there are values after it
    std::array<float, 4> z{};
    for (int m = over - 1; m >= 0; --m) {
        step(z, m == over - 1 ? 1.0f : 0.0f);
        d.fromValue[static_cast<size_t>(m)] = z;
    }
    // Each low-pass leaves z2 = b2 x - a2 y after a step: its last output follows from that state and its last input
    d.output = {-second.b2 / (first.a2 * second.a2), -1.0f / second.a2, second.b2 * first.b2 / (first.a2 * second.a2)};
    return d;
}

void setStageKernel(StageKernel kernel) noexcept { stageKernel = kernel; }

void runStage(const Curve& curve, const Decimator& filter, std::array<float, 4>& state, Ramp drive, Ramp undo,
              const float* first, const float* second, std::array<float, 2>& before, float* y) noexcept {
    if (second != nullptr) {
        stage<true>(curve, filter, state, drive, undo, first, second, before, y);
    } else if (stageKernel != nullptr) {
        stageKernel(curve, filter, state, drive, undo, first, before[0], y);
    } else {
        stage<false>(curve, filter, state, drive, undo, first, second, before, y);
    }
}

}  // namespace jamzero::guitar::firamp
