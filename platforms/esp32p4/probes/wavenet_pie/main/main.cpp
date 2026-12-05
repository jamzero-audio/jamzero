// PIE WaveNet int16 kernel: bit-exactness against the portable kernel, and cycles per 64-sample block
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>
#include "esp_cpu.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "native_wavenet.hpp"
#include "wavenet_int16.hpp"
#include "wavenet_int16_pie.hpp"

using namespace jamzero::guitar;

namespace {

WaveNetSpec makeSpec(int channels, const std::vector<int>& kernels, const std::vector<int>& dilations, uint32_t seed) {
    WaveNetSpec spec;
    spec.channels = static_cast<uint32_t>(channels);
    spec.kernelSizes = kernels;
    spec.dilations = dilations;
    const int layers = static_cast<int>(kernels.size());
    std::mt19937 gen(seed);
    std::normal_distribution<float> n01(0.0f, 1.0f);
    auto push = [&](size_t count, float sigma) { for (size_t i = 0; i < count; ++i) spec.weights.push_back(n01(gen) * sigma); };
    const size_t c = static_cast<size_t>(channels);
    push(c, 1.0f);
    for (int l = 0; l < layers; ++l) {
        const size_t k = static_cast<size_t>(kernels[static_cast<size_t>(l)]);
        push(k * c * c, 1.2f / std::sqrt(static_cast<float>(k * c)));
        push(c, 0.1f);
        push(c, 1.0f);
        push(c * c, 0.6f / std::sqrt(static_cast<float>(c)));
        push(c, 0.05f);
    }
    push(c * static_cast<size_t>(spec.headKernel), 0.5f / std::sqrt(static_cast<float>(c * 4)));
    spec.weights.push_back(0.01f);
    spec.weights.push_back(0.5f);
    return spec;
}

template <int C, bool Planar = (C <= 4)>
void run(const char* name, const std::vector<int>& kernels, const std::vector<int>& dilations) {
    const WaveNetSpec spec = makeSpec(C, kernels, dilations, 7);
    std::vector<float> cal(3000);
    for (size_t i = 0; i < cal.size(); ++i) cal[i] = 0.9f * std::sin(0.05f * static_cast<float>(i) * (1.0f + 0.002f * static_cast<float>(i) / 100.0f)) * (i % 2000 < 1500 ? 1.0f : 0.1f);
    WaveNetRanges ranges;
    { NativeWaveNet<C> f(spec); f.measureRanges(cal.data(), static_cast<uint32_t>(cal.size()), ranges); }

    registerWaveNetInt16Kernel(C, nullptr);
    registerWaveNetInt16Planar(C, nullptr);
    registerWaveNetInt16Head(nullptr);
    NativeWaveNetInt16<C, Planar> portable(spec, ranges);  // portable kernel
    registerWaveNetInt16Pie();
    NativeWaveNetInt16<C, Planar> pie(spec, ranges);

    constexpr int kBlocks = 40;
    std::vector<float> in(kBlocks * 64), a(in.size()), b(in.size());
    std::mt19937 g(5);
    std::normal_distribution<float> n(0.0f, 0.3f);
    for (size_t i = 0; i < in.size(); ++i) in[i] = std::max(-1.0f, std::min(1.0f, n(g)));
    // Uneven blocks: a planar kernel computes groups of 8 past the last sample
    const uint32_t sizes[] = {64, 17, 64, 1, 30, 64, 127};
    for (size_t pos = 0, i = 0; pos < in.size(); ++i) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(sizes[i % 7], in.size() - pos));
        portable.process(in.data() + pos, a.data() + pos, n);
        pie.process(in.data() + pos, b.data() + pos, n);
        pos += n;
    }
    size_t bad = 0;
    double maxDiff = 0.0;
    for (size_t i = 0; i < in.size(); ++i) {
        if (a[i] != b[i]) ++bad;
        maxDiff = std::max(maxDiff, std::fabs(static_cast<double>(a[i]) - b[i]));
    }
    printf("PIEKERNEL %s C=%d%s: %zu of %zu samples differ (max %.3g), out[100]=%g/%g\n", name, C, Planar ? " planar" : "", bad, in.size(), maxDiff, a[100], b[100]);

    // A hot input (4x, clipped to full scale) drives layers into saturation: the extraction must clamp, never wrap
    {
        std::vector<float> hot(in.size()), ha(in.size()), hb(in.size());
        for (size_t i = 0; i < in.size(); ++i) hot[i] = std::max(-1.0f, std::min(1.0f, 4.0f * in[i]));
        const uint64_t before = portable.saturations();
        portable.process(hot.data(), ha.data(), static_cast<uint32_t>(hot.size()));
        pie.process(hot.data(), hb.data(), static_cast<uint32_t>(hot.size()));
        size_t hotBad = 0;
        for (size_t i = 0; i < hot.size(); ++i) hotBad += ha[i] != hb[i] ? 1 : 0;
        printf("PIEKERNEL %s C=%d%s hot input: %zu of %zu samples differ, %llu clamps in the portable kernel\n", name, C,
               Planar ? " planar" : "", hotBad, hot.size(), static_cast<unsigned long long>(portable.saturations() - before));
    }

    // Timing: whole-engine cycles per 64-sample block (steady state)
    float tmp[64];
    for (int i = 0; i < 4; ++i) pie.process(in.data(), tmp, 64);
    const uint32_t t0 = esp_cpu_get_cycle_count();
    constexpr int kReps = 20;
    for (int i = 0; i < kReps; ++i) pie.process(in.data() + 64 * (i % 20), tmp, 64);
    const uint32_t cyc = (esp_cpu_get_cycle_count() - t0) / kReps;
    printf("PIEKERNEL %s C=%d%s: %lu cycles per 64-sample block (%.1f%% of 533k), %lu per sample\n", name, C, Planar ? " planar" : "", static_cast<unsigned long>(cyc), 100.0 * cyc / 533333.0, static_cast<unsigned long>(cyc / 64));
}

std::vector<int> liteKernels() {
    std::vector<int> k(23, 6);
    k[14] = 15; k[15] = 15;
    return k;
}
std::vector<int> liteDilations() {
    const int d7[7] = {1, 3, 7, 17, 41, 101, 239};
    std::vector<int> d;
    for (int i = 0; i < 7; ++i) d.push_back(d7[i]);
    for (int i = 0; i < 7; ++i) d.push_back(d7[i]);
    d.push_back(1); d.push_back(13);
    for (int i = 0; i < 7; ++i) d.push_back(d7[i]);
    return d;
}

}  // namespace

extern "C" void app_main(void) {
    run<3>("small", {3, 5, 3, 5}, {1, 2, 4, 8});
    run<8>("small", {3, 5, 3, 5}, {1, 2, 4, 8});
    run<3>("lite-shape", liteKernels(), liteDilations());
    run<3, false>("lite-shape", liteKernels(), liteDilations());
    run<8>("lite-shape", liteKernels(), liteDilations());
    printf("PROBE_DONE\n");
    fflush(stdout);
    for (;;) vTaskDelay(1000);
}
