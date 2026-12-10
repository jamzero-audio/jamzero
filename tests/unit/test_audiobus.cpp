#include <doctest.h>

#include <cmath>

#include "jamzero/audiobus/audio_bus.hpp"
#include "jamzero/dsp/db.hpp"
#include "jamzero/dsp/gain.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/signals.hpp"
#include "test_helpers.hpp"

using namespace jamzero;
using namespace jamzero::audiobus;
using jamzero::testing::Buf;
namespace tk = jamzero::testkit;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;

InputSpec local(StreamId id, uint32_t channels = 1) {
    InputSpec s;
    s.id = id;
    s.name = "in" + std::to_string(id);
    s.channels = channels;
    return s;
}

InputSpec network(StreamId id, uint32_t channels = 1) {
    InputSpec s = local(id, channels);
    s.origin = InputOrigin::Network;
    return s;
}

// Feeds a constant value to an input
void feedConst(AudioBus& bus, StreamId id, uint32_t channels, float value) {
    Buf b(channels, kBlock);
    for (uint32_t c = 0; c < channels; ++c) std::fill(b.ch(c).begin(), b.ch(c).end(), value);
    REQUIRE(bus.submitInput(id, b.cblock()));
}

// Runs n blocks with constant inputs and returns the last master block
Buf settle(AudioBus& bus, const std::vector<std::pair<StreamId, float>>& inputs, int blocks = 20) {
    Buf master(2, kBlock);
    for (int i = 0; i < blocks; ++i) {
        for (const auto& in : inputs) feedConst(bus, in.first, 1, in.second);
        AudioBlock out = master.block();
        bus.process(out);
    }
    return master;
}

}  // namespace

TEST_CASE("independent inputs are summed into a stereo master") {
    RoutingSpec spec;
    spec.inputs = {local(1), network(2)};
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));

    const Buf m = settle(bus, {{1, 0.1f}, {2, 0.2f}});
    CHECK(m.ch(0)[10] == doctest::Approx(0.3f));
    CHECK(m.ch(1)[10] == doctest::Approx(0.3f));
}

TEST_CASE("per-stream gain is smoothed and reaches the target") {
    RoutingSpec spec;
    spec.inputs = {local(1)};
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));
    settle(bus, {{1, 0.5f}});

    bus.setInputGainDb(1, -6.0206f);
    Buf master(2, kBlock);
    feedConst(bus, 1, 1, 0.5f);
    AudioBlock out = master.block();
    bus.process(out);
    // First block after the change: still ramping, not yet at the target and not a hard step
    CHECK(master.ch(0)[0] > 0.26f);
    CHECK(master.ch(0)[0] <= 0.5f);

    const Buf settled = settle(bus, {{1, 0.5f}}, 40);
    CHECK(settled.ch(0)[0] == doctest::Approx(0.25f).epsilon(0.01));
}

TEST_CASE("muting an input silences it without touching the others") {
    RoutingSpec spec;
    spec.inputs = {local(1), local(2)};
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));
    bus.setInputMuted(1, true);
    const Buf m = settle(bus, {{1, 0.5f}, {2, 0.1f}}, 40);
    CHECK(m.ch(0)[0] == doctest::Approx(0.1f).epsilon(0.01));
}

TEST_CASE("pan law keeps the near channel at unity") {
    RoutingSpec spec;
    spec.inputs = {local(1)};
    spec.inputs[0].pan = 1.0f;
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));
    const Buf m = settle(bus, {{1, 0.4f}});
    CHECK(m.ch(0)[0] == doctest::Approx(0.0f).epsilon(1e-3));
    CHECK(m.ch(1)[0] == doctest::Approx(0.4f));
}

TEST_CASE("non-monitored inputs are processed but not heard locally") {
    RoutingSpec spec;
    spec.inputs = {local(1)};
    spec.inputs[0].monitor = false;
    spec.inputs[0].sendToNetwork = true;
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));
    const Buf m = settle(bus, {{1, 0.4f}});
    CHECK(m.ch(0)[0] == 0.0f);

    ConstAudioBlock processed;
    REQUIRE(bus.processedInput(1, processed));
    CHECK(processed.channels[0][0] == doctest::Approx(0.4f));
}

TEST_CASE("master gain, mute and limiter act on the final mix") {
    RoutingSpec spec;
    spec.inputs = {local(1)};
    spec.masterGainDb = -6.0206f;
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));
    Buf m = settle(bus, {{1, 0.5f}}, 40);
    CHECK(m.ch(0)[0] == doctest::Approx(0.25f).epsilon(0.01));

    bus.setMasterGainDb(12.0f);
    m = settle(bus, {{1, 0.9f}}, 200);
    CHECK(tk::peak(m.ch(0)) <= dsp::dbToLinear(-0.5f) + 1e-4);
    CHECK(bus.limiterMinGain() < 1.0f);

    bus.setMasterMuted(true);
    m = settle(bus, {{1, 0.9f}}, 40);
    CHECK(tk::peak(m.ch(0)) < 1e-4);
}

TEST_CASE("a missing network block is concealed, a long gap fades to silence") {
    RoutingSpec spec;
    spec.inputs = {network(5)};
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));
    settle(bus, {{5, 0.5f}});

    // The steady level goes on through the missing block (Concealer; test_concealment covers tones and notes)
    Buf master(2, kBlock);
    AudioBlock out = master.block();
    bus.process(out);
    CHECK(master.ch(0)[0] == doctest::Approx(0.5f).epsilon(0.05));
    CHECK(master.ch(0)[kBlock - 1] == doctest::Approx(0.5f).epsilon(0.05));

    // Held 10 ms, faded over 10 ms: silent after 20 ms
    for (int i = 0; i < 16; ++i) {
        AudioBlock o = master.block();
        bus.process(o);
    }
    CHECK(tk::peak(master.ch(0)) == 0.0);
    CHECK(bus.inputStats(5).blocksMissed >= 17);
}

TEST_CASE("a missing local block is faded out once, then replaced by silence") {
    RoutingSpec spec;
    spec.inputs = {local(5)};
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));
    settle(bus, {{5, 0.5f}});

    Buf master(2, kBlock);
    AudioBlock out = master.block();
    bus.process(out);
    CHECK(master.ch(0)[0] == doctest::Approx(0.5f).epsilon(0.05));
    CHECK(master.ch(0)[kBlock - 1] < 0.05f);

    AudioBlock out2 = master.block();
    bus.process(out2);
    CHECK(tk::peak(master.ch(0)) == 0.0);
}

TEST_CASE("unknown or mismatched submissions are refused") {
    RoutingSpec spec;
    spec.inputs = {local(1, 1)};
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));
    Buf stereo(2, kBlock), mono(1, kBlock);
    CHECK_FALSE(bus.submitInput(99, mono.cblock()));
    CHECK_FALSE(bus.submitInput(1, stereo.cblock()));
    CHECK(bus.submitInput(1, mono.cblock()));
    CHECK_FALSE(bus.setInputGainDb(99, 0.0f));
    CHECK(bus.hasInput(1));
    CHECK_FALSE(bus.hasInput(99));
}

TEST_CASE("processors can be installed on local inputs only") {
    RoutingSpec spec;
    spec.inputs = {local(1), network(2)};
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));

    dsp::Gain g(-6.0206f);
    g.prepare(kRate, kBlock);
    g.reset();
    CHECK(bus.swapInputProcessor(1, &g));
    CHECK_FALSE(bus.swapInputProcessor(2, &g));  // network streams never get guitar DSP
    CHECK_FALSE(bus.swapInputProcessor(77, &g));

    const Buf m = settle(bus, {{1, 0.5f}}, 10);
    CHECK(m.ch(0)[0] == doctest::Approx(0.25f).epsilon(0.02));
}

TEST_CASE("configure rejects invalid graphs") {
    AudioBus bus;
    RoutingSpec dup;
    dup.inputs = {local(1), local(1)};
    std::string err;
    CHECK_FALSE(bus.configure(dup, kRate, kBlock, &err));
    CHECK_FALSE(err.empty());
}
