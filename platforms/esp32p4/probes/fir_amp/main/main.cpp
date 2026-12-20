// FIR amp on the ESP32-P4: error against the reference model (44.1 kHz) and cycles per 64-sample block (48 kHz), per synthetic profile
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <vector>

#include "esp_cpu.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "fir_amp_stage.hpp"
#include "fir_amp_stage_p4.hpp"
#include "jamzero/dsp/fft.hpp"
#include "jamzero/dsp/noise_reducer.hpp"
#include "jamzero/guitar/neural_model.hpp"

using namespace jamzero;
using namespace jamzero::guitar;

namespace {

#define EMBEDDED(name)                                                                          \
    extern const char name##_json[] asm("_binary_fir_amp_" #name "_json_start");                \
    extern const uint8_t name##_f32[] asm("_binary_golden_fir_amp_" #name "_f32_start");
EMBEDDED(crunch)
EMBEDDED(lead)
EMBEDDED(clean)
EMBEDDED(direct)

constexpr size_t kSamples = 16384;
constexpr uint32_t kBlock = 64;

// Cycles of `f`, the best and the mean of `reps` runs
template <class F>
void timeIt(const char* name, int reps, F&& f) {
    uint32_t best = UINT32_MAX;
    uint64_t sum = 0;
    for (int i = 0; i < reps; ++i) {
        const uint32_t t0 = esp_cpu_get_cycle_count();
        f();
        const uint32_t c = esp_cpu_get_cycle_count() - t0;
        best = std::min(best, c);
        sum += c;
    }
    printf("FIRAMP %s: best %lu, mean %lu cycles\n", name, static_cast<unsigned long>(best), static_cast<unsigned long>(sum / reps));
}

void runCase(const char* name, const char* json, const uint8_t* golden) {
    std::vector<float> in(kSamples), ref(kSamples), out(kSamples);
    std::memcpy(in.data(), golden, kSamples * sizeof(float));
    std::memcpy(ref.data(), golden + kSamples * sizeof(float), kSamples * sizeof(float));
    std::string error;
    {
        auto m = loadNeuralModel(std::string_view(json), &error, WaveNetPrecision::BuildDefault, 44100);
        if (!m) {
            printf("FIRAMP %s: %s\n", name, error.c_str());
            return;
        }
        const size_t lag = m->info().engineCost.latencySamples;
        for (size_t p = 0; p < kSamples; p += kBlock) m->process(in.data() + p, out.data() + p, kBlock);
        double e = 0.0, r = 0.0;
        for (size_t i = 0; i + lag < kSamples; ++i) {
            const double d = static_cast<double>(out[i + lag]) - ref[i];
            e += d * d;
            r += static_cast<double>(ref[i]) * ref[i];
        }
        printf("FIRAMP %s: error %.1f dB against the reference\n", name, 10.0 * std::log10(e / r));
        vTaskDelay(1);
    }
    for (const uint32_t block : {64u, 32u}) {
        auto m = loadNeuralModel(std::string_view(json), &error, WaveNetPrecision::BuildDefault, 48000);
        uint32_t worst = 0;
        uint64_t sum = 0;
        size_t blocks = 0;
        for (size_t p = 0; p < kSamples; p += block) {
            const uint32_t t0 = esp_cpu_get_cycle_count();
            m->process(in.data() + p, out.data() + p, block);
            const uint32_t c = esp_cpu_get_cycle_count() - t0;
            if (p < 1024) continue;  // cold caches
            worst = std::max(worst, c);
            sum += c;
            ++blocks;
        }
        const double mean = static_cast<double>(sum) / static_cast<double>(blocks);
        const double budget = 400e6 * block / 48000.0;
        printf("FIRAMP %s: %lu samples: mean %.0f cycles (%.1f%% of a block), worst %lu (%.1f%%)\n", name, static_cast<unsigned long>(block), mean,
               100.0 * mean / budget, static_cast<unsigned long>(worst), 100.0 * worst / budget);
        vTaskDelay(1);
    }
}

void fftParts() {
    dsp::RealFft fft(128);
    dsp::AlignedFloats time(128), work(128), acc(128), a(128 * 10), b(128 * 10);
    for (size_t i = 0; i < 128; ++i) time[i] = std::sin(0.3f * static_cast<float>(i));
    timeIt("fft forward 128", 50, [&] { fft.forward(time.data(), a.data(), work.data()); });
    timeIt("10 spectra multiplied", 50, [&] { for (size_t j = 0; j < 10; ++j) fft.multiplyAccumulate(a.data() + 128 * j, b.data() + 128 * j, acc.data()); });
    timeIt("10 spectra multiplied, ring", 50, [&] { fft.multiplyAccumulateRing(a.data(), 10, 3, b.data(), 10, acc.data()); });
    timeIt("fft inverse 128", 50, [&] { fft.inverse(acc.data(), time.data(), work.data()); });
}

// The P4's tube stage against the portable one: the same output within rounding, and the cycles of both
void stageKernel() {
    const firamp::Curve curve{0.423f, 2.16f, 0.29f, 0.232f, 1.18f, 0.53f};
    const firamp::Decimator filter = firamp::Decimator::design({0.0065f, 0.013f, 0.0065f, -1.66f, 0.686f}, {0.0071f, 0.0142f, 0.0071f, -1.83f, 0.858f}, 16);
    constexpr int kGroups = 512;
    std::vector<float> out[2];
    for (int which = 0; which < 2; ++which) {
        if (which == 1) esp::registerFirAmpStageP4();
        std::array<float, 4> state{};
        std::array<float, 2> before{};
        uint64_t cycles = 0;
        for (int g = 0; g < kGroups; ++g) {
            float x[4], y[4];
            // From well under the knee to far into the clipping
            for (int i = 0; i < 4; ++i) x[i] = 6.0f * std::sin(0.071f * static_cast<float>(4 * g + i)) * std::sin(0.0031f * static_cast<float>(4 * g + i));
            const float drive = 0.6f + 0.3f * std::sin(0.02f * static_cast<float>(g)), next = 0.6f + 0.3f * std::sin(0.02f * static_cast<float>(g + 1));
            const uint32_t t0 = esp_cpu_get_cycle_count();
            firamp::runStage(curve, filter, state, {drive, (next - drive) / 64.0f}, {1.0f / drive, (1.0f / next - 1.0f / drive) / 64.0f}, x, nullptr, before, y);
            cycles += esp_cpu_get_cycle_count() - t0;
            out[which].insert(out[which].end(), y, y + 4);
        }
        printf("FIRAMP stage, %s: %lu cycles per sample\n", which == 0 ? "portable" : "P4 kernel", static_cast<unsigned long>(cycles / (4 * kGroups)));
    }
    float worst = 0.0f, peak = 0.0f;
    for (size_t i = 0; i < out[0].size(); ++i) {
        worst = std::max(worst, std::fabs(out[0][i] - out[1][i]));
        peak = std::max(peak, std::fabs(out[0][i]));
    }
    printf("FIRAMP stage, P4 kernel against portable: largest difference %.3g, peak %.3g: %s\n", worst, peak, worst < 2e-5f * peak ? "OK" : "FAILED");
}

void noiseReducer() {
    dsp::NoiseReducerCore core;
    core.allocate(960, 960);
    const auto settings = dsp::NoiseReducerCore::settingsFor(1.0, 48000);
    float x[kBlock];
    for (uint32_t i = 0; i < kBlock; ++i) x[i] = 0.01f * std::sin(0.1f * static_cast<float>(i));
    timeIt("noise reduction, 64 samples", 50, [&] { core.process(settings, x, x, kBlock); });
}

}  // namespace

extern "C" void app_main(void) {
    fftParts();
    noiseReducer();
    stageKernel();
    runCase("crunch", crunch_json, crunch_f32);
    runCase("lead", lead_json, lead_f32);
    runCase("clean", clean_json, clean_f32);
    runCase("direct", direct_json, direct_f32);
    printf("PROBE_DONE\n");
    fflush(stdout);
    for (;;) vTaskDelay(1000);
}
