#include <doctest.h>

#include <cmath>
#include <vector>

#include "jamzero/device/audio_shield.hpp"
#include "jamzero/device/i2s_audio_device.hpp"
#include "jamzero/sim/es8388_model.hpp"
#include "jamzero/sim/shield_rig.hpp"
#include "jamzero/sim/virtual_audio.hpp"

using namespace jamzero;
using namespace jamzero::sim;
namespace es = jamzero::device::es8388;

namespace {

constexpr uint32_t kBlock = 64;

// A shield on the bench: a 1 kHz sine at the jack (1.0 = `volts` peak), the analog output captured across the load
struct Bench {
    SineInput jack;
    CaptureOutput analog{2, 48000 * 4};
    ShieldRig rig;
    std::vector<float> in[2];
    std::vector<float> out[2];
    float* inPtr[2];
    float* outPtr[2];

    static ShieldRigConfig makeConfig(double volts, double load, bool noise) {
        ShieldRigConfig c;
        c.board.sourcePeakVolts = volts;
        c.board.loadOhms = load;
        c.board.noise = noise;
        return c;
    }

    explicit Bench(ShieldRigConfig config, double amplitude = 1.0)
        : jack(2, 1000.0, amplitude, 48000), rig(config, jack, &analog) {
        for (int c = 0; c < 2; ++c) {
            in[c].assign(kBlock, 0.0f);
            out[c].assign(kBlock, 0.0f);
            inPtr[c] = in[c].data();
            outPtr[c] = out[c].data();
        }
    }

    // One audio block: capture from the jack, play the same samples back
    float runBlock(bool loopback) {
        AudioBlock block{inPtr, 2, kBlock, 0};
        rig.input().read(block);
        float peak = 0.0f;
        for (uint32_t i = 0; i < kBlock; ++i) peak = std::max(peak, std::fabs(in[0][i]));
        if (loopback) rig.output().write(ConstAudioBlock(inPtr, 2, kBlock, 0));
        return peak;
    }

    // Runs blocks and returns the peak of the last capture block
    float run(int blocks, bool loopback = false) {
        float peak = 0.0f;
        for (int i = 0; i < blocks; ++i) peak = runBlock(loopback);
        return peak;
    }
};

double dbOf(double ratio) { return 20.0 * std::log10(ratio); }

}  // namespace

TEST_CASE("startup follows the guide: no sequence violation, settled input, readable registers") {
    Bench b(Bench::makeConfig(1.0, 32.0, false));
    std::string error;
    REQUIRE(b.rig.begin(&error));
    const auto& codec = b.rig.board().codec();
    CHECK(codec.events().sequenceViolations == 0);
    CHECK(codec.events().inputUnsettled == 0);
    CHECK(codec.clocksAndFormatsValid());
    CHECK(codec.adcRunning(0));
    CHECK(codec.dacRunning(1));
    CHECK(b.rig.board().controlTimeMs() >= 700.0);
    CHECK(b.rig.shield().inputMode() == device::InputMode::Line);
}

TEST_CASE("fading the ADC in before the input bias settles is detected") {
    ShieldRigConfig config = Bench::makeConfig(1.0, 32.0, false);
    config.shield.inputSettleMs = 0;
    Bench b(config);
    REQUIRE(b.rig.begin());
    CHECK(b.rig.board().codec().events().inputUnsettled == 1);
}

TEST_CASE("a missing codec fails startup instead of hanging") {
    ShieldRigConfig config = Bench::makeConfig(1.0, 32.0, false);
    config.board.codecPresent = false;
    Bench b(config);
    std::string error;
    CHECK_FALSE(b.rig.begin(&error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("register encodings") {
    CHECK(device::Es8388::pgaCode(0.0f) == 0);
    CHECK(device::Es8388::pgaCode(24.0f) == 8);
    CHECK(device::Es8388::pgaCode(40.0f) == 8);
    CHECK(device::Es8388::pgaCode(-3.0f) == 0);
    CHECK(device::Es8388::digitalVolumeCode(0.0f) == 0);
    CHECK(device::Es8388::digitalVolumeCode(-6.0f) == 12);
    CHECK(device::Es8388::digitalVolumeCode(-96.0f) == es::kVolumeOff);
    CHECK(device::Es8388::outputVolumeCode(0.0f) == 0x1E);
    CHECK(device::Es8388::outputVolumeCode(4.5f) == 0x21);
    CHECK(device::Es8388::outputVolumeCode(-45.0f) == 0);
    CHECK(device::Es8388::outputVolumeCode(-100.0f) == 0);
}

TEST_CASE("instrument mode reaches the ADC at the simulated level") {
    // 0.5 V peak guitar: -0.09 dB through the buffer, ADC full scale 1.414 V
    Bench b(Bench::makeConfig(1.0, 32.0, false), 0.5);
    REQUIRE(b.rig.begin());
    REQUIRE(b.rig.shield().setInputMode(device::InputMode::Instrument));
    const float peak = b.run(40);
    const double expected = 0.5 * std::pow(10.0, -0.09 / 20.0) / 1.41421356;
    CHECK(peak == doctest::Approx(expected).epsilon(0.02));
}

TEST_CASE("instrument mode adds PGA gain and takes it back with the ADC volume, line mode has neither") {
    Bench b(Bench::makeConfig(1.0, 32.0, false), 0.5);
    REQUIRE(b.rig.begin());
    const auto& codec = b.rig.board().codec();
    CHECK(codec.pgaDb(0) == doctest::Approx(0.0));
    CHECK(codec.adcVolumeDb(0) == doctest::Approx(0.0));
    REQUIRE(b.rig.shield().setInputMode(device::InputMode::Instrument));
    CHECK(codec.pgaDb(0) == doctest::Approx(3.0));
    CHECK(codec.pgaDb(1) == doctest::Approx(3.0));
    CHECK(codec.adcVolumeDb(0) == doctest::Approx(-3.0));
    CHECK(codec.adcVolumeDb(1) == doctest::Approx(-3.0));
    REQUIRE(b.rig.shield().setInputMode(device::InputMode::Line));
    CHECK(codec.pgaDb(0) == doctest::Approx(0.0));
    CHECK(codec.adcVolumeDb(0) == doctest::Approx(0.0));
    CHECK(codec.events().inputClicks == 0);
}

TEST_CASE("line mode attenuates by 16.4 dB and the PGA adds back its gain") {
    Bench b(Bench::makeConfig(4.0, 32.0, false), 1.0);  // 4 V peak line signal
    REQUIRE(b.rig.begin());
    const float line = b.run(40);
    CHECK(line == doctest::Approx(4.0 * std::pow(10.0, -16.39 / 20.0) / 1.41421356).epsilon(0.02));

    REQUIRE(b.rig.shield().setInputGainDb(6.0f));
    const float boosted = b.run(40);
    CHECK(dbOf(boosted / line) == doctest::Approx(6.0).epsilon(0.02));
}

TEST_CASE("a hot instrument input clips in the buffer and then at the ADC") {
    Bench b(Bench::makeConfig(3.0, 32.0, false), 1.0);  // 3 V peak into the instrument input
    REQUIRE(b.rig.begin());
    REQUIRE(b.rig.shield().setInputMode(device::InputMode::Instrument));
    const float peak = b.run(40);
    // Clipped at the ADC's full scale, then lowered by the ADC volume that cancels the instrument PGA (-3 dB)
    CHECK(peak == doctest::Approx(std::pow(10.0, -3.0 / 20.0)).epsilon(0.01));
    CHECK(b.rig.board().stats().adcClippedFrames > 0);
    CHECK(b.rig.board().stats().inputPeakVolts <= 1.661f);
}

TEST_CASE("headphone level depends on the load as in the ngspice report") {
    struct Case {
        double load;
        double expectedDb;
    };
    // Level of a 0 dBFS sine relative to the unloaded 1.414 V peak
    for (const Case c : {Case{16.0, -5.5}, Case{32.0, -3.2}, Case{300.0, -0.5}, Case{10000.0, -0.1}}) {
        Bench b(Bench::makeConfig(1.0, c.load, false), 1.0);
        REQUIRE(b.rig.begin());
        // A full-scale digital sine straight into the DAC
        SineInput digital(2, 1000.0, 1.0, 48000);
        for (int i = 0; i < 40; ++i) {
            AudioBlock block{b.outPtr, 2, kBlock, 0};
            digital.read(block);
            b.rig.output().write(ConstAudioBlock(b.outPtr, 2, kBlock, 0));
        }
        const double peak = b.rig.board().stats().outputPeakVolts;
        CHECK(dbOf(peak / 1.41421356) == doctest::Approx(c.expectedDb).epsilon(0.05));
    }
}

TEST_CASE("output volume and mute ramp without clicks, raw register writes do click") {
    Bench b(Bench::makeConfig(1.0, 32.0, false), 0.5);
    REQUIRE(b.rig.begin());
    b.run(40, true);
    const double before = b.rig.board().stats().outputPeakVolts;

    REQUIRE(b.rig.shield().setOutputVolumeDb(-12.0f));
    b.run(40, true);
    const double after = b.rig.board().stats().outputPeakVolts;
    CHECK(dbOf(after / before) == doctest::Approx(-12.0).epsilon(0.03));
    CHECK(b.rig.board().codec().events().outputClicks == 0);

    REQUIRE(b.rig.shield().setOutputMuted(true));
    b.run(40, true);
    CHECK(b.rig.board().stats().outputPeakVolts < 1e-4f);
    CHECK(b.rig.board().codec().events().outputClicks == 0);
    REQUIRE(b.rig.shield().setOutputMuted(false));
    b.run(40, true);
    CHECK(b.rig.board().stats().outputPeakVolts == doctest::Approx(after).epsilon(0.05));
    CHECK(b.rig.board().codec().events().outputClicks == 0);

    // Straight to a 24 dB lower driver volume while playing, the way a naive driver would
    auto& i2c = b.rig.board().i2c();
    CHECK(i2c.writeRegister(es::kAddress, es::kLout1Volume, 0x08));
    CHECK(b.rig.board().codec().events().outputClicks == 1);
}

TEST_CASE("changing the input mode through the shield is click free, flipping the pin under a live ADC is not") {
    Bench b(Bench::makeConfig(1.0, 32.0, false), 0.2);
    REQUIRE(b.rig.begin());
    b.run(40);
    REQUIRE(b.rig.shield().setInputMode(device::InputMode::Instrument));
    b.run(40);
    CHECK(b.rig.board().stats().audibleModeSteps == 0);
    CHECK(b.rig.board().codec().events().inputClicks == 0);
    CHECK(b.rig.board().stats().lineModeSwitches == 1);  // the boot pull-up state is line mode

    b.rig.board().pins().setLineMode(true);  // no mute around it
    CHECK(b.rig.board().stats().audibleModeSteps == 1);
    CHECK(b.rig.board().stats().lineModeSwitches == 2);
}

TEST_CASE("wrong clock ratio or a late format change is flagged and silences the converter") {
    Bench b(Bench::makeConfig(1.0, 32.0, false), 0.5);
    REQUIRE(b.rig.begin());
    REQUIRE(b.rig.shield().setInputMode(device::InputMode::Instrument));
    CHECK(b.run(40) > 0.1f);

    // MCLK/LRCK = 384 written while the digital paths run: the guide wants them stopped first
    CHECK(b.rig.board().i2c().writeRegister(es::kAddress, es::kAdcControl5, 0x03));
    CHECK(b.rig.board().codec().events().sequenceViolations == 1);
    CHECK_FALSE(b.rig.board().codec().clocksAndFormatsValid());
    CHECK(b.run(40) == 0.0f);
}

TEST_CASE("jack to jack latency is the sum of codec delays and DMA buffering") {
    ShieldRigConfig config = Bench::makeConfig(1.0, 0.0, false);
    config.board.adcDelayFrames = 10;
    config.board.dacDelayFrames = 12;
    ImpulseInput impulse(2, 0, 0.5f);
    CaptureOutput analog(2, 48000);
    ShieldRig rig(config, impulse, &analog);
    REQUIRE(rig.begin());
    REQUIRE(rig.shield().setInputMode(device::InputMode::Instrument));

    std::vector<float> l(kBlock), r(kBlock);
    float* ptrs[2] = {l.data(), r.data()};
    for (int i = 0; i < 20; ++i) {
        AudioBlock block{ptrs, 2, kBlock, 0};
        rig.input().read(block);
        rig.output().write(ConstAudioBlock(ptrs, 2, kBlock, 0));
    }
    size_t first = 0;
    const auto& left = analog.channel(0);
    while (first < analog.frames() && std::fabs(left[first]) < 1e-3f) ++first;
    CHECK(first == config.board.adcDelayFrames + config.board.dacDelayFrames + 2 * kBlock);
    CHECK(rig.board().latencyFrames() == first);
}

namespace {

// Loopback port that records what was written and replays a fixed capture block
class FakePort final : public device::II2sPort {
public:
    bool start() override { return true; }
    void stop() override {}
    bool read(int32_t* out, uint32_t frames) noexcept override {
        for (uint32_t i = 0; i < frames * 2; ++i) out[i] = capture;
        return ok;
    }
    bool write(const int32_t* in, uint32_t frames) noexcept override {
        written.assign(in, in + frames * 2);
        return ok;
    }
    device::I2sStats stats() const noexcept override { return {}; }
    int32_t capture = 0;
    bool ok = true;
    std::vector<int32_t> written;
};

}  // namespace

TEST_CASE("I2S adapter converts 24-bit left-justified samples, clamps and counts, and survives a failing port") {
    FakePort port;
    device::I2sAudioDevice device(port, kBlock);

    std::vector<float> a(kBlock, 1.0f), b(kBlock, -2.0f);
    const float* ptrs[2] = {a.data(), b.data()};
    device.output().write(ConstAudioBlock(ptrs, 2, kBlock, 0));
    CHECK(port.written[0] == 8388607 * 256);
    CHECK(port.written[1] == -8388607 * 256);
    CHECK(device.conversionStats().clippedSamples == kBlock);

    // A mono block feeds both channels
    const float* mono[1] = {a.data()};
    device.output().write(ConstAudioBlock(mono, 1, kBlock, 0));
    CHECK(port.written[0] == port.written[1]);

    port.capture = 0x40000000;  // half scale
    std::vector<float> l(kBlock), r(kBlock);
    float* out[2] = {l.data(), r.data()};
    AudioBlock block{out, 2, kBlock, 0};
    device.input().read(block);
    CHECK(l[3] == doctest::Approx(0.5f));
    CHECK(r[3] == doctest::Approx(0.5f));

    port.ok = false;
    device.input().read(block);
    CHECK(l[0] == 0.0f);
    CHECK(device.conversionStats().readFailures == 1);
    device.output().write(ConstAudioBlock(ptrs, 2, kBlock, 0));
    CHECK(device.conversionStats().writeFailures == 1);
}
