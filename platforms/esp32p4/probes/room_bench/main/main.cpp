// Room bench on the ESP32-P4 (tests/bench/room_bench.cpp): 2, 3 and 4 members, AoO in PSRAM as in the firmware
#include <cstdio>
#include <initializer_list>

#include "esp_heap_caps.h"
#include "esp_private/esp_clk.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jamzero/network/aoo_runtime.hpp"
#include "room_bench.hpp"

namespace {

// The firmware's AoO allocator (main.cpp): every AoO block in PSRAM
void* aooPsramAlloc(void* ptr, size_t oldSize, size_t newSize) {
    if (newSize == 0) {
        if (ptr && oldSize) heap_caps_free(ptr);
        return nullptr;
    }
    if (oldSize == 0) return heap_caps_malloc(newSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return heap_caps_realloc(ptr, newSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

}  // namespace

extern "C" void app_main() {
    std::printf("ROOMBENCH cpu %d MHz, internal free %u, PSRAM free %u\n", esp_clk_cpu_freq() / 1000000,
                static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)), static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    jamzero::network::initAooRuntime(1u << 20, aooPsramAlloc);
#ifdef ROOMBENCH_QUICK
    // A short room of four in each PCM format on the wire
    for (int bits : {16, 24, 32}) jamzero::bench::runRoomBench(4, 1.0, bits);
#else
    for (int members = 2; members <= 4; ++members) jamzero::bench::runRoomBench(members, 5.0);
#endif
    std::printf("ROOMBENCH internal free %u\nPROBE_DONE\n", static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    for (;;) vTaskDelay(portMAX_DELAY);
}
