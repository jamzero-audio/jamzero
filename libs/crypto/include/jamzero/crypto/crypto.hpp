#pragma once

#include <cstddef>
#include <cstdint>

namespace jamzero::crypto {

// The primitives of the room encryption (network/room_security.hpp). SHA-256, HMAC, HKDF and random numbers have two
// backends: ESP-IDF's PSA Crypto (the ESP32-P4's SHA engine and TRNG) and a vendored BearSSL subset on computers.
// ChaCha20-Poly1305, X25519 and Elligator 2 come from Monocypher, ML-KEM-768 from mlkem-native, on every platform.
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

// ChaCha20-Poly1305 (RFC 8439): 96-bit nonce, 128-bit tag, Monocypher's constant-time code on every platform. Chosen over
// AES-256-GCM after measuring both on the ESP32-P4 (doc/MEASUREMENTS.md, Room encryption): its AES engine through PSA cost
// 166 us per stereo block, a fixed cost per call that small datagrams cannot amortize. Output of seal and input of open:
// ciphertext followed by the tag (size + kTagBytes). `out` may equal `in`.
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
