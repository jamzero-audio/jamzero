#include <doctest.h>

#include <cmath>
#include <cstring>

#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/signals.hpp"
#include "jamzero/testkit/wav.hpp"

using namespace jamzero::testkit;

namespace {
WavData stereoSine() {
    WavData d;
    d.sampleRate = 44100;
    d.channels = {makeSine(440.0, 0.5, 44100, 1000), makeSine(660.0, 0.25, 44100, 1000)};
    return d;
}
}  // namespace

TEST_CASE("WAV round-trips preserve the audio at each format's precision") {
    const WavData src = stereoSine();
    struct Case {
        WavFormat fmt;
        double tolerance;
    } cases[] = {{WavFormat::Float32, 0.0}, {WavFormat::Pcm24, 2e-7}, {WavFormat::Pcm16, 4e-5}};
    for (const auto& c : cases) {
        WavData back;
        std::string err;
        REQUIRE_MESSAGE(parseWav(serializeWav(src, c.fmt), back, &err), err);
        CHECK(back.sampleRate == 44100);
        REQUIRE(back.channelCount() == 2);
        REQUIRE(back.frames() == 1000);
        CHECK(maxAbsDiff(src.channels[0], back.channels[0]) <= c.tolerance);
        CHECK(maxAbsDiff(src.channels[1], back.channels[1]) <= c.tolerance);
    }
}

TEST_CASE("WAV files round-trip through the filesystem") {
    const WavData src = stereoSine();
    std::string err;
    REQUIRE_MESSAGE(writeWav("test_roundtrip.wav", src, WavFormat::Pcm24, &err), err);
    WavData back;
    REQUIRE_MESSAGE(readWav("test_roundtrip.wav", back, &err), err);
    CHECK(back.frames() == 1000);
    CHECK_FALSE(readWav("does_not_exist.wav", back, &err));
}

TEST_CASE("malformed WAV data is rejected without crashing") {
    WavData out;
    CHECK_FALSE(parseWav({}, out));
    CHECK_FALSE(parseWav(std::vector<uint8_t>(10, 0), out));

    std::vector<uint8_t> bytes = serializeWav(stereoSine(), WavFormat::Pcm16);
    // Wrong magic
    auto bad = bytes;
    std::memcpy(bad.data(), "RIFX", 4);
    CHECK_FALSE(parseWav(bad, out));
    // Truncated in the middle of the data chunk is either rejected or clamped, never over-read
    auto trunc = bytes;
    trunc.resize(bytes.size() / 2);
    WavData t;
    if (parseWav(trunc, t)) CHECK(t.frames() < 1000);
    // Truncated header
    trunc.resize(30);
    CHECK_FALSE(parseWav(trunc, out));
}

TEST_CASE("limits on channels and size are enforced") {
    WavData out;
    WavLimits limits;
    limits.maxChannels = 1;
    CHECK_FALSE(parseWav(serializeWav(stereoSine(), WavFormat::Pcm16), out, nullptr, limits));
    limits.maxChannels = 8;
    limits.maxFileBytes = 100;
    CHECK_FALSE(parseWav(serializeWav(stereoSine(), WavFormat::Pcm16), out, nullptr, limits));
}

TEST_CASE("signal and analysis helpers") {
    const Signal s = makeSine(1000.0, 0.5, 48000, 4800);
    CHECK(rms(s) == doctest::Approx(0.5 / std::sqrt(2.0)).epsilon(1e-3));
    CHECK(peak(s) == doctest::Approx(0.5).epsilon(1e-3));
    CHECK(toneAmplitude(s, 1000.0, 48000) == doctest::Approx(0.5).epsilon(1e-3));
    CHECK(toneAmplitude(s, 2000.0, 48000) < 1e-3);

    Signal delayed(s.size(), 0.0f);
    for (size_t i = 25; i < s.size(); ++i) delayed[i] = s[i - 25];
    const Signal noise = makeNoise(0.5, 4800, 3);
    Signal noiseDelayed(noise.size(), 0.0f);
    for (size_t i = 25; i < noise.size(); ++i) noiseDelayed[i] = noise[i - 25];
    CHECK(bestLag(noise, noiseDelayed, 100) == 25);

    CHECK(hashSignal(s) == hashSignal(s));
    CHECK(hashSignal(s) != hashSignal(delayed));
    CHECK(makeNoise(0.5, 100, 7) == makeNoise(0.5, 100, 7));
    CHECK(makeNoise(0.5, 100, 7) != makeNoise(0.5, 100, 8));
    CHECK(snrDb(s, s) > 100.0);
}
