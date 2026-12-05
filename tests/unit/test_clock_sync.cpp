#include <doctest.h>

#include <cstring>
#include <random>
#include <vector>

#include "jamzero/network/clock_sync.hpp"

using namespace jamzero::network;

namespace {

// Datagrams sent by one node, delivered later by the test
struct Outbox final : IPacketTransport {
    struct Packet {
        std::vector<uint8_t> data;
        Endpoint to;
    };
    std::vector<Packet> sent;
    void sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept override {
        sent.push_back({std::vector<uint8_t>(data, data + size), to});
    }
};

}  // namespace

TEST_CASE("the reference fit follows a drifting clock from noisy offsets") {
    // Our clock runs 33 ppm fast; offsets carry +-40 us of noise, and every seventh comes from a slow, skewed trip
    ReferenceFit fit;
    std::mt19937 rng(5);
    std::uniform_int_distribution<int> noise(-40, 40);
    for (int s = 1; s <= 120; ++s) {
        const int64_t local = 5000000 + int64_t(s) * 1000000;
        const int64_t ref = static_cast<int64_t>(static_cast<double>(local) / (1.0 + 33e-6)) + 1265000000;
        const bool slow = s % 7 == 0;
        fit.addSample(local, local - ref + noise(rng) + (slow ? 5000 : 0), slow ? 28000 : 8000);
    }
    CHECK(fit.locked());
    CHECK(fit.ppm() == doctest::Approx(-33.0).epsilon(0.05));
    CHECK(std::abs(fit.errorUs()) < 60);
}

TEST_CASE("two nodes elect the smaller instance and the other follows its rate") {
    // Node b's clock runs 100 ppm fast against a's; one-way delay 3 ms each way
    const Endpoint ea = Endpoint::make(10, 0, 0, 1, 9000), eb = Endpoint::make(10, 0, 0, 2, 9000);
    ClockSync a(5), b(9);
    Outbox oa, ob;
    const auto bTime = [](int64_t trueUs) { return static_cast<int64_t>(static_cast<double>(trueUs) * (1.0 + 100e-6)) + 777000000; };
    int64_t prevAoo = 0;
    for (int64_t t = 0; t <= 90000000; t += 10000) {
        a.pump(t, &eb, 1, oa);
        b.pump(bTime(t), &ea, 1, ob);
        // Delivered 3 ms later (a step of 10 ms here: delivered at the next step, stamped at its true time + 3 ms)
        for (auto& p : oa.sent) b.onDatagram(p.data.data(), static_cast<uint32_t>(p.data.size()), ea, bTime(t + 3000), ob);
        oa.sent.clear();
        for (auto& p : ob.sent) a.onDatagram(p.data.data(), static_cast<uint32_t>(p.data.size()), eb, t + 3000, oa);
        ob.sent.clear();
        // The stamps never step: every 10 ms of b's clock gives 10 ms of a's rate, give or take the slew
        const int64_t aoo = b.aooTimeUs(bTime(t));
        if (prevAoo != 0) CHECK(std::abs((aoo - prevAoo) - 10000) < 5);
        prevAoo = aoo;
    }
    CHECK(a.status().isReference);
    CHECK_FALSE(b.status().isReference);
    CHECK(b.status().reference == 5);
    CHECK(b.status().locked);
    CHECK(b.status().ppm == doctest::Approx(-100.0).epsilon(0.02));
    CHECK(b.status().rttUs >= 6000);
}

TEST_CASE("malformed clock datagrams are ignored") {
    ClockSync c(3);
    Outbox out;
    const Endpoint from = Endpoint::make(10, 0, 0, 7, 9000);
    uint8_t buf[kClockDatagramSize] = {'J', 'Z', 'C', 'L', 'K', 1, 0};
    CHECK(isClockDatagram(buf, sizeof(buf)));
    CHECK_FALSE(isClockDatagram(buf, sizeof(buf) - 1));
    // Instance 0, then an unknown type, then another version: no answer, no peer
    c.onDatagram(buf, sizeof(buf), from, 1000, out);
    buf[7] = 4;
    buf[6] = 9;
    c.onDatagram(buf, sizeof(buf), from, 1000, out);
    buf[6] = 0;
    buf[5] = 2;
    c.onDatagram(buf, sizeof(buf), from, 1000, out);
    // Our own instance (an echo)
    buf[5] = 1;
    buf[7] = 3;
    c.onDatagram(buf, sizeof(buf), from, 1000, out);
    CHECK(out.sent.empty());
    CHECK(c.status().peers == 0);
    // A valid ping is answered
    buf[7] = 4;
    c.onDatagram(buf, sizeof(buf), from, 1000, out);
    CHECK(out.sent.size() == 1);
}
