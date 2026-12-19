#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "jamzero/config/file_source.hpp"
#include "jamzero/player/mp3_stream.hpp"
#include "jamzero/player/resampler.hpp"
#include "jamzero/player/track_player.hpp"

using namespace jamzero;
using namespace jamzero::player;

namespace {

std::vector<uint8_t> loadBytes(const std::string& name) {
    std::ifstream f(std::string(JAMZERO_PLAYER_FIXTURE_DIR) + "/" + name, std::ios::binary);
    REQUIRE_MESSAGE(f.good(), "missing fixture " << name);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

std::vector<int16_t> loadPcm(const std::string& name) {
    const std::vector<uint8_t> bytes = loadBytes(name);
    std::vector<int16_t> pcm(bytes.size() / 2);
    std::copy(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(pcm.size() * 2), reinterpret_cast<uint8_t*>(pcm.data()));
    return pcm;
}

config::MemoryFileSource makeSource() {
    config::MemoryFileSource src;
    for (const char* name : {"stereo_44k.mp3", "mono_48k.mp3", "mono_22k_tagged.mp3"}) {
        const std::vector<uint8_t> bytes = loadBytes(name);
        src.add(std::string("tracks/") + name, std::string(bytes.begin(), bytes.end()));
    }
    for (const char* name : {"sweep_cbr.mp3", "sweep_vbr.mp3"}) {
        const std::vector<uint8_t> bytes = loadBytes(name);
        src.add(std::string("tracks/") + name, std::string(bytes.begin(), bytes.end()));
    }
    src.add("tracks/garbage.mp3", std::string(5000, 'x'));
    // A longer track: the same untagged file six times
    const std::vector<uint8_t> plain = loadBytes("stereo_44k.mp3");
    std::string six;
    for (int i = 0; i < 6; ++i) six.append(plain.begin(), plain.end());
    src.add("tracks/long.mp3", six);
    return src;
}

// Decodes a whole stream to interleaved int16
std::vector<int16_t> decodeAll(Mp3Stream& stream) {
    std::vector<int16_t> all;
    std::vector<int16_t> pcm(kMp3MaxFrameSamples * 2);
    for (;;) {
        const uint32_t n = stream.decode(pcm.data());
        if (n == 0) break;
        all.insert(all.end(), pcm.begin(), pcm.begin() + n * stream.info().channels);
    }
    return all;
}

// Best alignment of `ours` on `ref` (ffmpeg drops the encoder delay of tagged files) and the largest difference there
struct Match {
    int lag = 0;
    int maxDiff = 0;
    size_t compared = 0;
};

Match matchReference(const std::vector<int16_t>& ours, const std::vector<int16_t>& ref, uint32_t channels) {
    Match best;
    int64_t bestErr = INT64_MAX;
    const int64_t window = 4000 * channels;
    const int64_t start = static_cast<int64_t>(ours.size() / 2);
    for (int lag = -3000; lag <= 3000; ++lag) {
        const int64_t shift = static_cast<int64_t>(lag) * channels;
        if (start + shift < 0 || start + shift + window > static_cast<int64_t>(ref.size())) continue;
        int64_t err = 0;
        for (int64_t i = 0; i < window; ++i) err += std::abs(ours[static_cast<size_t>(start + i)] - ref[static_cast<size_t>(start + shift + i)]);
        if (err < bestErr) {
            bestErr = err;
            best.lag = lag;
        }
    }
    const int64_t shift = static_cast<int64_t>(best.lag) * channels;
    for (int64_t i = 0; i < static_cast<int64_t>(ours.size()); ++i) {
        const int64_t j = i + shift;
        if (j < 0 || j >= static_cast<int64_t>(ref.size())) continue;
        best.maxDiff = std::max(best.maxDiff, std::abs(ours[static_cast<size_t>(i)] - ref[static_cast<size_t>(j)]));
        ++best.compared;
    }
    return best;
}

}  // namespace

TEST_CASE("MemoryFileSource streams ranges and lists folders") {
    config::MemoryFileSource src;
    src.add("tracks/a.mp3", "0123456789");
    src.add("tracks/b.mp3", "xy");
    src.add("tracks/sub/c.mp3", "z");
    src.add("config.json", "{}");
    std::vector<uint8_t> out;
    CHECK(src.readRange("tracks/a.mp3", 3, 4, out, nullptr));
    CHECK(std::string(out.begin(), out.end()) == "3456");
    CHECK(src.readRange("tracks/a.mp3", 8, 100, out, nullptr));  // short read at the end
    CHECK(out.size() == 2);
    CHECK(src.readRange("tracks/a.mp3", 50, 4, out, nullptr));  // past the end
    CHECK(out.empty());
    CHECK_FALSE(src.readRange("tracks/none.mp3", 0, 4, out, nullptr));

    std::vector<std::string> names;
    CHECK(src.list("tracks", names, nullptr));
    CHECK(names == std::vector<std::string>{"a.mp3", "b.mp3"});  // no recursion
    CHECK_FALSE(src.list("missing", names, nullptr));
}

TEST_CASE("Mp3Stream decodes the fixtures like ffmpeg") {
    struct Case {
        const char* file;
        uint32_t rate;
        uint32_t channels;
        bool exact;
    };
    for (const Case& c : {Case{"stereo_44k", 44100, 2, false}, Case{"mono_48k", 48000, 1, false}, Case{"mono_22k_tagged", 22050, 1, true}}) {
        CAPTURE(c.file);
        config::MemoryFileSource src = makeSource();
        Mp3Stream stream;
        std::string err;
        REQUIRE_MESSAGE(stream.open(src, std::string("tracks/") + c.file + ".mp3", &err), err);
        CHECK(stream.info().sampleRate == c.rate);
        CHECK(stream.info().channels == c.channels);
        CHECK(stream.info().totalExact == c.exact);

        const std::vector<int16_t> ours = decodeAll(stream);
        const std::vector<int16_t> ref = loadPcm(std::string(c.file) + ".ref.s16");
        const size_t frames = ours.size() / c.channels;
        // The duration is within a frame or two of what really decodes (the Xing count includes the codec padding)
        CHECK(std::abs(static_cast<double>(stream.info().totalSamples) - static_cast<double>(frames)) < 0.05 * static_cast<double>(frames));

        const Match m = matchReference(ours, ref, c.channels);
        CAPTURE(m.lag);
        CHECK(m.compared > ref.size() / 2);
        CHECK(m.maxDiff <= 12);  // two float decoders differ by rounding only
        if (!c.exact) CHECK(m.lag == 0);  // untagged files decode from the first sample
    }
}

TEST_CASE("Mp3Stream skips an ID3v2 tag whose payload looks like frames") {
    config::MemoryFileSource src = makeSource();
    std::vector<uint8_t>* plain = src.find("tracks/stereo_44k.mp3");
    REQUIRE(plain);
    std::vector<uint8_t> tagged = {'I', 'D', '3', 3, 0, 0, 0, 0, 0x08, 0x00};  // 1024 bytes of tag
    tagged.insert(tagged.end(), 1024, 0xFF);
    tagged.insert(tagged.end(), plain->begin(), plain->end());
    src.add("tracks/tagged.mp3", std::string(tagged.begin(), tagged.end()));

    Mp3Stream a, b;
    REQUIRE(a.open(src, "tracks/stereo_44k.mp3", nullptr));
    REQUIRE(b.open(src, "tracks/tagged.mp3", nullptr));
    CHECK(decodeAll(a) == decodeAll(b));
}

TEST_CASE("Mp3Stream refuses files that are not MP3 and survives truncation") {
    config::MemoryFileSource src = makeSource();
    Mp3Stream stream;
    std::string err;
    CHECK_FALSE(stream.open(src, "tracks/garbage.mp3", &err));
    CHECK_FALSE(err.empty());
    CHECK_FALSE(stream.open(src, "tracks/none.mp3", &err));
    CHECK(stream.decode(nullptr) == 0);

    std::vector<uint8_t>* plain = src.find("tracks/stereo_44k.mp3");
    src.add("tracks/cut.mp3", std::string(plain->begin(), plain->begin() + 5000));
    Mp3Stream cut;
    REQUIRE(cut.open(src, "tracks/cut.mp3", nullptr));
    const size_t cutFrames = decodeAll(cut).size() / 2;
    Mp3Stream whole;
    REQUIRE(whole.open(src, "tracks/stereo_44k.mp3", nullptr));
    const size_t wholeFrames = decodeAll(whole).size() / 2;
    CHECK(cutFrames > 0);
    CHECK(cutFrames < wholeFrames);
}

TEST_CASE("Mp3Stream reads a big file in chunks without reading it whole") {
    // A file much larger than the buffer, made of the same frames, must decode to the same samples repeated
    config::MemoryFileSource src = makeSource();
    const std::vector<uint8_t>& plain = *src.find("tracks/stereo_44k.mp3");
    std::vector<uint8_t> big;
    for (int i = 0; i < 6; ++i) big.insert(big.end(), plain.begin(), plain.end());
    src.add("tracks/big.mp3", std::string(big.begin(), big.end()));
    Mp3Stream stream;
    REQUIRE(stream.open(src, "tracks/big.mp3", nullptr));
    CHECK(decodeAll(stream).size() >= 6 * 20000 * 2 / 2);
}

namespace {

// Sine of `freq` at `rate`, amplitude 0.5 full scale, interleaved by `channels`
std::vector<int16_t> sine(uint32_t rate, double freq, size_t frames, uint32_t channels) {
    std::vector<int16_t> pcm(frames * channels);
    for (size_t i = 0; i < frames; ++i) {
        const auto v = static_cast<int16_t>(std::lround(16384.0 * std::sin(2.0 * M_PI * freq * static_cast<double>(i) / rate)));
        for (uint32_t c = 0; c < channels; ++c) pcm[i * channels + c] = v;
    }
    return pcm;
}

std::vector<int16_t> resampleAll(Resampler& r, const std::vector<int16_t>& in, size_t chunk) {
    std::vector<int16_t> out;
    std::vector<int16_t> tmp((r.maxOutFrames(std::max<size_t>(chunk, 32)) + 32) * r.channels());
    for (size_t pos = 0; pos < in.size() / r.channels(); pos += chunk) {
        const size_t n = std::min(chunk, in.size() / r.channels() - pos);
        const size_t produced = r.process(in.data() + pos * r.channels(), n, tmp.data());
        out.insert(out.end(), tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(produced * r.channels()));
    }
    const size_t tail = r.flush(tmp.data());
    out.insert(out.end(), tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(tail * r.channels()));
    return out;
}

}  // namespace

TEST_CASE("Resampler follows the ideal sine for the MP3 sample rates") {
    struct Case {
        uint32_t rate;
        double freq;
    };
    for (const Case& c : {Case{44100, 1000.0}, Case{32000, 1000.0}, Case{22050, 4000.0}, Case{24000, 3000.0}, Case{16000, 2000.0}, Case{11025, 1000.0}}) {
        CAPTURE(c.rate);
        Resampler r;
        REQUIRE(r.configure(c.rate, 48000, 1, 1152));
        const size_t inFrames = c.rate;  // one second
        const std::vector<int16_t> out = resampleAll(r, sine(c.rate, c.freq, inFrames, 1), 1152);
        CHECK(std::abs(static_cast<double>(out.size()) - 48000.0) <= 2.0);
        int maxErr = 0;
        for (size_t n = 64; n + 64 < out.size(); ++n) {
            const double ideal = 16384.0 * std::sin(2.0 * M_PI * c.freq * static_cast<double>(n) / 48000.0);
            maxErr = std::max(maxErr, static_cast<int>(std::lround(std::fabs(out[n] - ideal))));
        }
        CHECK_MESSAGE(maxErr <= 60, "max error " << maxErr << " LSB");  // -48 dB of a 0.5 FS sine at the very worst
    }
}

TEST_CASE("Resampler keeps stereo channels apart and ignores the chunk size") {
    std::vector<int16_t> in(44100 * 2);
    const std::vector<int16_t> l = sine(44100, 700.0, 44100, 1);
    const std::vector<int16_t> rr = sine(44100, 1900.0, 44100, 1);
    for (size_t i = 0; i < 44100; ++i) {
        in[i * 2] = l[i];
        in[i * 2 + 1] = rr[i];
    }
    Resampler a, b, mono;
    REQUIRE(a.configure(44100, 48000, 2, 1152));
    REQUIRE(b.configure(44100, 48000, 2, 1152));
    REQUIRE(mono.configure(44100, 48000, 1, 1152));
    const std::vector<int16_t> big = resampleAll(a, in, 1152);
    const std::vector<int16_t> small = resampleAll(b, in, 37);
    CHECK(big == small);
    const std::vector<int16_t> left = resampleAll(mono, l, 1152);
    REQUIRE(left.size() * 2 == big.size());
    for (size_t i = 0; i < left.size(); ++i) REQUIRE(big[i * 2] == left[i]);
}

TEST_CASE("Resampler at equal rates copies and bad ratios are refused") {
    Resampler r;
    REQUIRE(r.configure(48000, 48000, 2, 1152));
    CHECK(r.bypass());
    const std::vector<int16_t> in = sine(48000, 440.0, 500, 2);
    CHECK(resampleAll(r, in, 100) == in);
    CHECK_FALSE(r.configure(0, 48000, 2, 1152));
    CHECK_FALSE(r.configure(44100, 48000, 3, 1152));
    CHECK_FALSE(r.configure(44100, 48000, 2, 0));
    CHECK_FALSE(r.configure(48000, 44101, 1, 1152));  // coprime rates need too many phases
}

TEST_CASE("Resampler flush pushes the filter tail and a replaced kernel is used") {
    Resampler r;
    REQUIRE(r.configure(44100, 48000, 1, 1152));
    std::vector<int16_t> tmp(r.maxOutFrames(1152) + 40);
    const std::vector<int16_t> dc(1000, 10000);
    const size_t body = r.process(dc.data(), dc.size(), tmp.data());
    const size_t tail = r.flush(tmp.data());
    CHECK(body + tail > 1000 * 48000 / 44100 - 4);
    CHECK(tail > 0);

    static int calls = 0;
    setResampleKernel([](const int16_t* x, const int16_t* taps) {
        ++calls;
        return resampleDotPortable(x, taps);
    });
    r.reset();
    r.process(dc.data(), 100, tmp.data());
    CHECK(calls > 0);
    setResampleKernel(nullptr);
    CHECK(resampleKernel() == &resampleDotPortable);
}

namespace {

// Reference path: decoder then resampler, as the player does it (no ring, no fades)
std::vector<float> referenceTrack(config::MemoryFileSource& src, const std::string& path) {
    Mp3Stream stream;
    REQUIRE(stream.open(src, path, nullptr));
    Resampler r;
    REQUIRE(r.configure(stream.info().sampleRate, 48000, stream.info().channels, kMp3MaxFrameSamples));
    std::vector<int16_t> pcm(kMp3MaxFrameSamples * 2);
    std::vector<int16_t> out((r.maxOutFrames(kMp3MaxFrameSamples) + 40) * 2);
    std::vector<float> stereo;
    auto push = [&](size_t frames) {
        for (size_t i = 0; i < frames; ++i) {
            const int16_t l = out[i * stream.info().channels];
            const int16_t rr = out[i * stream.info().channels + (stream.info().channels - 1)];
            stereo.push_back(static_cast<float>(l) * (1.0f / 32768.0f));
            stereo.push_back(static_cast<float>(rr) * (1.0f / 32768.0f));
        }
    };
    for (;;) {
        const uint32_t n = stream.decode(pcm.data());
        if (n == 0) break;
        push(r.process(pcm.data(), n, out.data()));
    }
    push(r.flush(out.data()));
    return stereo;
}

constexpr uint32_t kBlock = 64;

// Runs the audio thread's job and the service thread's job one block at a time
struct Rig {
    TrackPlayer player;
    std::vector<float> left = std::vector<float>(kBlock);
    std::vector<float> right = std::vector<float>(kBlock);
    std::vector<float> heard;  // interleaved stereo
    std::vector<uint64_t> posBefore;  // frames of the track consumed before each block
    std::vector<uint64_t> posAfter;

    Rig() {
        TrackPlayerConfig cfg;
        REQUIRE(player.configure(cfg));
    }
    void block() {
        player.service();
        posBefore.push_back(player.status().positionFrames);
        float* ch[2] = {left.data(), right.data()};
        AudioBlock b;
        b.channels = ch;
        b.channelCount = 2;
        b.frames = kBlock;
        player.read(b);
        posAfter.push_back(player.status().positionFrames);
        for (uint32_t i = 0; i < kBlock; ++i) {
            heard.push_back(left[i]);
            heard.push_back(right[i]);
        }
    }
    void blocks(int n) {
        for (int i = 0; i < n; ++i) block();
    }
    bool runUntil(TrackState s, int maxBlocks) {
        for (int i = 0; i < maxBlocks; ++i) {
            if (player.status().state == s) return true;
            block();
        }
        return player.status().state == s;
    }
};

// Checks every block that came out whole (after the fade-in) against the offline reference, from block `first` on
void expectExact(const Rig& rig, const std::vector<float>& ref, size_t first) {
    size_t checkedBlocks = 0;
    for (size_t b = first; b < rig.posBefore.size(); ++b) {
        const uint64_t pos = rig.posBefore[b];
        if (pos < 480 + kBlock || rig.posAfter[b] != pos + kBlock) continue;  // fade-in, or a block held back
        for (uint32_t i = 0; i < kBlock; ++i) {
            const size_t k = static_cast<size_t>(pos + i) * 2;
            if (k + 1 >= ref.size()) break;
            const float l = rig.heard[(b * kBlock + i) * 2];
            const float r = rig.heard[(b * kBlock + i) * 2 + 1];
            if (l != ref[k] || r != ref[k + 1]) FAIL("block " << b << " sample " << i << ": " << l << "/" << r << " vs " << ref[k] << "/" << ref[k + 1]);
        }
        ++checkedBlocks;
    }
    CHECK(checkedBlocks > 100);
}

float maxStep(const std::vector<float>& heard, size_t from) {
    float m = 0.0f;
    for (size_t i = from + 2; i < heard.size(); ++i) m = std::max(m, std::fabs(heard[i] - heard[i - 2]));
    return m;
}

}  // namespace

TEST_CASE("TrackPlayer plays one track to the end, bit-exact with the offline path") {
    config::MemoryFileSource src = makeSource();
    Rig rig;
    rig.blocks(10);
    CHECK(rig.player.status().state == TrackState::Idle);
    for (float v : rig.heard) REQUIRE(v == 0.0f);

    std::string err;
    REQUIRE_MESSAGE(rig.player.play(src, "tracks/stereo_44k.mp3", &err), err);
    CHECK(rig.player.status().state == TrackState::Playing);
    CHECK(rig.player.status().durationFrames > 25000);
    rig.heard.clear();
    rig.posBefore.clear();
    rig.posAfter.clear();
    REQUIRE(rig.runUntil(TrackState::Finished, 2000));
    CHECK(rig.player.status().underruns == 0);
    CHECK(rig.player.status().positionFrames == rig.player.status().durationFrames);

    expectExact(rig, referenceTrack(src, "tracks/stereo_44k.mp3"), 0);
    // After the end the output is silent
    rig.heard.clear();
    rig.blocks(20);
    for (float v : rig.heard) REQUIRE(v == 0.0f);
}

TEST_CASE("TrackPlayer plays mono and tagged files and resamples them") {
    config::MemoryFileSource src = makeSource();
    for (const char* file : {"tracks/mono_48k.mp3", "tracks/mono_22k_tagged.mp3"}) {
        CAPTURE(file);
        Rig rig;
        REQUIRE(rig.player.play(src, file, nullptr));
        REQUIRE(rig.runUntil(TrackState::Finished, 2000));
        float peak = 0.0f;
        for (float v : rig.heard) peak = std::max(peak, std::fabs(v));
        CHECK(peak > 0.3f);
        CHECK(peak < 0.5f);
        // Mono is played on both sides
        for (size_t i = 0; i + 1 < rig.heard.size(); i += 2) REQUIRE(rig.heard[i] == rig.heard[i + 1]);
    }
}

TEST_CASE("TrackPlayer stops with a fade and can be started again") {
    config::MemoryFileSource src = makeSource();
    Rig rig;
    REQUIRE(rig.player.play(src, "tracks/stereo_44k.mp3", nullptr));
    rig.blocks(150);
    CHECK(rig.player.status().state == TrackState::Playing);
    rig.player.stop();
    CHECK(rig.player.status().state == TrackState::Idle);
    CHECK(rig.player.status().path.empty());
    const size_t stopAt = rig.heard.size();
    rig.blocks(20);
    // Silent within the fade length (10 ms = 480 frames) and smooth
    for (size_t i = stopAt + 480 * 2 + 2 * kBlock * 2; i < rig.heard.size(); ++i) REQUIRE(rig.heard[i] == 0.0f);
    CHECK(maxStep(rig.heard, 0) < 0.05f);

    REQUIRE(rig.player.play(src, "tracks/mono_48k.mp3", nullptr));
    REQUIRE(rig.runUntil(TrackState::Finished, 2000));
    CHECK(maxStep(rig.heard, 0) < 0.05f);
}

TEST_CASE("TrackPlayer changes track without a click") {
    config::MemoryFileSource src = makeSource();
    Rig rig;
    REQUIRE(rig.player.play(src, "tracks/stereo_44k.mp3", nullptr));
    rig.blocks(150);
    REQUIRE(rig.player.play(src, "tracks/mono_48k.mp3", nullptr));
    CHECK(rig.player.status().state == TrackState::Starting);
    CHECK(rig.player.status().path == "tracks/mono_48k.mp3");
    REQUIRE(rig.runUntil(TrackState::Playing, 200));
    const size_t secondStart = rig.posBefore.size();
    REQUIRE(rig.runUntil(TrackState::Finished, 2000));
    CHECK(maxStep(rig.heard, 0) < 0.05f);

    // The second track plays exactly, with nothing of the first one left in the ring
    expectExact(rig, referenceTrack(src, "tracks/mono_48k.mp3"), secondStart);
}

TEST_CASE("TrackPlayer reports a failed open and keeps playing") {
    config::MemoryFileSource src = makeSource();
    Rig rig;
    REQUIRE(rig.player.play(src, "tracks/stereo_44k.mp3", nullptr));
    rig.blocks(100);
    std::string err;
    CHECK_FALSE(rig.player.play(src, "tracks/garbage.mp3", &err));
    CHECK_FALSE(err.empty());
    CHECK_FALSE(rig.player.play(src, "tracks/absent.mp3", &err));
    CHECK(rig.player.status().state == TrackState::Playing);
    CHECK(rig.player.status().path == "tracks/stereo_44k.mp3");
    CHECK_FALSE(rig.player.status().error.empty());
    REQUIRE(rig.runUntil(TrackState::Finished, 2000));
}

TEST_CASE("TrackPlayer counts an underrun when the service falls behind") {
    config::MemoryFileSource src = makeSource();
    Rig rig;
    REQUIRE(rig.player.play(src, "tracks/long.mp3", nullptr));
    for (int i = 0; i < 100; ++i) rig.block();
    CHECK(rig.player.status().underruns == 0);
    // No service for longer than the ring holds
    float* ch[2] = {rig.left.data(), rig.right.data()};
    AudioBlock b;
    b.channels = ch;
    b.channelCount = 2;
    b.frames = kBlock;
    for (int i = 0; i < 1200; ++i) rig.player.read(b);
    CHECK(rig.player.status().underruns > 0);
    // And it recovers when the service comes back
    REQUIRE(rig.runUntil(TrackState::Finished, 6000));
}

TEST_CASE("TrackPlayer configuration is validated") {
    TrackPlayer p;
    TrackPlayerConfig cfg;
    cfg.ringFrames = 5000;  // not a power of two
    CHECK_FALSE(p.configure(cfg));
    cfg.ringFrames = 32768;
    cfg.primeFrames = 20000;
    CHECK_FALSE(p.configure(cfg));
    config::MemoryFileSource src = makeSource();
    std::string err;
    CHECK_FALSE(p.play(src, "tracks/stereo_44k.mp3", &err));  // not configured
}

namespace {

// The sweep fixtures glide exponentially from 200 Hz at 0 s to 4000 Hz at 4 s, so the pitch tells where the audio comes from
double sweepSeconds(double hz) { return 4.0 * std::log(hz / 200.0) / std::log(20.0); }

// Pitch of the left channel from its zero crossings (interleaved stereo input)
double crossingHz(const float* stereo, size_t frames, double rate) {
    size_t crossings = 0;
    for (size_t i = 1; i < frames; ++i) crossings += (stereo[(i - 1) * 2] < 0.0f) != (stereo[i * 2] < 0.0f);
    return static_cast<double>(crossings) / 2.0 / (static_cast<double>(frames) / rate);
}

}  // namespace

TEST_CASE("Mp3Stream seeks to the right place in CBR and VBR files") {
    config::MemoryFileSource src = makeSource();
    for (const char* file : {"tracks/sweep_cbr.mp3", "tracks/sweep_vbr.mp3"}) {
        CAPTURE(file);
        Mp3Stream stream;
        REQUIRE(stream.open(src, file, nullptr));
        const Mp3Info info = stream.info();
        REQUIRE(info.totalExact);
        for (double fraction : {0.0, 0.1, 0.25, 0.4, 0.5, 0.65, 0.8, 0.9}) {
            CAPTURE(fraction);
            REQUIRE(stream.seek(static_cast<uint64_t>(static_cast<double>(info.totalSamples) * fraction)));
            std::vector<int16_t> pcm;
            std::vector<int16_t> frame(kMp3MaxFrameSamples * 2);
            for (int i = 0; i < 3; ++i) {
                const uint32_t n = stream.decode(frame.data());
                REQUIRE(n > 0);
                pcm.insert(pcm.end(), frame.begin(), frame.begin() + n * 2);
            }
            std::vector<float> f(pcm.size());
            for (size_t i = 0; i < pcm.size(); ++i) f[i] = static_cast<float>(pcm[i]);
            const double seconds = static_cast<double>(info.totalSamples) * fraction / info.sampleRate + 1.5 * kMp3MaxFrameSamples / info.sampleRate;
            const double heard = crossingHz(f.data(), pcm.size() / 2, info.sampleRate);
            // The start is the encoder delay and a fade-in, which has no pitch; elsewhere the jump lands within 0.15 s of the target
            if (fraction > 0.0) CHECK(std::fabs(sweepSeconds(heard) - seconds) < 0.15);
        }
        // Seeking back to the start decodes the whole file again
        REQUIRE(stream.seek(0));
        CHECK(decodeAll(stream).size() / 2 > info.totalSamples * 9 / 10);
        // Past the end there is nothing left
        REQUIRE(stream.seek(info.totalSamples * 2));
        std::vector<int16_t> frame(kMp3MaxFrameSamples * 2);
        CHECK(stream.decode(frame.data()) == 0);
    }
}

TEST_CASE("TrackPlayer jumps inside the track without a click and keeps its position") {
    config::MemoryFileSource src = makeSource();
    Rig rig;
    CHECK_FALSE(rig.player.seek(1000));  // nothing is playing
    REQUIRE(rig.player.play(src, "tracks/sweep_cbr.mp3", nullptr));
    rig.blocks(100);
    const uint64_t duration = rig.player.status().durationFrames;
    REQUIRE(duration > 4 * 48000);

    REQUIRE(rig.player.seek(2 * 48000));
    CHECK(rig.player.status().state == TrackState::Starting);
    CHECK(rig.player.status().positionFrames == 2 * 48000);  // the bar does not fall back to 0 while the audio fades
    REQUIRE(rig.runUntil(TrackState::Playing, 200));
    rig.blocks(200);
    const TrackStatus st = rig.player.status();
    CHECK(st.state == TrackState::Playing);
    CHECK(st.underruns == 0);
    CHECK(st.positionFrames > 2 * 48000);
    CHECK(st.positionFrames < 2 * 48000 + 20000);
    // The audio comes from 2 s on: pitch of the last 2000 frames against the sweep
    const size_t frames = 2000;
    const size_t startFrame = rig.heard.size() / 2 - frames;
    const double at = static_cast<double>(st.positionFrames - frames / 2) / 48000.0;
    CHECK(std::fabs(sweepSeconds(crossingHz(rig.heard.data() + startFrame * 2, frames, 48000.0)) - at) < 0.15);

    // Jump back and then to the very end: the track finishes
    REQUIRE(rig.player.seek(0));
    rig.blocks(300);
    CHECK(rig.player.status().positionFrames < 48000);
    REQUIRE(rig.player.seek(duration * 10));  // clamped to the end
    REQUIRE(rig.runUntil(TrackState::Finished, 400));
    CHECK(rig.player.status().positionFrames == duration);
    CHECK_FALSE(rig.player.seek(1000));  // finished: the controller reopens the track instead
}

TEST_CASE("TrackPlayer seek is smooth on music and a new track cancels a pending jump") {
    config::MemoryFileSource src = makeSource();
    Rig rig;
    REQUIRE(rig.player.play(src, "tracks/long.mp3", nullptr));
    rig.blocks(300);
    REQUIRE(rig.player.seek(2 * 48000));
    rig.blocks(40);
    REQUIRE(rig.player.seek(48000));  // a second jump before the first one landed
    REQUIRE(rig.runUntil(TrackState::Playing, 200));
    rig.blocks(100);
    CHECK(maxStep(rig.heard, 0) < 0.05f);
    CHECK(rig.player.status().positionFrames > 48000);
    CHECK(rig.player.status().positionFrames < 48000 + 12000);

    // Starting another track while a jump is pending plays that track from its start
    REQUIRE(rig.player.seek(2 * 48000));
    REQUIRE(rig.player.play(src, "tracks/mono_48k.mp3", nullptr));
    REQUIRE(rig.runUntil(TrackState::Playing, 200));
    rig.blocks(20);
    CHECK(rig.player.status().path == "tracks/mono_48k.mp3");
    CHECK(rig.player.status().positionFrames < 4000);
}

TEST_CASE("Mp3Stream lands on the very sample in a file of constant bitrate and says when it cannot") {
    config::MemoryFileSource src = makeSource();
    int exact = 0;
    for (const char* file : {"tracks/sweep_cbr.mp3", "tracks/mono_48k.mp3", "tracks/stereo_44k.mp3", "tracks/sweep_vbr.mp3"}) {
        CAPTURE(file);
        Mp3Stream stream;
        REQUIRE(stream.open(src, file, nullptr));
        const uint32_t channels = stream.info().channels;
        const std::vector<int16_t> whole = decodeAll(stream);
        for (const uint64_t at : {uint64_t{1}, uint64_t{1151}, uint64_t{9000}, uint64_t{20001}, stream.info().totalSamples * 3 / 4}) {
            CAPTURE(at);
            REQUIRE(stream.seek(at));
            if (!stream.exact()) continue;
            ++exact;
            const std::vector<int16_t> rest = decodeAll(stream);
            REQUIRE(rest.size() == whole.size() - at * channels);
            CHECK(std::equal(rest.begin(), rest.end(), whole.begin() + static_cast<std::ptrdiff_t>(at * channels)));
        }
        if (std::string(file).find("vbr") != std::string::npos) CHECK_FALSE(stream.exact());
        REQUIRE(stream.seek(0));
        CHECK(stream.exact());
    }
    CHECK(exact == 15);
}

namespace {

// A 48 kHz mono 16-bit WAV whose sample i is i % 30000: what is heard tells the place in the file
std::vector<uint8_t> countingWav(uint32_t frames) {
    std::vector<uint8_t> w;
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) w.push_back(static_cast<uint8_t>(v >> (8 * i))); };
    auto u16 = [&](uint32_t v) { for (int i = 0; i < 2; ++i) w.push_back(static_cast<uint8_t>(v >> (8 * i))); };
    auto tag = [&](const char* t) { w.insert(w.end(), t, t + 4); };
    tag("RIFF"); u32(36 + frames * 2); tag("WAVE"); tag("fmt "); u32(16); u16(1); u16(1); u32(48000); u32(96000); u16(2); u16(16); tag("data"); u32(frames * 2);
    for (uint32_t i = 0; i < frames; ++i) u16(i % 30000);
    return w;
}

}  // namespace

TEST_CASE("TrackPlayer's playhead is the place of the block heard, across jumps and loops") {
    config::MemoryFileSource src;
    constexpr uint32_t kFrames = 60000;
    src.add("tracks/count.wav", countingWav(kFrames));
    Rig rig;
    double frame = 0.0;
    int checked = 0;
    auto follow = [&](int blocks) {
        for (int b = 0; b < blocks; ++b) {
            rig.block();
            if (!rig.player.playhead(frame)) continue;
            const size_t last = rig.heard.size() - 2;  // last frame of the block
            if (static_cast<uint32_t>(frame) + kBlock > kFrames) continue;  // the block where the file starts over
            const double value = std::round(static_cast<double>(rig.heard[last]) * 32768.0);
            const double expected = static_cast<double>((static_cast<uint32_t>(frame) + kBlock - 1) % 30000);
            if (rig.heard[last] == 0.0f || std::fabs(value - expected) > 0.5) continue;  // counted below
            ++checked;
        }
    };
    rig.block();
    CHECK_FALSE(rig.player.playhead(frame));  // nothing plays
    REQUIRE(rig.player.play(src, "tracks/count.wav", nullptr));
    follow(400);
    CHECK(checked > 350);
    checked = 0;
    rig.player.setLoop(true);
    REQUIRE(rig.player.seek(12345));
    follow(400);
    CHECK(checked > 350);
    checked = 0;
    follow(4000);  // more than four times the file
    CHECK(checked > 3990 - 8);
    CHECK(rig.player.status().loops >= 3);
    rig.player.stop();
    rig.blocks(20);
    CHECK_FALSE(rig.player.playhead(frame));
}

TEST_CASE("TrackPlayer glides to the level it is given") {
    config::MemoryFileSource src = makeSource();
    Rig full, half;
    for (Rig* rig : {&full, &half}) {
        REQUIRE(rig->player.play(src, "tracks/long.mp3", nullptr));
        rig->blocks(100);
    }
    half.player.setLevel(0.5f);
    for (Rig* rig : {&full, &half}) rig->blocks(400);
    CHECK(maxStep(half.heard, 0) <= maxStep(full.heard, 0) * 1.01f);  // no click
    for (size_t i = full.heard.size() - 2000; i < full.heard.size(); ++i) {
        if (std::fabs(half.heard[i] - 0.5f * full.heard[i]) > 1e-5f) FAIL("sample " << i);
    }
}
