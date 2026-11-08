#include <doctest.h>

#include <atomic>
#include <thread>
#include <vector>

#include "audionode/block_ring.hpp"
#include "audionode/spsc_queue.hpp"

using namespace audionode;

TEST_CASE("SpscQueue preserves order and reports full/empty") {
    SpscQueue<int> q(4);
    CHECK(q.capacity() == 4);
    int out = 0;
    CHECK_FALSE(q.tryPop(out));
    for (int i = 0; i < 4; ++i) CHECK(q.tryPush(i));
    CHECK_FALSE(q.tryPush(99));
    CHECK(q.size() == 4);
    for (int i = 0; i < 4; ++i) {
        REQUIRE(q.tryPop(out));
        CHECK(out == i);
    }
    CHECK(q.size() == 0);
}

TEST_CASE("SpscQueue rounds capacity up and wraps around") {
    SpscQueue<int> q(5);
    CHECK(q.capacity() == 8);
    int out = 0;
    for (int round = 0; round < 100; ++round) {
        CHECK(q.tryPush(round));
        REQUIRE(q.tryPop(out));
        CHECK(out == round);
    }
}

TEST_CASE("SpscQueue is correct under concurrent producer/consumer") {
    SpscQueue<uint32_t> q(64);
    constexpr uint32_t kCount = 200000;
    std::thread producer([&] {
        for (uint32_t i = 0; i < kCount;) {
            if (q.tryPush(i)) ++i;
        }
    });
    uint32_t expected = 0;
    bool ordered = true;
    while (expected < kCount) {
        uint32_t v;
        if (q.tryPop(v)) {
            if (v != expected) ordered = false;
            ++expected;
        }
    }
    producer.join();
    CHECK(ordered);
}

TEST_CASE("BlockRing copies blocks in order with their valid flag") {
    BlockRing ring;
    ring.configure(4, 2, 8);

    std::vector<float> l(8), r(8);
    const float* in[2] = {l.data(), r.data()};
    float* out[2];
    std::vector<float> ol(8), orr(8);
    out[0] = ol.data();
    out[1] = orr.data();

    for (int b = 0; b < 3; ++b) {
        for (int i = 0; i < 8; ++i) {
            l[i] = static_cast<float>(b * 10 + i);
            r[i] = -l[i];
        }
        REQUIRE(ring.tryWrite(ConstAudioBlock(in, 2, 8), b != 1));
    }
    CHECK(ring.size() == 3);

    for (int b = 0; b < 3; ++b) {
        AudioBlock blk{out, 2, 0, 0};
        bool valid = false;
        REQUIRE(ring.tryRead(blk, valid));
        CHECK(blk.frames == 8);
        CHECK(valid == (b != 1));
        CHECK(ol[3] == static_cast<float>(b * 10 + 3));
        CHECK(orr[3] == -ol[3]);
    }
    AudioBlock blk{out, 2, 0, 0};
    bool valid;
    CHECK_FALSE(ring.tryRead(blk, valid));
}

TEST_CASE("BlockRing rejects writes when full and mismatched blocks") {
    BlockRing ring;
    ring.configure(2, 1, 4);
    std::vector<float> s(4, 1.0f);
    const float* in[1] = {s.data()};
    CHECK(ring.tryWrite(ConstAudioBlock(in, 1, 4)));
    CHECK(ring.tryWrite(ConstAudioBlock(in, 1, 4)));
    CHECK_FALSE(ring.tryWrite(ConstAudioBlock(in, 1, 4)));       // full
    CHECK(ring.tryDrop());
    CHECK_FALSE(ring.tryWrite(ConstAudioBlock(in, 1, 5)));       // too many frames
    const float* in2[2] = {s.data(), s.data()};
    CHECK_FALSE(ring.tryWrite(ConstAudioBlock(in2, 2, 4)));      // wrong channel count
    CHECK(ring.tryWriteSilence(4, false));
}
