#include <doctest.h>

#include <atomic>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/sim/live_pump.hpp"
#include "jamzero/sim/scenario.hpp"
#include "jamzero/sim/simulator.hpp"

using namespace jamzero;
using namespace jamzero::sim;

namespace {

constexpr uint32_t kCallback = 64;  // device buffer in frames

ScenarioSpec loadScenario() {
    ScenarioSpec spec;
    std::string err;
    REQUIRE_MESSAGE(loadScenarioFile("tests/scenarios/package-modes.json", spec, &err), err);
    spec.commands.clear();
    spec.durationSeconds = 60.0;
    return spec;
}

// What a device does once per period: the capture callback delivers a buffer, then the output callback asks for one
struct Device {
    LivePump& pump;
    std::vector<float> in = std::vector<float>(kCallback, 0.0f);
    std::vector<float> out = std::vector<float>(2 * kCallback, 0.0f);
    uint64_t frame = 0;

    // Runs one period; `source(i)` gives the captured sample at absolute frame i
    template <class Source>
    void period(Source source) {
        for (uint32_t i = 0; i < kCallback; ++i) in[i] = source(frame + i);
        pump.pushInput(in.data(), kCallback, 1, 0);
        pump.render(out.data(), kCallback);
        frame += kCallback;
    }
};

}  // namespace

TEST_CASE("A node fed by a live input renders the audio the device asks for, without starving") {
    network::initAooRuntime(64u << 20);
    Simulator sim(loadScenario());
    LivePump pump(sim, "bassist", true, kCallback);
    std::string err;
    REQUIRE_MESSAGE(sim.build(&err), err);
    CHECK(pump.hasLiveInput());

    Device device{pump};
    double peak = 0.0;
    for (int p = 0; p < 750; ++p) {  // one second
        device.period([](uint64_t i) { return 0.3f * std::sin(6.283185307f * 220.0f * static_cast<float>(i) / 48000.0f); });
        for (float v : device.out) peak = std::max(peak, static_cast<double>(std::abs(v)));
    }
    CHECK(peak > 0.01);
    CHECK(pump.stats().starvedFrames == 0);
    CHECK(pump.inputStats().underruns == 0);
    CHECK(pump.inputStats().droppedFrames == 0);
    CHECK(pump.stats().callbacks == 750);
}

TEST_CASE("The live path adds at most two blocks between the device input and the device output") {
    network::initAooRuntime(64u << 20);
    constexpr uint64_t kImpulseAt = 5000;
    constexpr int kPeriods = 120;

    // The same node renders once with a silent input and once with an impulse; the first difference is the impulse
    const auto render = [&](float impulse) {
        Simulator sim(loadScenario());
        LivePump pump(sim, "bassist", true, 0);
        std::string err;
        REQUIRE_MESSAGE(sim.build(&err), err);
        Device device{pump};
        std::vector<float> left;
        for (int p = 0; p < kPeriods; ++p) {
            device.period([&](uint64_t i) { return i == kImpulseAt ? impulse : 0.0f; });
            for (uint32_t i = 0; i < kCallback; ++i) left.push_back(device.out[2 * i]);
        }
        return left;
    };
    const std::vector<float> silent = render(0.0f);
    const std::vector<float> pulsed = render(1.0f);

    int64_t first = -1;
    for (size_t i = 0; i < silent.size() && first < 0; ++i) {
        if (std::abs(pulsed[i] - silent[i]) > 1e-4f) first = static_cast<int64_t>(i);
    }
    REQUIRE(first >= 0);
    const int64_t latency = first - static_cast<int64_t>(kImpulseAt);
    MESSAGE("impulse to output: " << latency << " frames (" << latency * 1000.0 / 48000.0 << " ms)");
    // The block the node waits for before processing (the margin is 0); the Audio mode adds no other delay
    CHECK(latency >= 0);
    CHECK(latency <= 2 * static_cast<int64_t>(kCallback));
}

TEST_CASE("Commands from a control thread run while the device thread renders") {
    network::initAooRuntime(64u << 20);
    Simulator sim(loadScenario());
    LivePump pump(sim, "guitarist", true, kCallback);
    std::string err;
    REQUIRE_MESSAGE(sim.build(&err), err);

    std::atomic<bool> done{false};
    std::atomic<int> accepted{0}, submitted{0};
    std::thread control([&] {
        int i = 0;
        while (!done.load()) {
            domain::Command c;
            switch (i++ % 3) {
                case 0: c = domain::Command::selectPreset(i % 2); break;
                case 1: c = domain::Command::setVolume(-6.0f - static_cast<float>(i % 4)); break;
                default: c = domain::Command::changeMode(i % 2 ? domain::DeviceMode::Audio : domain::DeviceMode::Guitar); break;
            }
            if (sim.submit("guitarist", c) == domain::CommandStatus::Ok) accepted.fetch_add(1);
            submitted.fetch_add(1);
            pump.service();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    // At least 1500 periods, and as many as the control thread needs to run a few commands (a preset on a NAM model takes
    // longer to prepare than the periods take to render: the loop is not paced)
    Device device{pump};
    uint64_t periods = 0;
    while (periods < 1500 || submitted.load() < 8) {
        device.period([](uint64_t i) { return 0.2f * std::sin(0.05f * static_cast<float>(i)); });
        ++periods;
    }
    done = true;
    control.join();
    CHECK(accepted.load() > 3);
    CHECK(pump.stats().callbacks == periods);
}
