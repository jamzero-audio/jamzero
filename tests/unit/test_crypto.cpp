#include <doctest.h>

#include <cstring>
#include <string>
#include <vector>

#include "jamzero/crypto/crypto.hpp"

using namespace jamzero;

namespace {

std::vector<uint8_t> hex(const char* s) {
    std::vector<uint8_t> out;
    for (size_t i = 0; s[i] && s[i + 1]; i += 2) out.push_back(static_cast<uint8_t>(std::stoul(std::string(s + i, 2), nullptr, 16)));
    return out;
}

}  // namespace

TEST_CASE("crypto: SHA-256 and HMAC-SHA256 known answers") {
    uint8_t out[32];
    crypto::sha256(reinterpret_cast<const uint8_t*>("abc"), 3, out);
    CHECK(std::vector<uint8_t>(out, out + 32) == hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    crypto::Sha256 parted;
    parted.update(reinterpret_cast<const uint8_t*>("a"), 1);
    parted.update(reinterpret_cast<const uint8_t*>("bc"), 2);
    parted.finish(out);
    CHECK(std::vector<uint8_t>(out, out + 32) == hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    // RFC 4231 test case 2, the message given in two parts
    const char* data = "what do ya want for nothing?";
    const crypto::Bytes parts[] = {{reinterpret_cast<const uint8_t*>(data), 10}, {reinterpret_cast<const uint8_t*>(data) + 10, 18}};
    crypto::hmacSha256(reinterpret_cast<const uint8_t*>("Jefe"), 4, parts, 2, out);
    CHECK(std::vector<uint8_t>(out, out + 32) == hex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
}

TEST_CASE("crypto: HKDF-SHA256 (RFC 5869 test case 1)") {
    const std::vector<uint8_t> ikm(22, 0x0b);
    const auto salt = hex("000102030405060708090a0b0c");
    const auto info = hex("f0f1f2f3f4f5f6f7f8f9");
    uint8_t okm[42];
    REQUIRE(crypto::hkdfSha256(salt.data(), salt.size(), ikm.data(), ikm.size(), info.data(), info.size(), okm, sizeof(okm)));
    CHECK(std::vector<uint8_t>(okm, okm + 42) ==
          hex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865"));
}

TEST_CASE("crypto: ChaCha keystream (RFC 8439 A.1 for 20 rounds, the published zero-key block for 12)") {
    const uint8_t key[32] = {};
    const uint8_t nonce[12] = {};
    uint8_t block[64];
    crypto::chachaKeystreamWord(20, key, nonce, 0, block);
    CHECK(std::vector<uint8_t>(block, block + 64) ==
          hex("76b8e0ada0f13d90405d6ae55386bd28bdd219b8a08ded1aa836efcc8b770dc7da41597c5157488d7724e03fb8d84a376a43b8f41518a11cc387b669b2ee6586"));
    crypto::chachaKeystreamWord(12, key, nonce, 0, block);
    CHECK(std::vector<uint8_t>(block, block + 64) ==
          hex("9bf49a6a0755f953811fce125f2683d50429c3bb49e074147e0089a52eae155f0564f879d27ae3c02ce82834acfa8c793a629f2ca0de6919610be82f411326be"));
}

TEST_CASE("crypto: ChaCha20-Poly1305 construction (RFC 8439 section 2.8.2)") {
    const auto key = hex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
    const auto iv = hex("070000004041424344454647");
    const std::string text = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    const std::vector<uint8_t> plain(text.begin(), text.end());
    const auto aad = hex("50515253c0c1c2c3c4c5c6c7");
    const auto expected = hex("d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc3ff4def08e4b7a9de576d26586cec64b6116"
                              "1ae10b594f09e26a7e902ecbd0600691");
    std::vector<uint8_t> sealed(plain.size() + crypto::kTagBytes), opened(plain.size());
    REQUIRE(crypto::chachaPolySeal(20, key.data(), iv.data(), aad.data(), aad.size(), plain.data(), plain.size(), sealed.data()));
    CHECK(sealed == expected);
    CHECK(crypto::chachaPolyOpen(20, key.data(), iv.data(), aad.data(), aad.size(), sealed.data(), sealed.size(), opened.data()));
    CHECK(opened == plain);
    CHECK_FALSE(crypto::chachaPolySeal(11, key.data(), iv.data(), nullptr, 0, plain.data(), plain.size(), sealed.data()));  // odd
}

TEST_CASE("crypto: the room AEAD (ChaCha12-Poly1305), tamper and in place") {
    const auto key = hex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
    const auto iv = hex("070000004041424344454647");
    std::vector<uint8_t> plain(200);
    for (size_t i = 0; i < plain.size(); ++i) plain[i] = static_cast<uint8_t>(i * 7 + 1);
    const auto aad = hex("50515253c0c1c2c3c4c5c6c7");
    crypto::Aead aead;
    CHECK_FALSE(aead.seal(iv.data(), nullptr, 0, plain.data(), plain.size(), nullptr));  // no key yet
    REQUIRE(aead.setKey(key.data()));
    std::vector<uint8_t> sealed(plain.size() + crypto::kTagBytes);
    REQUIRE(aead.seal(iv.data(), aad.data(), aad.size(), plain.data(), plain.size(), sealed.data()));
    // The same as the construction with 12 rounds, and not the one with 20
    std::vector<uint8_t> ref(sealed.size());
    REQUIRE(crypto::chachaPolySeal(12, key.data(), iv.data(), aad.data(), aad.size(), plain.data(), plain.size(), ref.data()));
    CHECK(sealed == ref);
    REQUIRE(crypto::chachaPolySeal(20, key.data(), iv.data(), aad.data(), aad.size(), plain.data(), plain.size(), ref.data()));
    CHECK(sealed != ref);

    std::vector<uint8_t> opened(plain.size());
    CHECK(aead.open(iv.data(), aad.data(), aad.size(), sealed.data(), sealed.size(), opened.data()));
    CHECK(opened == plain);

    // In place, both ways
    std::vector<uint8_t> buf = plain;
    buf.resize(plain.size() + crypto::kTagBytes);
    REQUIRE(aead.seal(iv.data(), aad.data(), aad.size(), buf.data(), plain.size(), buf.data()));
    CHECK(buf == sealed);
    REQUIRE(aead.open(iv.data(), aad.data(), aad.size(), buf.data(), buf.size(), buf.data()));
    CHECK(std::equal(plain.begin(), plain.end(), buf.begin()));

    // Any flipped bit of the ciphertext, the tag, the data or the nonce is refused
    for (size_t bit : {0u, 100u, 8u * 205u + 3u}) {
        auto bad = sealed;
        bad[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
        CHECK_FALSE(aead.open(iv.data(), aad.data(), aad.size(), bad.data(), bad.size(), opened.data()));
    }
    auto badAad = aad;
    badAad[0] ^= 1;
    CHECK_FALSE(aead.open(iv.data(), badAad.data(), badAad.size(), sealed.data(), sealed.size(), opened.data()));
    auto badIv = iv;
    badIv[11] ^= 1;
    CHECK_FALSE(aead.open(badIv.data(), aad.data(), aad.size(), sealed.data(), sealed.size(), opened.data()));
    CHECK_FALSE(aead.open(iv.data(), aad.data(), aad.size(), sealed.data(), crypto::kTagBytes - 1, opened.data()));
    // Empty message: a tag alone
    std::vector<uint8_t> tagOnly(crypto::kTagBytes);
    REQUIRE(aead.seal(iv.data(), aad.data(), aad.size(), nullptr, 0, tagOnly.data()));
    CHECK(aead.open(iv.data(), aad.data(), aad.size(), tagOnly.data(), tagOnly.size(), nullptr));
}

TEST_CASE("crypto: X25519 (RFC 7748 section 6.1)") {
    const auto alice = hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    const auto bob = hex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb");
    uint8_t base[32] = {9};
    uint8_t pa[32], pb[32], s1[32], s2[32];
    crypto::x25519(pa, alice.data(), base);
    crypto::x25519(pb, bob.data(), base);
    CHECK(std::vector<uint8_t>(pa, pa + 32) == hex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a"));
    CHECK(std::vector<uint8_t>(pb, pb + 32) == hex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f"));
    crypto::x25519(s1, alice.data(), pb);
    crypto::x25519(s2, bob.data(), pa);
    CHECK(std::vector<uint8_t>(s1, s1 + 32) == hex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742"));
    CHECK(crypto::equal(s1, s2, 32));
}

TEST_CASE("crypto: Elligator generators agree for one input and differ for another") {
    uint8_t h1[32], h2[32], g1[32], g1b[32], g2[32];
    crypto::sha256(reinterpret_cast<const uint8_t*>("code one"), 8, h1);
    crypto::sha256(reinterpret_cast<const uint8_t*>("code two"), 8, h2);
    crypto::elligatorMap(g1, h1);
    crypto::elligatorMap(g1b, h1);
    crypto::elligatorMap(g2, h2);
    CHECK(crypto::equal(g1, g1b, 32));
    CHECK_FALSE(crypto::equal(g1, g2, 32));
    // Diffie-Hellman on the mapped generator: a*(b*G) == b*(a*G)
    uint8_t a[32], b[32], ya[32], yb[32], ka[32], kb[32];
    REQUIRE(crypto::randomBytes(a, 32));
    REQUIRE(crypto::randomBytes(b, 32));
    crypto::x25519(ya, a, g1);
    crypto::x25519(yb, b, g1);
    crypto::x25519(ka, a, yb);
    crypto::x25519(kb, b, ya);
    CHECK(crypto::equal(ka, kb, 32));
}

TEST_CASE("crypto: ML-KEM-768 round trip and implicit rejection") {
    std::vector<uint8_t> pk(crypto::mlkem768::kPublicKeyBytes), sk(crypto::mlkem768::kSecretKeyBytes),
        ct(crypto::mlkem768::kCiphertextBytes);
    uint8_t ss1[32], ss2[32], ss3[32];
    REQUIRE(crypto::mlkem768::keypair(pk.data(), sk.data()));
    REQUIRE(crypto::mlkem768::encapsulate(ct.data(), ss1, pk.data()));
    REQUIRE(crypto::mlkem768::decapsulate(ss2, ct.data(), sk.data()));
    CHECK(crypto::equal(ss1, ss2, 32));
    ct[5] ^= 1;
    REQUIRE(crypto::mlkem768::decapsulate(ss3, ct.data(), sk.data()));
    CHECK_FALSE(crypto::equal(ss1, ss3, 32));
    // A public key whose coefficients are out of range is refused (FIPS 203 input check)
    std::fill(pk.begin(), pk.begin() + 384, 0xFF);
    CHECK_FALSE(crypto::mlkem768::encapsulate(ct.data(), ss1, pk.data()));
}

TEST_CASE("crypto: random bytes differ") {
    uint8_t a[32] = {}, b[32] = {};
    REQUIRE(crypto::randomBytes(a, 32));
    REQUIRE(crypto::randomBytes(b, 32));
    CHECK_FALSE(crypto::equal(a, b, 32));
    std::vector<uint8_t> big(1000);
    CHECK(crypto::randomBytes(big.data(), big.size()));
}
