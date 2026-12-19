#pragma once

#include <cstddef>
#include <cstdint>

namespace jamzero::crypto {

// The primitives of the room encryption (network/room_security.hpp). SHA-256, HMAC, HKDF and random numbers have two
// backends: ESP-IDF's PSA Crypto (the ESP32-P4's SHA engine and TRNG) and a vendored BearSSL subset on computers.
// ChaCha12-Poly1305 (ChaCha here, Poly1305 from Monocypher), X25519 and Elligator 2 from Monocypher, ML-KEM-768 from mlkem-native, on every platform.
// Nothing here allocates; none of it may run on the audio thread.

constexpr size_t kKeyBytes = 32;
constexpr size_t kNonceBytes = 12;
constexpr size_t kTagBytes = 16;
constexpr size_t kHashBytes = 32;

// "psa" or "bearssl"
const char* backendName() noexcept;

// Fills `out` from the platform's cryptographic random source (getentropy, the P4's TRNG through PSA); false on failure
bool randomBytes(uint8_t* out, size_t size) noexcept;

void sha256(const uint8_t* data, size_t size, uint8_t out[kHashBytes]) noexcept;
// SHA-256 of data that comes in parts (the files of a firmware update)
class Sha256 {
public:
    Sha256() noexcept;
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    void update(const uint8_t* data, size_t size) noexcept;
    // Once, at the end; all zeros when the platform's engine failed
    void finish(uint8_t out[kHashBytes]) noexcept;

private:
    alignas(8) unsigned char state_[512];  // the backend's own
    [[maybe_unused]] bool ok_ = true;      // PSA can fail, BearSSL cannot
};
// HMAC-SHA256 of the concatenation of up to 4 parts (null parts are skipped)
struct Bytes {
    const uint8_t* data = nullptr;
    size_t size = 0;
};
void hmacSha256(const uint8_t* key, size_t keySize, const Bytes* parts, size_t partCount, uint8_t out[kHashBytes]) noexcept;
// HKDF-SHA256 (RFC 5869): extract with salt, expand with info into outSize bytes (at most 255 * 32); false on failure
bool hkdfSha256(const uint8_t* salt, size_t saltSize, const uint8_t* ikm, size_t ikmSize, const uint8_t* info, size_t infoSize,
                uint8_t* out, size_t outSize) noexcept;

// Constant time comparison and wiping
bool equal(const uint8_t* a, const uint8_t* b, size_t size) noexcept;
void wipe(void* data, size_t size) noexcept;

// The room encryption's AEAD: ChaCha12-Poly1305, RFC 8439's ChaCha20-Poly1305 construction with 12 rounds of ChaCha instead
// of 20 (96-bit nonce, 128-bit tag). The best known attacks reach 7 rounds; 12 is the margin chosen for live music (40% less
// work than 20). AES-256-GCM on the ESP32-P4's AES engine was measured first and dropped (doc/MEASUREMENTS.md, Room
// encryption): its fixed cost per call is too high for small datagrams. Output of seal and input of open: ciphertext followed
// by the tag (size + kTagBytes). `out` may equal `in`.
constexpr int kAeadRounds = 12;

// The construction with any even number of rounds (20: RFC 8439 exactly; the tests check both)
bool chachaPolySeal(int rounds, const uint8_t key[kKeyBytes], const uint8_t nonce[kNonceBytes], const uint8_t* aad,
                    size_t aadSize, const uint8_t* in, size_t size, uint8_t* out) noexcept;
bool chachaPolyOpen(int rounds, const uint8_t key[kKeyBytes], const uint8_t nonce[kNonceBytes], const uint8_t* aad,
                    size_t aadSize, const uint8_t* in, size_t sizeWithTag, uint8_t* out) noexcept;
// One keystream block at a given counter (tests: published ChaCha keystreams); returns its first word
uint32_t chachaKeystreamWord(int rounds, const uint8_t key[kKeyBytes], const uint8_t nonce[kNonceBytes], uint32_t counter,
                             uint8_t out[64]) noexcept;

class Aead {
public:
    Aead() noexcept = default;
    ~Aead() { clear(); }
    Aead(const Aead&) = delete;
    Aead& operator=(const Aead&) = delete;

    bool setKey(const uint8_t key[kKeyBytes]) noexcept;
    void clear() noexcept;
    bool hasKey() const noexcept { return hasKey_; }

    bool seal(const uint8_t nonce[kNonceBytes], const uint8_t* aad, size_t aadSize, const uint8_t* in, size_t size,
              uint8_t* out) noexcept;
    // False (and `out` unspecified) when the tag does not match
    bool open(const uint8_t nonce[kNonceBytes], const uint8_t* aad, size_t aadSize, const uint8_t* in, size_t sizeWithTag,
              uint8_t* out) noexcept;

private:
    bool hasKey_ = false;
    uint8_t key_[kKeyBytes] = {};
};

// X25519 (RFC 7748): `out` = scalar * point (u-coordinates); the scalar is clamped
void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]) noexcept;
// Elligator 2 (Monocypher's crypto_elligator_map): a point of Curve25519 from 32 uniform bytes, with no known discrete log
void elligatorMap(uint8_t point[32], const uint8_t hidden[32]) noexcept;

// ML-KEM-768 (FIPS 203, mlkem-native)
namespace mlkem768 {
constexpr size_t kPublicKeyBytes = 1184;
constexpr size_t kSecretKeyBytes = 2400;
constexpr size_t kCiphertextBytes = 1088;
constexpr size_t kSharedSecretBytes = 32;
bool keypair(uint8_t publicKey[kPublicKeyBytes], uint8_t secretKey[kSecretKeyBytes]) noexcept;
// False for a malformed public key (FIPS 203 modulus check)
bool encapsulate(uint8_t ciphertext[kCiphertextBytes], uint8_t shared[kSharedSecretBytes], const uint8_t publicKey[kPublicKeyBytes]) noexcept;
// Implicit rejection: a tampered ciphertext gives a pseudo-random secret, never an error
bool decapsulate(uint8_t shared[kSharedSecretBytes], const uint8_t ciphertext[kCiphertextBytes], const uint8_t secretKey[kSecretKeyBytes]) noexcept;
}  // namespace mlkem768

}  // namespace jamzero::crypto
