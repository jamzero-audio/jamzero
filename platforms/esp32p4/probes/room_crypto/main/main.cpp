// Room encryption on the ESP32-P4 (see run.sh): known answers of every primitive through the PSA backend, then what the
// network task pays per datagram (seal and open at AoO's sizes, 1 to 8 peers per 1.33 ms block, worst case over 10 s), what
// a handshake costs on the security thread, and the memory of each part.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "esp_cpu.h"
#include "esp_private/esp_clk.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jamzero/crypto/crypto.hpp"
#include "jamzero/network/room_security.hpp"
#include "jamzero/network/secure_envelope.hpp"

using namespace jamzero;
using namespace jamzero::network;

namespace {

bool gAllPass = true;

std::vector<uint8_t> hex(const char* s) {
    std::vector<uint8_t> out;
    for (size_t i = 0; s[i] && s[i + 1]; i += 2) {
        char b[3] = {s[i], s[i + 1], 0};
        out.push_back(static_cast<uint8_t>(std::strtoul(b, nullptr, 16)));
    }
    return out;
}

void check(const char* what, bool ok) {
    std::printf("CRYPTO known answer %-42s %s\n", what, ok ? "PASS" : "FAIL");
    gAllPass = gAllPass && ok;
}

void knownAnswers() {
    uint8_t out[64];
    crypto::sha256(reinterpret_cast<const uint8_t*>("abc"), 3, out);
    check("SHA-256", std::vector<uint8_t>(out, out + 32) == hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const crypto::Bytes part{reinterpret_cast<const uint8_t*>("what do ya want for nothing?"), 28};
    crypto::hmacSha256(reinterpret_cast<const uint8_t*>("Jefe"), 4, &part, 1, out);
    check("HMAC-SHA256 (RFC 4231 2)", std::vector<uint8_t>(out, out + 32) == hex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    const std::vector<uint8_t> ikm(22, 0x0b);
    const auto salt = hex("000102030405060708090a0b0c");
    const auto info = hex("f0f1f2f3f4f5f6f7f8f9");
    const bool hk = crypto::hkdfSha256(salt.data(), salt.size(), ikm.data(), ikm.size(), info.data(), info.size(), out, 42);
    check("HKDF-SHA256 (RFC 5869 1)", hk && std::vector<uint8_t>(out, out + 42) ==
                                               hex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865"));
    const auto key = hex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
    const auto iv = hex("070000004041424344454647");
    const auto plain = hex("4c616469657320616e642047656e746c656d656e206f662074686520636c617373206f66202739393a204966204920636f756c64206f6666657220796f75206f6e6c79206f6e652074697020666f7220746865206675747572652c2073756e73637265656e20776f756c642062652069742e");
    const auto aad = hex("50515253c0c1c2c3c4c5c6c7");
    const auto expected = hex("d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc3ff4def08e4b7a9de576d26586cec64b6116"
                              "1ae10b594f09e26a7e902ecbd0600691");
    std::vector<uint8_t> sealed(plain.size() + 16), opened(plain.size());
    const bool s = crypto::chachaPolySeal(20, key.data(), iv.data(), aad.data(), aad.size(), plain.data(), plain.size(), sealed.data());
    check("ChaCha20-Poly1305 seal (RFC 8439 2.8.2)", s && sealed == expected);
    uint8_t zero[32] = {}, block[64];
    crypto::chachaKeystreamWord(12, zero, zero, 0, block);
    check("ChaCha12 keystream (zero key)", std::vector<uint8_t>(block, block + 64) ==
          hex("9bf49a6a0755f953811fce125f2683d50429c3bb49e074147e0089a52eae155f0564f879d27ae3c02ce82834acfa8c793a629f2ca0de6919610be82f411326be"));
    crypto::Aead aead;
    aead.setKey(key.data());
    const bool s12 = aead.seal(iv.data(), aad.data(), aad.size(), plain.data(), plain.size(), sealed.data());
    check("ChaCha12-Poly1305 round trip", s12 && aead.open(iv.data(), aad.data(), aad.size(), sealed.data(), sealed.size(), opened.data()) && opened == plain);
    sealed[3] ^= 1;
    check("ChaCha12-Poly1305 refuses a flipped bit", !aead.open(iv.data(), aad.data(), aad.size(), sealed.data(), sealed.size(), opened.data()));
    const auto alice = hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    const auto bobPub = hex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    crypto::x25519(out, alice.data(), bobPub.data());
    check("X25519 (RFC 7748 6.1)", std::vector<uint8_t>(out, out + 32) == hex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742"));
    std::vector<uint8_t> pk(crypto::mlkem768::kPublicKeyBytes), sk(crypto::mlkem768::kSecretKeyBytes), ct(crypto::mlkem768::kCiphertextBytes);
    uint8_t s1[32], s2[32];
    const bool kem = crypto::mlkem768::keypair(pk.data(), sk.data()) && crypto::mlkem768::encapsulate(ct.data(), s1, pk.data()) &&
                     crypto::mlkem768::decapsulate(s2, ct.data(), sk.data());
    check("ML-KEM-768 round trip", kem && crypto::equal(s1, s2, 32));
    uint8_t r1[32] = {}, r2[32] = {};
    check("random source", crypto::randomBytes(r1, 32) && crypto::randomBytes(r2, 32) && !crypto::equal(r1, r2, 32));
}

struct Times {
    std::vector<uint32_t> us100;  // hundredths of a microsecond
    void add(uint32_t cycles) { us100.push_back(static_cast<uint32_t>(uint64_t(cycles) * 100 / (esp_clk_cpu_freq() / 1000000))); }
    void print(const char* what) {
        std::sort(us100.begin(), us100.end());
        uint64_t sum = 0;
        for (uint32_t v : us100) sum += v;
        auto at = [&](double q) { return us100[std::min(us100.size() - 1, static_cast<size_t>(q * us100.size()))] / 100.0; };
        std::printf("CRYPTO %-44s n %5u  mean %8.2f us  p50 %8.2f  p99 %8.2f  max %8.2f\n", what, static_cast<unsigned>(us100.size()),
                    sum / 100.0 / us100.size(), at(0.5), at(0.99), us100.back() / 100.0);
    }
};

// One datagram size at a time: seal, then open at a receiver that knows the sender
void sealOpen(size_t size, int iterations) {
    RoomKey key;
    key.id = 0x1234;
    crypto::randomBytes(key.secret.data(), 32);
    EnvelopeSealer sealer;
    sealer.setKey(key);
    EnvelopeOpener opener;
    opener.setKeys(&key, 1);
    std::vector<uint8_t> plain(size, 0x5A), sealed(kEnvelopeMaxBytes), out(kEnvelopeMaxBytes);
    Times ts, to;
    for (int i = 0; i < iterations; ++i) {
        uint32_t c0 = esp_cpu_get_cycle_count();
        const size_t n = sealer.seal(plain.data(), plain.size(), sealed.data(), sealed.size());
        uint32_t c1 = esp_cpu_get_cycle_count();
        size_t outSize = 0;
        const auto r = opener.open(sealed.data(), n, out.data(), out.size(), outSize, 0);
        uint32_t c2 = esp_cpu_get_cycle_count();
        if (r != EnvelopeOpener::Result::Ok || outSize != size) {
            std::printf("CRYPTO open failed at %d\n", i);
            gAllPass = false;
            return;
        }
        if (i > 0) {  // the first one sets the opener's sender up (one key derivation)
            ts.add(c1 - c0);
            to.add(c2 - c1);
        }
    }
    Times t20;
    for (int i = 0; i < iterations / 4; ++i) {
        uint8_t nonce[12] = {};
        uint32_t c0 = esp_cpu_get_cycle_count();
        crypto::chachaPolySeal(20, key.secret.data(), nonce, nullptr, 0, plain.data(), plain.size(), sealed.data());
        t20.add(esp_cpu_get_cycle_count() - c0);
    }
    char what[64];
    std::snprintf(what, sizeof(what), "(ChaCha20 for comparison) seal %4u bytes", static_cast<unsigned>(size));
    t20.print(what);
    std::snprintf(what, sizeof(what), "seal %4u bytes", static_cast<unsigned>(size));
    ts.print(what);
    std::snprintf(what, sizeof(what), "open %4u bytes", static_cast<unsigned>(size));
    to.print(what);
}

// A room of `peers` others, block after block for 10 s: each block, AoO sends one datagram per member (its sink's) and
// receives one from each; the time is what the network task spends sealing and opening in that block
void roomLoad(int peers, size_t size) {
    RoomKey key;
    key.id = 0x4321;
    crypto::randomBytes(key.secret.data(), 32);
    EnvelopeSealer us;
    us.setKey(key);
    std::vector<EnvelopeSealer> them(static_cast<size_t>(peers));
    for (auto& s : them) s.setKey(key);
    EnvelopeOpener opener;
    opener.setKeys(&key, 1);
    std::vector<uint8_t> plain(size, 0x33), buf(kEnvelopeMaxBytes), out(kEnvelopeMaxBytes);
    std::vector<std::vector<uint8_t>> incoming(static_cast<size_t>(peers), std::vector<uint8_t>(kEnvelopeMaxBytes));
    std::vector<size_t> incomingSize(static_cast<size_t>(peers));
    Times perBlock;
    const int blocks = 7500;  // 10 s of 64-frame blocks at 48 kHz
    for (int b = 0; b < blocks; ++b) {
        for (int p = 0; p < peers; ++p) incomingSize[p] = them[p].seal(plain.data(), plain.size(), incoming[p].data(), incoming[p].size());
        uint32_t c0 = esp_cpu_get_cycle_count();
        for (int p = 0; p < peers; ++p) us.seal(plain.data(), plain.size(), buf.data(), buf.size());
        for (int p = 0; p < peers; ++p) {
            size_t n = 0;
            opener.open(incoming[p].data(), incomingSize[p], out.data(), out.size(), n, 0);
        }
        uint32_t c1 = esp_cpu_get_cycle_count();
        if (b > 0) perBlock.add(c1 - c0);
    }
    char what[64];
    std::snprintf(what, sizeof(what), "room of %d peers, %u-byte blocks, per block", peers, static_cast<unsigned>(size));
    perBlock.print(what);
    std::sort(perBlock.us100.begin(), perBlock.us100.end());
    uint64_t sum = 0;
    for (uint32_t v : perBlock.us100) sum += v;
    std::printf("CRYPTO   -> %.2f%% of a core at 750 blocks/s (mean), worst block %.2f%% of its 1333 us\n",
                sum / 100.0 / perBlock.us100.size() / 1333.3 * 100.0, perBlock.us100.back() / 100.0 / 1333.3 * 100.0);
}

template <typename F>
void timeIt(const char* what, int n, F&& f) {
    Times t;
    for (int i = 0; i < n; ++i) {
        uint32_t c0 = esp_cpu_get_cycle_count();
        f();
        t.add(esp_cpu_get_cycle_count() - c0);
    }
    t.print(what);
}

// The parts of one 448-byte seal: 8 keystream blocks (12 and 20 rounds) and Poly1305 over the same bytes
extern "C" void crypto_poly1305(uint8_t mac[16], const uint8_t* message, size_t message_size, const uint8_t key[32]);
void parts() {
    uint8_t key[32] = {1}, nonce[12] = {2}, block[64], msg[448] = {3}, mac[16];
    for (int rounds : {12, 20}) {
        char what[64];
        std::snprintf(what, sizeof(what), "8 ChaCha%d blocks (448 bytes of keystream)", rounds);
        timeIt(what, 200, [&] { for (uint32_t c = 0; c < 8; ++c) crypto::chachaKeystreamWord(rounds, key, nonce, c, block); });
    }
    timeIt("Poly1305 over 448 bytes", 200, [&] { crypto_poly1305(mac, msg, sizeof(msg), key); });
}

void handshakeCosts() {
    uint8_t a[32], g[32], o[32], h[32] = {1};
    crypto::randomBytes(a, 32);
    crypto::elligatorMap(g, h);
    timeIt("X25519 scalar multiplication", 20, [&] { crypto::x25519(o, a, g); });
    timeIt("Elligator 2 map", 20, [&] { crypto::elligatorMap(g, h); });
    std::vector<uint8_t> pk(crypto::mlkem768::kPublicKeyBytes), sk(crypto::mlkem768::kSecretKeyBytes), ct(crypto::mlkem768::kCiphertextBytes);
    uint8_t ss[32];
    timeIt("ML-KEM-768 keypair", 20, [&] { crypto::mlkem768::keypair(pk.data(), sk.data()); });
    timeIt("ML-KEM-768 encapsulate", 20, [&] { crypto::mlkem768::encapsulate(ct.data(), ss, pk.data()); });
    timeIt("ML-KEM-768 decapsulate", 20, [&] { crypto::mlkem768::decapsulate(ss, ct.data(), sk.data()); });
    RoomKey key;
    key.id = 5;
    uint8_t k[32];
    uint64_t sender = 1;
    timeIt("sender key derivation (HKDF)", 50, [&] { deriveSenderKey(key, sender++, k); });
    crypto::Aead aead;
    timeIt("ChaCha20-Poly1305 key setup", 50, [&] { aead.setKey(k); });

    // Two engines in this task, handing their datagrams to each other: the time each spends, handshake and first key included
    RoomSecurityConfig ca, cb;
    ca.code = cb.code = "7E1F2A9C11B0";
    ca.port = cb.port = 9000;
    ca.memberId = 1;
    cb.memberId = 2;
    const size_t heap0 = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    RoomSecurity ea(ca), eb(cb);
    const Endpoint pa = Endpoint::make(10, 0, 0, 1, 9000), pb = Endpoint::make(10, 0, 0, 2, 9000);
    uint64_t cyclesA = 0, cyclesB = 0;
    uint64_t now = 1000;
    size_t peakHeap = 0;
    for (int step = 0; step < 300 && !(ea.keys().send.id && eb.keys().send.id); ++step, now += 10) {
        uint32_t c0 = esp_cpu_get_cycle_count();
        ea.tick(now);
        uint32_t c1 = esp_cpu_get_cycle_count();
        eb.tick(now);
        uint32_t c2 = esp_cpu_get_cycle_count();
        cyclesA += c1 - c0;
        cyclesB += c2 - c1;
        RoomSecurity::Outgoing o;
        while (ea.popOutgoing(o)) {
            c0 = esp_cpu_get_cycle_count();
            eb.onDatagram(o.bytes.data(), o.bytes.size(), pa, now);
            cyclesB += esp_cpu_get_cycle_count() - c0;
        }
        while (eb.popOutgoing(o)) {
            c0 = esp_cpu_get_cycle_count();
            ea.onDatagram(o.bytes.data(), o.bytes.size(), pb, now);
            cyclesA += esp_cpu_get_cycle_count() - c0;
        }
        peakHeap = std::max(peakHeap, heap0 - heap_caps_get_free_size(MALLOC_CAP_8BIT));
    }
    const double mhz = esp_clk_cpu_freq() / 1e6;
    std::printf("CRYPTO admission of a member (CPace + ML-KEM, key offer): initiator %.2f ms, responder %.2f ms, keys %s; "
                "heap used %u bytes at most\n",
                cyclesA / mhz / 1000.0, cyclesB / mhz / 1000.0, ea.keys().send.id && ea.keys().send.id == eb.keys().send.id ? "shared" : "NOT SHARED",
                static_cast<unsigned>(peakHeap));
    gAllPass = gAllPass && ea.keys().send.id != 0 && ea.keys().send.id == eb.keys().send.id;
}

void memory() {
    const size_t h0 = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    auto* opener = new EnvelopeOpener();
    const size_t h1 = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    std::printf("CRYPTO memory: EnvelopeOpener %u bytes (16 senders), EnvelopeSealer %u bytes, Aead %u bytes, RoomSecurity %u bytes + peers\n",
                static_cast<unsigned>(h0 - h1 + sizeof(EnvelopeOpener)), static_cast<unsigned>(sizeof(EnvelopeSealer)),
                static_cast<unsigned>(sizeof(crypto::Aead)), static_cast<unsigned>(sizeof(RoomSecurity)));
    delete opener;
}

void probeTask(void*) {
    std::printf("CRYPTO backend %s, CPU %u MHz\n", crypto::backendName(), static_cast<unsigned>(esp_clk_cpu_freq() / 1000000));
    knownAnswers();
    // Datagram sizes: a clock ping, a mono 24-bit block of 64 frames, a stereo one (with AoO's header), AoO's largest
    for (size_t size : {31u, 256u, 448u, 512u}) sealOpen(size, 2000);
    for (int peers : {1, 3, 8}) roomLoad(peers, 448);
    parts();
    handshakeCosts();
    memory();
    std::printf("CRYPTO stack of the probe task unused: %u bytes of 32768\n", static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    std::printf("JAMZERO_CRYPTO_RESULT %s\n", gAllPass ? "PASS" : "FAIL");
    std::printf("PROBE_DONE\n");
    vTaskDelete(nullptr);
}

}  // namespace

extern "C" void app_main() {
    // Core 0 (the network task's core in the firmware), at the network task's priority
    xTaskCreatePinnedToCore(probeTask, "probe", 32768, nullptr, 10, nullptr, 0);
}
