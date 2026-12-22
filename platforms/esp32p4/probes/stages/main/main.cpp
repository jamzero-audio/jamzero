// Cycles per 64-sample block of every effect type, alone, at its default settings: the same figures on the emulator and on the board
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "esp_cpu.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jamzero/dsp/stage_registry.hpp"
#include "jamzero/guitar/effect_table.hpp"

using namespace jamzero;

namespace {
constexpr uint32_t kBlock = 64;
constexpr int kWarm = 400, kTimed = 400;  // blocks

// One second of input made beforehand: hiss at -100 dBFS (a guitar at rest, after the noise reduction), or that and a plucked 110 Hz note twice a second
std::vector<float> makeInput(bool notes) {
    std::vector<float> x(48000 / kBlock * kBlock);
    uint32_t seed = 1;
    for (size_t i = 0; i < x.size(); ++i) {
        seed = seed * 1664525u + 1013904223u;
        x[i] = 0.00001f * static_cast<float>(static_cast<int32_t>(seed)) / 2147483648.0f * 1.7f;
        const float t = static_cast<float>(i % 24000) / 48000.0f;
        if (notes) x[i] += 0.25f * std::exp(-4.0f * t) * (std::sin(691.15f * t) + 0.5f * std::sin(2.0f * 691.15f * t));
    }
    return x;
}

struct Cost {
    float mean = 0, worst = 0;  // % of a block
};

// One block with the interrupts off, for tools/p4_cost.py to follow instruction by instruction (it stops at this function)
extern "C" __attribute__((noinline)) void tracedBlock(dsp::StageEffect* fx, AudioBlock* io, const dsp::StageParams* params) {
    fx->process(*io, *io, *params);
}

Cost run(dsp::StageEffect& fx, const dsp::StageParams& params, const std::vector<float>& in, bool traced = false) {
    static float left[kBlock], right[kBlock];
    fx.reset();
    uint64_t sum = 0;
    uint32_t worst = 0;
    for (int b = 0; b < kWarm + kTimed; ++b) {
        const float* from = in.data() + static_cast<size_t>(b) * kBlock % in.size();
        std::copy_n(from, kBlock, left);
        std::copy_n(from, kBlock, right);
        float* channels[2] = {left, right};
        AudioBlock io{channels, 2, kBlock, static_cast<uint64_t>(b) * kBlock};
        const uint32_t start = esp_cpu_get_cycle_count();
        fx.process(io, io, params);
        const uint32_t cycles = esp_cpu_get_cycle_count() - start;
        if (traced && b >= kWarm + kTimed - 2) {
            portDISABLE_INTERRUPTS();
            tracedBlock(&fx, &io, &params);
            portENABLE_INTERRUPTS();
        }
        if (b < kWarm) continue;
        sum += cycles;
        worst = std::max(worst, cycles);
    }
    constexpr float kBudget = 400e6f * kBlock / 48000.0f / 100.0f;
    return {static_cast<float>(sum) / kTimed / kBudget, static_cast<float>(worst) / kBudget};
}
}  // namespace

extern "C" void app_main() {
    // One type alone, at rest, when tools/p4_cost.py wrote a mark and its number at 0x9000 of the image (a board has its settings there: all of them)
    uint32_t mark[2] = {}, only = UINT32_MAX;
    esp_flash_read(nullptr, mark, 0x9000, sizeof(mark));
    if (mark[0] == 0x31474154) only = mark[1];
    const auto rest = makeInput(false), notes = makeInput(only == UINT32_MAX);
    for (int i = 1; i < static_cast<int>(dsp::StageType::Count); ++i) {
        if (only != UINT32_MAX && only != static_cast<uint32_t>(i)) continue;
        const auto type = static_cast<dsp::StageType>(i);
        if (!dsp::stageTypeBuilt(type)) continue;
        const auto stage = guitar::defaultStage(type);
        const size_t internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        auto fx = dsp::makeStageEffect(type);
        fx->prepare(48000, kBlock);
        const size_t usedInternal = internal - heap_caps_get_free_size(MALLOC_CAP_INTERNAL), usedPsram = psram - heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        const Cost quiet = run(*fx, stage.params, rest, only != UINT32_MAX), played = only == UINT32_MAX ? run(*fx, stage.params, notes) : Cost{};
        printf("STAGE %-16s rest %5.2f worst %5.2f  notes %5.2f worst %5.2f  internal %u psram %u\n", guitar::stageTypeInfo(type).id, quiet.mean,
               quiet.worst, played.mean, played.worst, static_cast<unsigned>(usedInternal), static_cast<unsigned>(usedPsram));
        vTaskDelay(1);
    }
    printf("PROBE_DONE\n");
    while (true) vTaskDelay(1000);
}
