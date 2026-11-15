#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "audionode/dsp/whammy.hpp"
#include "audionode/testkit/alloc_guard.hpp"
#include "audionode/testkit/wav.hpp"
#include "audionode/tuner/pitch_detector.hpp"

using namespace audionode;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;
constexpr double kPi = 3.14159265358979323846;

// Sustained string stand-in: decaying harmonics with a slow decay
std::vector<float> note(double hz, double seconds, double decayPerSecond = 0.5) {
    const double weights[] = {1.0, 0.8, 0.6, 0.45, 0.3, 0.2, 0.15, 0.1};
    const size_t n = static_cast<size_t>(seconds * kRate);
    std::vector<float> out(n);
    for (size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / kRate;
        double v = 0.0;
        for (size_t h = 0; h < 8; ++h) v += weights[h] * std::sin(2.0 * kPi * hz * static_cast<double>(h + 1) * t + 0.3 * static_cast<double>(h));
        out[i] = static_cast<float>(0.3 * v / 3.6 * std::exp(-decayPerSecond * t));
    }
    return out;
}

// Runs a signal through the whammy block by block; `perBlock` may change the parameters between blocks
template <typename F>
std::vector<float> render(dsp::Whammy& w, const std::vector<float>& in, F perBlock) {
    std::vector<float> out(in.size());
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        perBlock(offset);
        float* ch = out.data() + offset;
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), ch);
        float* chans[1] = {ch};
        AudioBlock block{chans, 1, kBlock, offset};
        w.process(block, block);
    }
    return out;
}

std::vector<float> render(dsp::Whammy& w, const std::vector<float>& in) {
    return render(w, in, [](size_t) {});
}

// Median pitch of the last `seconds` of a signal and the share of analyses within `cents` of `expected`
struct Measure {
    double medianHz = 0.0;
    double share = 0.0;
};

Measure measure(const std::vector<float>& signal, double seconds, double expectedHz, double cents) {
    tuner::PitchDetector detector;
    REQUIRE(detector.prepare(tuner::PitchConfig{}));
    std::vector<double> found;
    const size_t start = signal.size() - static_cast<size_t>(seconds * kRate);
    size_t offset = 0;
    size_t total = 0;
    size_t good = 0;
    while (offset < signal.size()) {
        bool ready = false;
        offset += detector.push(signal.data() + offset, std::min<size_t>(signal.size() - offset, kBlock), ready);
        if (ready && offset > start) {
            ++total;
            const auto r = detector.result();
            if (r.voiced) {
                found.push_back(r.frequencyHz);
                if (std::fabs(1200.0 * std::log2(r.frequencyHz / expectedHz)) < cents) ++good;
            }
        }
    }
    Measure m;
    if (!found.empty()) {
        std::sort(found.begin(), found.end());
        m.medianHz = found[found.size() / 2];
    }
    m.share = total ? static_cast<double>(good) / static_cast<double>(total) : 0.0;
    return m;
}

// Owns a prepared whammy (the processor is not movable)
struct Rig {
    dsp::Whammy whammy;
    Rig(float semitones, float mix = 1.0f) : whammy(dsp::WhammyParams{semitones, mix}) { whammy.prepare(kRate, kBlock); }
};

}  // namespace

TEST_CASE("whammy shifts a sustained note to the requested pitch") {
    struct Case { double hz; float semis; };
    const Case cases[] = {{82.41, 12}, {82.41, 7}, {82.41, 2}, {110.0, 5}, {110.0, -5}, {164.81, 12}, {164.81, -5}, {164.81, -12}, {329.63, -12}, {329.63, 12},
                          {110.0, 24}, {220.0, -24}};
    for (const auto& c : cases) {
        CAPTURE(c.hz);
        CAPTURE(c.semis);
        Rig wRig(c.semis);
        auto& w = wRig.whammy;
        const double expected = c.hz * std::pow(2.0, c.semis / 12.0);
        const auto out = render(w, note(c.hz, 2.0));
        const Measure m = measure(out, 1.0, expected, 20.0);
        CAPTURE(m.medianHz);
        CHECK(m.share > 0.8);
        CHECK(std::fabs(1200.0 * std::log2(m.medianHz / expected)) < 10.0);
    }
}

TEST_CASE("whammy at unison and with the mix at zero passes the input through") {
    const auto in = note(196.0, 0.5);
    Rig unisonRig(0.0f);
        auto& unison = unisonRig.whammy;
    Rig dryMixRig(7.0f, 0.0f);
        auto& dryMix = dryMixRig.whammy;
    const auto a = render(unison, in);
    const auto b = render(dryMix, in);
    for (size_t i = 0; i < in.size(); ++i) {
        CHECK(a[i] == doctest::Approx(in[i]).epsilon(1.0e-6));
        CHECK(b[i] == doctest::Approx(in[i]).epsilon(1.0e-6));
    }
}

TEST_CASE("whammy keeps its latency bounded") {
    for (float semis : {12.0f, -12.0f, 5.0f}) {
        Rig wRig(semis);
        auto& w = wRig.whammy;
        float worst = 0.0f;
        const auto in = note(110.0, 2.0);
        render(w, in, [&](size_t) { worst = std::max(worst, w.shiftedDelaySamples()); });
        CAPTURE(semis);
        CHECK(worst < 0.04f * kRate);
    }
}

TEST_CASE("whammy sweeps and splices without clicks") {
    // Pure tone: the output of a clean shifter has a bounded sample-to-sample step
    std::vector<float> in(2 * kRate);
    for (size_t i = 0; i < in.size(); ++i) in[i] = 0.3f * static_cast<float>(std::sin(2.0 * kPi * 220.0 * static_cast<double>(i) / kRate));
    for (float semis : {12.0f, -12.0f}) {
        Rig wRig(0.0f);
        auto& w = wRig.whammy;
        const auto out = render(w, in, [&](size_t offset) {
            if (offset == kRate / 2) w.setParams(dsp::WhammyParams{semis, 1.0f});
            if (offset == kRate + kRate / 2) w.setParams(dsp::WhammyParams{0.0f, 1.0f});
        });
        float worst = 0.0f;
        float peak = 0.0f;
        for (size_t i = 1; i < out.size(); ++i) {
            worst = std::max(worst, std::fabs(out[i] - out[i - 1]));
            peak = std::max(peak, std::fabs(out[i]));
        }
        CAPTURE(semis);
        CHECK(peak < 0.45f);
        CHECK(worst < 0.08f);
    }
}

TEST_CASE("whammy process does not allocate") {
    Rig rig(7.0f, 0.8f);
    auto& w = rig.whammy;
    std::vector<float> buffer = note(110.0, 0.5);
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= buffer.size(); offset += kBlock) {
        if (offset % 4096 == 0) w.setParams(dsp::WhammyParams{static_cast<float>(offset / 4096 % 7) - 3.0f, 0.7f});
        float* chans[1] = {buffer.data() + offset};
        AudioBlock block{chans, 1, kBlock, offset};
        w.process(block, block);
    }
    CHECK(guard.allocations() == 0);
}

TEST_CASE("whammy shifts the recorded DI pluck") {
    testkit::WavData wav;
    REQUIRE(testkit::readWav(std::string(AUDIONODE_FIXTURE_DIR) + "/di_pluck.wav", wav));
    REQUIRE(wav.sampleRate == kRate);
    for (float semis : {12.0f, 7.0f, 5.0f}) {
        Rig rig(semis);
        const auto out = render(rig.whammy, wav.channels[0]);
        // Only the clean first part is checked: from about 0.4 s the recording has more energy at three periods than at one
        // (the unshifted detector reads it as E2 only a third of the time), so any shifter follows that longer period
        tuner::PitchDetector detector;
        REQUIRE(detector.prepare(tuner::PitchConfig{}));
        const double expected = 82.5 * std::pow(2.0, semis / 12.0);
        size_t voiced = 0;
        size_t good = 0;
        for (size_t pos = 0; pos < out.size() && pos < kRate * 2 / 5;) {
            bool ready = false;
            pos += detector.push(out.data() + pos, std::min<size_t>(out.size() - pos, kBlock), ready);
            if (ready && pos > kRate / 7 && detector.result().voiced) {
                ++voiced;
                if (std::fabs(1200.0 * std::log2(detector.result().frequencyHz / expected)) < 25.0) ++good;
            }
        }
        CAPTURE(semis);
        CHECK(voiced >= 4);
        CHECK(good == voiced);
    }
}
