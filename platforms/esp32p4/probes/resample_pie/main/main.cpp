// PIE resampler kernel: bit-exactness against the portable kernel (dot product at every alignment, then a whole stream), and cycles
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "audionode/player/resampler.hpp"
#include "esp_cpu.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "resample_pie.hpp"

using namespace audionode;

namespace {

// Dot products of random windows at the eight 2-byte alignments inside a 16-byte block, with full-scale and random data
bool dotExact() {
    alignas(16) static int16_t store[128];
    alignas(16) static int16_t taps[32];
    std::mt19937 gen(3);
    size_t bad = 0;
    size_t total = 0;
    for (int round = 0; round < 400; ++round) {
        for (int i = 0; i < 128; ++i) {
            const int mode = round % 4;
            store[i] = mode == 0 ? static_cast<int16_t>(gen()) : mode == 1 ? 32767 : mode == 2 ? -32768 : static_cast<int16_t>((gen() % 2) ? 32767 : -32768);
        }
        for (int i = 0; i < 32; ++i) taps[i] = round % 8 == 7 ? (i % 2 ? 2047 : -2048) : static_cast<int16_t>(static_cast<int>(gen() % 4001) - 2000);
        for (int offset = 0; offset < 8; ++offset) {
            const int16_t* x = store + 8 + offset;
            ++total;
            if (player::resampleDotPortable(x, taps) != player::resampleKernel()(x, taps)) ++bad;
        }
    }
    std::printf("RESAMPLEPIE dot product: %zu of %zu differ\n", bad, total);
    return bad == 0;
}

// Same stream through both kernels, then the cycles of one 1152-frame block at 44.1 -> 48 kHz
void streamExact(uint32_t inRate) {
    constexpr size_t kBlock = 1152;
    constexpr size_t kBlocks = 8;  // small: the probe has no PSRAM
    std::vector<int16_t> in(kBlock * kBlocks * 2);
    std::mt19937 gen(9);
    for (size_t i = 0; i < in.size(); ++i) in[i] = static_cast<int16_t>(static_cast<int>(gen() % 40001) - 20000);

    std::vector<int16_t> results[2];
    uint32_t cycles[2] = {0, 0};
    for (int pass = 0; pass < 2; ++pass) {
        player::setResampleKernel(nullptr);
        if (pass == 1) esp::registerResamplePie();
        player::Resampler r;
        r.configure(inRate, 48000, 2, kBlock);
        std::vector<int16_t> out(r.maxOutFrames(kBlock) * 2 + 16);
        for (size_t b = 0; b < kBlocks; ++b) {
            const uint32_t t0 = esp_cpu_get_cycle_count();
            const size_t n = r.process(in.data() + b * kBlock * 2, kBlock, out.data());
            cycles[pass] += esp_cpu_get_cycle_count() - t0;
            results[pass].insert(results[pass].end(), out.begin(), out.begin() + static_cast<long>(n * 2));
        }
    }
    size_t bad = results[0].size() == results[1].size() ? 0 : 1;
    for (size_t i = 0; i < results[0].size() && i < results[1].size(); ++i) bad += results[0][i] != results[1][i];
    std::printf("RESAMPLEPIE %u -> 48000 Hz: %zu of %zu samples differ; cycles per 1152-frame block portable %u, PIE %u (%.1fx)\n", static_cast<unsigned>(inRate), bad,
                results[0].size(), static_cast<unsigned>(cycles[0] / kBlocks), static_cast<unsigned>(cycles[1] / kBlocks),
                static_cast<double>(cycles[0]) / static_cast<double>(cycles[1]));
}

}  // namespace

extern "C" void app_main(void) {
    player::setResampleKernel(nullptr);
    esp::registerResamplePie();
    dotExact();
    streamExact(44100);
    streamExact(32000);
    streamExact(96000);
    std::printf("PROBE_DONE\n");
    std::fflush(stdout);
    for (;;) vTaskDelay(1000);
}
