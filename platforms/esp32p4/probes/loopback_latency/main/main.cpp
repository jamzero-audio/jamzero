// Loopback probe: a cable from the shield's output to its input. The output is the input copied (sample n of the input
// goes out as sample n of the output, as in a node's local monitoring with no processing) at half level, plus an impulse
// every second: each pass round the loop comes back one round trip later, so the distance between the impulse written
// and its echoes counts the whole path in samples: output DMA queue, DAC, cable, ADC, input DMA.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "esp_shield.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jamzero/device/audio_shield.hpp"

using namespace jamzero;

namespace {

constexpr uint32_t kRate = 48000, kBlock = 64, kChannels = 2;
constexpr float kFull = 2147483648.0f;

struct Run {
    uint32_t dmaBuffers;
    device::InputMode mode;
};

// One measurement: `seconds` impulses; prints each echo's delay from the impulse (samples, peak with parabolic refinement)
void measure(esp::EspI2sPort& port, uint32_t seconds) {
    std::vector<int32_t> buf(kBlock * kChannels);
    // Settle: let the queues fill
    for (int i = 0; i < 200; ++i) {
        port.read(buf.data(), kBlock);
        std::memset(buf.data(), 0, buf.size() * sizeof(int32_t));
        port.write(buf.data(), kBlock);
    }
    std::vector<float> hist(4096, 0.0f);  // the input since the impulse (mono, left)
    uint64_t index = 0;                    // input sample index = output sample index
    uint64_t impulseAt = 0;
    bool armed = false;
    size_t filled = 0;
    std::vector<double> first, second;
    float peakFirst = 0;
    for (uint32_t s = 0; s < seconds;) {
        if (!port.read(buf.data(), kBlock)) continue;
        // Record the input after an impulse
        for (uint32_t i = 0; i < kBlock; ++i) {
            const float x = static_cast<float>(buf[i * kChannels]) / kFull;
            if (armed && filled < hist.size()) hist[filled++] = x;
        }
        // Passthrough at half level, then the impulse at the start of a block once a second
        for (uint32_t i = 0; i < kBlock * kChannels; ++i) buf[i] = static_cast<int32_t>(static_cast<float>(buf[i]) * 0.5f);
        if (index % kRate == 0) {
            buf[0] = buf[1] = static_cast<int32_t>(0.7f * kFull);
            impulseAt = index;
            armed = true;
            filled = 0;
        }
        port.write(buf.data(), kBlock);
        index += kBlock;
        // A second later: find the echoes in what was recorded
        if (armed && filled == hist.size()) {
            armed = false;
            ++s;
            // Recorded sample k is input sample impulseAt + k ... but recording started with the block after the impulse's
            // read, i.e. at input index impulseAt + kBlock
            const uint64_t base = impulseAt + kBlock;
            double echo[2] = {-1, -1};
            float amp[2] = {0, 0};
            size_t from = 0;
            for (int e = 0; e < 2; ++e) {
                size_t best = from;
                for (size_t k = from; k < hist.size(); ++k) if (std::fabs(hist[k]) > std::fabs(hist[best])) best = k;
                if (e == 1 && echo[0] >= 0) {
                    // The second echo: search after the first, one round trip later
                }
                const float a = std::fabs(hist[best]);
                if (a < 0.003f) break;
                double frac = 0;
                if (best > 0 && best + 1 < hist.size()) {
                    const double y0 = std::fabs(hist[best - 1]), y1 = a, y2 = std::fabs(hist[best + 1]);
                    const double d = y0 - 2 * y1 + y2;
                    if (d != 0) frac = 0.5 * (y0 - y2) / d;
                }
                echo[e] = static_cast<double>(base + best - impulseAt) + frac;
                amp[e] = a;
                from = best + 32;  // past this pulse
                // The next echo is the largest pulse after this one
            }
            if (echo[0] >= 0) {
                first.push_back(echo[0]);
                peakFirst = amp[0];
            }
            if (echo[1] >= 0) second.push_back(echo[1] - echo[0]);
            std::printf("    impulse %u: echo at %.2f samples (%.3f ms, peak %.3f)", static_cast<unsigned>(s), echo[0], echo[0] / 48.0, amp[0]);
            if (echo[1] >= 0) std::printf(", next pass %.2f samples later (peak %.3f)", echo[1] - echo[0], amp[1]);
            std::printf("\n");
        }
    }
    if (!first.empty()) {
        double lo = first[0], hi = first[0], sum = 0;
        for (double v : first) { lo = std::min(lo, v); hi = std::max(hi, v); sum += v; }
        std::printf("  ROUND TRIP: mean %.2f samples = %.3f ms (min %.2f, max %.2f), first echo peak %.3f\n", sum / first.size(),
                    sum / first.size() / 48.0, lo, hi, peakFirst);
    }
}

}  // namespace

extern "C" void app_main() {
    vTaskPrioritySet(nullptr, configMAX_PRIORITIES - 2);
    std::printf("\nLOOPBACK PROBE: cable from the shield's output to its input\n");
    esp::EspI2cBus i2c;
    esp::EspBoardPins pins;
    esp::EspDelay delay;
    std::string error;
    if (!i2c.init(&error) || !pins.init()) {
        std::printf("I2C init failed: %s\n", error.c_str());
        return;
    }
    const Run runs[] = {{4, device::InputMode::Line}, {3, device::InputMode::Line}, {2, device::InputMode::Line},
                        {4, device::InputMode::Instrument}, {2, device::InputMode::Instrument}};
    for (const Run& r : runs) {
        esp::EspI2sPort port(kRate, kBlock);
        port.setDmaBuffers(r.dmaBuffers);
        if (!port.start()) {
            std::printf("I2S start failed\n");
            return;
        }
        device::AudioShield shield(i2c, pins, delay);
        device::AudioShieldConfig cfg;
        cfg.inputMode = r.mode;
        if (!shield.begin(cfg)) {
            std::printf("ES8388 not started\n");
            return;
        }
        shield.setOutputVolumeDb(0.0f);
        std::printf("RUN: %u DMA buffers of %u frames, input %s\n", static_cast<unsigned>(r.dmaBuffers), static_cast<unsigned>(kBlock),
                    r.mode == device::InputMode::Line ? "line" : "instrument");
        measure(port, 8);
        const auto st = port.stats();
        std::printf("  i2s: rx overruns %llu, tx timeouts %llu\n", static_cast<unsigned long long>(st.rxOverruns),
                    static_cast<unsigned long long>(st.txTimeouts));
        shield.shutdown();
        port.stop();
    }
    std::printf("LOOPBACK PROBE DONE\n");
}
