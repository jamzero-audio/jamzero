#include <doctest.h>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "jamzero/config/file_source.hpp"
#include "jamzero/player/recorder.hpp"
#include "jamzero/player/track_player.hpp"
#include "jamzero/player/wav_stream.hpp"
#include "jamzero/testkit/alloc_guard.hpp"

using namespace jamzero;
using namespace jamzero::player;

namespace {

void put16(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v));
    b.push_back(static_cast<uint8_t>(v >> 8));
}
void put32(std::vector<uint8_t>& b, uint32_t v) {
    put16(b, v & 0xFFFF);
    put16(b, v >> 16);
}

// A WAV file of `frames` frames whose sample (frame i, channel c) is value(i, c) as int16, in the given encoding
std::vector<uint8_t> makeWav(uint16_t tag, uint16_t bits, uint16_t channels, uint32_t rate, uint32_t frames, bool extensible = false,
                             bool listChunk = false, uint32_t dataLength = 0xFFFFFFFF) {
    std::vector<uint8_t> data;
    for (uint32_t i = 0; i < frames; ++i) {
        for (uint32_t c = 0; c < channels; ++c) {
            const int16_t v = static_cast<int16_t>((static_cast<int32_t>(i * 37 + c * 1000) % 60000) - 30000);
            if (tag == 3) {
                const float f = static_cast<float>(v) / 32768.0f;
                uint32_t u;
                std::memcpy(&u, &f, 4);
                put32(data, u);
            } else if (bits == 16) {
                put16(data, static_cast<uint16_t>(v));
            } else if (bits == 24) {
                data.push_back(0x7F);
                put16(data, static_cast<uint16_t>(v));
            } else {
                put16(data, 0x1234);
                put16(data, static_cast<uint16_t>(v));
            }
        }
    }
    std::vector<uint8_t> b = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E'};
    if (listChunk) {
        b.insert(b.end(), {'L', 'I', 'S', 'T'});
        put32(b, 5);
        b.insert(b.end(), {'I', 'N', 'F', 'O', 'x', 0});  // odd length, padded
    }
    b.insert(b.end(), {'f', 'm', 't', ' '});
    put32(b, extensible ? 40 : 16);
    put16(b, extensible ? 0xFFFE : tag);
    put16(b, channels);
    put32(b, rate);
    put32(b, rate * channels * bits / 8);
    put16(b, channels * bits / 8);
    put16(b, bits);
    if (extensible) {
        put16(b, 22);
        put16(b, bits);
        put32(b, 3);
        put16(b, tag);
        for (int i = 0; i < 14; ++i) b.push_back(0);
    }
    b.insert(b.end(), {'d', 'a', 't', 'a'});
    put32(b, dataLength == 0xFFFFFFFF ? static_cast<uint32_t>(data.size()) : dataLength);
    b.insert(b.end(), data.begin(), data.end());
    return b;
}

int16_t expected(uint32_t i, uint32_t c) { return static_cast<int16_t>((static_cast<int32_t>(i * 37 + c * 1000) % 60000) - 30000); }

std::vector<int16_t> decodeAll(IDecoder& d) {
    std::vector<int16_t> pcm(kMaxDecodeFrames * 2), all;
    for (;;) {
        const uint32_t n = d.decode(pcm.data());
        if (n == 0) break;
        all.insert(all.end(), pcm.begin(), pcm.begin() + n * d.info().channels);
    }
    return all;
}

constexpr uint32_t kBlock = 64;

// Audio and service thread jobs of a player, one block at a time
struct PlayerRig {
    TrackPlayer player;
    std::vector<float> left = std::vector<float>(kBlock), right = std::vector<float>(kBlock);
    std::vector<float> heard;  // left channel
    PlayerRig() { REQUIRE(player.configure(TrackPlayerConfig{})); }
    void block() {
        player.service();
        float* ch[2] = {left.data(), right.data()};
        AudioBlock b;
        b.channels = ch;
        b.channelCount = 2;
        b.frames = kBlock;
        player.read(b);
        heard.insert(heard.end(), left.begin(), left.end());
    }
};

}  // namespace

TEST_CASE("WavStream reads every supported encoding, skips other chunks and refuses the rest") {
    struct Case {
        uint16_t tag, bits, channels;
        bool extensible, list;
    };
    for (const Case k : {Case{1, 16, 2, false, false}, Case{1, 24, 2, false, true}, Case{1, 32, 1, false, false}, Case{3, 32, 2, true, false},
                         Case{1, 24, 4, true, true}}) {
        config::MemoryFileSource src;
        src.add("a.wav", makeWav(k.tag, k.bits, k.channels, 44100, 3000, k.extensible, k.list));
        WavStream w;
        REQUIRE(w.open(src, "a.wav", nullptr));
        CHECK(w.info().sampleRate == 44100);
        CHECK(w.info().totalSamples == 3000);
        CHECK(w.info().totalExact);
        const uint32_t out = std::min<uint32_t>(k.channels, 2);
        REQUIRE(w.info().channels == out);
        const std::vector<int16_t> pcm = decodeAll(w);
        REQUIRE(pcm.size() == 3000 * out);
        bool same = true;
        for (uint32_t i = 0; i < 3000 && same; ++i) {
            for (uint32_t c = 0; c < out; ++c) same = same && pcm[i * out + c] == expected(i, c);
        }
        CHECK_MESSAGE(same, "format " << k.tag << " bits " << k.bits << " channels " << k.channels);
        REQUIRE(w.seek(2990));
        CHECK(decodeAll(w).size() == 10 * out);
    }

    config::MemoryFileSource src;
    std::string why;
    src.add("x.wav", std::string("RIFF\0\0\0\0WAVEjunk", 16));
    CHECK_FALSE(WavStream().open(src, "x.wav", &why));
    src.add("8bit.wav", makeWav(1, 8, 1, 48000, 10));
    CHECK_FALSE(WavStream().open(src, "8bit.wav", &why));
    CHECK(why.find("unsupported") != std::string::npos);
    std::vector<uint8_t> cut = makeWav(1, 16, 2, 48000, 100);
    cut.resize(60);  // header then 4 frames
    src.add("cut.wav", cut);
    WavStream w;
    REQUIRE(w.open(src, "cut.wav", nullptr));
    CHECK(w.info().totalSamples == 4);
    src.add("zero.wav", makeWav(1, 16, 2, 48000, 100, false, false, 0));  // a recording whose header was never completed
    REQUIRE(w.open(src, "zero.wav", nullptr));
    CHECK(w.info().totalSamples == 100);
    CHECK(openDecoder(src, "zero.wav", nullptr) != nullptr);
    CHECK(openDecoder(src, "notes.txt", &why) == nullptr);
    CHECK(isPlayableFile("a/b.WAV"));
    CHECK_FALSE(isPlayableFile(".wav"));
}

TEST_CASE("TrackPlayer plays a 48 kHz WAV sample for sample and loops it without a seam") {
    config::MemoryFileSource src;
    constexpr uint32_t kFrames = 6000;
    src.add("loop.wav", makeWav(1, 16, 2, 48000, kFrames));
    PlayerRig rig;
    rig.player.setLoop(true);
    REQUIRE(rig.player.play(src, "loop.wav", nullptr));
    for (int i = 0; i < 400; ++i) rig.block();  // 25600 frames: four times through the file
    const TrackStatus s = rig.player.status();
    CHECK(s.state == TrackState::Playing);
    CHECK(s.loop);
    CHECK(s.loops >= 4);
    CHECK(s.positionFrames < kFrames);
    // Find the first full-level sample, then every later one follows the file around the loop
    size_t start = 0;
    while (start < rig.heard.size() && rig.heard[start] == 0.0f) ++start;
    size_t first = start + 600;  // past the 10 ms fade-in
    const float v0 = rig.heard[first];
    uint32_t offset = 0;
    while (offset < kFrames && static_cast<float>(expected(offset, 0)) / 32768.0f != v0) ++offset;
    REQUIRE(offset < kFrames);
    bool seamless = true;
    for (size_t k = first; k < rig.heard.size() && seamless; ++k) {
        const uint32_t frame = static_cast<uint32_t>((offset + (k - first)) % kFrames);
        seamless = rig.heard[k] == static_cast<float>(expected(frame, 0)) / 32768.0f;
        if (!seamless) FAIL("sample " << k << " frame " << frame);
    }

    // The next end finishes the track, once what is already decoded (0.7 s, here several passes) has played
    rig.player.setLoop(false);
    for (int i = 0; i < 1000 && rig.player.status().state != TrackState::Finished; ++i) rig.block();
    CHECK(rig.player.status().state == TrackState::Finished);
}

namespace {

// Pushes `frames` of a known ramp through the recorder as the audio thread would, servicing every `serviceEvery` blocks
std::vector<float> feed(Recorder& r, uint32_t frames, uint32_t serviceEvery, uint64_t& index) {
    std::vector<float> l(kBlock), rr(kBlock), all;
    for (uint32_t done = 0, block = 0; done < frames; done += kBlock, ++block) {
        for (uint32_t i = 0; i < kBlock; ++i, ++index) {
            l[i] = static_cast<float>(static_cast<int32_t>(index % 20000) - 10000) / 16384.0f;
            rr[i] = -l[i];
            all.push_back(l[i]);
        }
        const float* ch[2] = {l.data(), rr.data()};
        ConstAudioBlock b(ch, 2, kBlock, 0);
        r.push(b);
        if (serviceEvery && block % serviceEvery == 0) r.service();
    }
    return all;
}

}  // namespace

TEST_CASE("Recorder writes a 24-bit WAV the player reads back, without allocating on the audio side") {
    config::MemoryFileSource src;
    Recorder rec;
    REQUIRE(rec.configure(RecorderConfig{}));
    std::string why;
    REQUIRE(rec.start(src, "recordings/rec-001.wav", &why));
    CHECK(rec.status().recording);
    CHECK_FALSE(rec.start(src, "recordings/rec-002.wav", &why));  // one at a time
    uint64_t index = 0;
    std::vector<float> l(kBlock, 0.25f);
    const float* ch[1] = {l.data()};
    {
        testkit::AllocGuard guard;
        rec.push(ConstAudioBlock(ch, 1, kBlock, 0));  // a mono block is recorded on both sides
        CHECK(guard.allocations() == 0);
    }
    const std::vector<float> sent = feed(rec, 48000 * 3, 8, index);
    REQUIRE(rec.stop(&why));
    CHECK_FALSE(rec.status().recording);
    CHECK(rec.status().frames == kBlock + 48000 * 3);
    CHECK(rec.status().droppedFrames == 0);

    const std::vector<uint8_t>* file = src.find("recordings/rec-001.wav");
    REQUIRE(file);
    CHECK(file->size() == player::Recorder::kHeaderBytes + (kBlock + 48000 * 3) * 6);
    WavStream w;
    REQUIRE(w.open(src, "recordings/rec-001.wav", &why));
    CHECK(w.info().sampleRate == 48000);
    CHECK(w.info().totalSamples == kBlock + 48000 * 3);
    const std::vector<int16_t> pcm = decodeAll(w);
    CHECK(pcm[0] == static_cast<int16_t>(std::lrint(0.25f * 8388607.0f) >> 8));
    CHECK(pcm[1] == pcm[0]);
    bool same = true;
    for (size_t i = 0; i < sent.size() && same; ++i) {
        const int32_t v24 = static_cast<int32_t>(std::lrint(sent[i] * 8388607.0f));
        const int16_t left = pcm[(kBlock + i) * 2], right = pcm[(kBlock + i) * 2 + 1];
        same = left == static_cast<int16_t>(v24 >> 8) && right == static_cast<int16_t>((-v24) >> 8);
        if (!same) FAIL("frame " << i << ": " << left << " / " << right << " for " << v24);
    }
    CHECK_FALSE(rec.stop(&why));  // nothing to stop
}

TEST_CASE("Recorder: a slow card leaves a gap, a full card ends the recording with a playable file") {
    config::MemoryFileSource src;
    Recorder rec;
    RecorderConfig cfg;
    cfg.ringFrames = 8192;
    cfg.writeFrames = 2048;
    cfg.headerEveryFrames = 4096;
    REQUIRE(rec.configure(cfg));
    cfg.writeFrames = 1000;  // not whole 4 KiB blocks
    CHECK_FALSE(Recorder().configure(cfg));
    REQUIRE(rec.start(src, "slow.wav", nullptr));
    uint64_t index = 0;
    feed(rec, 16384, 0, index);  // never serviced: the ring fills, later blocks are dropped
    CHECK(rec.status().droppedFrames == 16384 - 8192);
    REQUIRE(rec.stop(nullptr));
    CHECK(src.find("slow.wav")->size() == player::Recorder::kHeaderBytes + 8192 * 6);

    std::string why;
    CHECK_FALSE(rec.start(src, "slow.wav", &why));  // never overwrites
    CHECK(why.find("exists") != std::string::npos);

    REQUIRE(rec.start(src, "full.wav", nullptr));
    feed(rec, 8192, 1, index);  // header written at 4096
    src.failWrites(true);
    feed(rec, 4096, 1, index);
    CHECK_FALSE(rec.status().recording);
    CHECK(rec.status().error.find("write error") != std::string::npos);
    src.failWrites(false);
    WavStream w;
    REQUIRE(w.open(src, "full.wav", nullptr));
    CHECK(w.info().totalSamples >= 4096);  // what reached the card before it failed
}

TEST_CASE("MemoryFileSource writers, renames and deletes") {
    config::MemoryFileSource src;
    auto w = src.create("a/b.bin", nullptr);
    REQUIRE(w);
    const uint8_t data[] = {1, 2, 3, 4};
    CHECK(w->append(data, 4));
    const uint8_t two[] = {9, 9};
    CHECK(w->overwrite(1, two, 2));
    CHECK(w->overwrite(3, two, 2));        // over the last byte and past the end
    CHECK_FALSE(w->overwrite(9, two, 2));  // a hole is refused
    CHECK_FALSE(w->close());               // the failed overwrite is reported
    CHECK(*src.find("a/b.bin") == std::vector<uint8_t>{1, 9, 9, 9, 9});
    CHECK(src.create("a/b.bin", nullptr) == nullptr);
    src.add("a/c.bin", "x");
    CHECK_FALSE(src.rename("a/b.bin", "a/c.bin", nullptr));
    CHECK(src.rename("a/b.bin", "a/d.bin", nullptr));
    CHECK(src.find("a/b.bin") == nullptr);
    CHECK(src.remove("a/d.bin", nullptr));
    CHECK_FALSE(src.remove("a/d.bin", nullptr));
}

TEST_CASE("a recording goes on in the same file after the card is recovered") {
    config::MemoryFileSource card;
    player::Recorder rec;
    player::RecorderConfig cfg;
    cfg.ringFrames = 8192;
    cfg.writeFrames = 2048;
    cfg.headerEveryFrames = 2048;
    REQUIRE(rec.configure(cfg));
    int recoveries = 0;
    size_t keep = 0;  // bytes the card still holds after its hiccup (what was synced)
    rec.setRecover([&] {
        ++recoveries;
        card.failWrites(false);
        auto* bytes = const_cast<std::vector<uint8_t>*>(card.find("rec.wav"));
        bytes->resize(keep);
        return true;
    });
    REQUIRE(rec.start(card, "rec.wav", nullptr));
    std::vector<float> left(64), right(64);
    uint32_t counter = 0;
    auto feedInto = [&](player::Recorder& r, int blocks) {
        for (int b = 0; b < blocks; ++b) {
            for (size_t i = 0; i < 64; ++i) {
                left[i] = static_cast<float>(counter % 1000) / 1000.0f;
                right[i] = -left[i];
                ++counter;
            }
            const float* ch[2] = {left.data(), right.data()};
            r.push(ConstAudioBlock{ch, 2, 64});
        }
    };
    auto feed = [&](int blocks) { feedInto(rec, blocks); };
    feed(64);  // 4096 frames: two header syncs
    rec.service();
    keep = card.find("rec.wav")->size() - 7;  // the card lost the last frames and kept a piece of one
    card.failWrites(true);
    feed(32);
    rec.service();
    CHECK(recoveries == 1);
    CHECK(rec.status().recording);
    CHECK(rec.status().droppedFrames == 2048);  // back to the last whole 4 KiB block of frames the card kept
    feed(32);
    REQUIRE(rec.stop(nullptr));
    const std::vector<uint8_t>& file = *card.find("rec.wav");
    constexpr size_t kH = player::Recorder::kHeaderBytes;
    const uint64_t frames = (file.size() - kH) / 6;
    CHECK(file.size() == kH + frames * 6);  // whole frames, the piece written over
    CHECK(frames == 128 * 64 - 2048);
    const uint32_t dataSize = static_cast<uint32_t>(file[kH - 4]) | static_cast<uint32_t>(file[kH - 3]) << 8 |
                              static_cast<uint32_t>(file[kH - 2]) << 16 | static_cast<uint32_t>(file[kH - 1]) << 24;
    CHECK(dataSize == frames * 6);

    // Without a way to recover, a write error ends the recording
    player::Recorder plain;
    REQUIRE(plain.configure(cfg));
    REQUIRE(plain.start(card, "plain.wav", nullptr));
    card.failWrites(true);
    feedInto(plain, 64);
    plain.service();
    CHECK_FALSE(plain.status().recording);
    CHECK(plain.status().error.find("write error") != std::string::npos);
    card.failWrites(false);
}
