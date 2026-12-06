#include <cstring>

#include "jamzero/crypto/crypto.hpp"
#include "monocypher.h"

extern "C" {
#define MLK_CONFIG_FILE "mlkem_config.h"
#include "mlkem_native.h"
// mlkem-native's random source
int jamzero_crypto_random(uint8_t* out, size_t size) { return jamzero::crypto::randomBytes(out, size) ? 0 : -1; }
}

namespace jamzero::crypto {

bool equal(const uint8_t* a, const uint8_t* b, size_t size) noexcept {
    uint8_t diff = 0;
    for (size_t i = 0; i < size; ++i) diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

void wipe(void* data, size_t size) noexcept { crypto_wipe(data, size); }

bool Aead::setKey(const uint8_t key[kKeyBytes]) noexcept {
    std::memcpy(key_, key, kKeyBytes);
    hasKey_ = true;
    return true;
}

void Aead::clear() noexcept {
    crypto_wipe(key_, sizeof(key_));
    hasKey_ = false;
}

bool Aead::seal(const uint8_t nonce[kNonceBytes], const uint8_t* aad, size_t aadSize, const uint8_t* in, size_t size,
                uint8_t* out) noexcept {
    if (!hasKey_) return false;
    crypto_aead_ctx ctx;
    crypto_aead_init_ietf(&ctx, key_, nonce);
    crypto_aead_write(&ctx, out, out + size, aad, aadSize, in, size);
    crypto_wipe(&ctx, sizeof(ctx));
    return true;
}

bool Aead::open(const uint8_t nonce[kNonceBytes], const uint8_t* aad, size_t aadSize, const uint8_t* in, size_t sizeWithTag,
                uint8_t* out) noexcept {
    if (!hasKey_ || sizeWithTag < kTagBytes) return false;
    const size_t size = sizeWithTag - kTagBytes;
    uint8_t tag[kTagBytes];
    std::memcpy(tag, in + size, kTagBytes);  // `out` may overwrite `in`
    crypto_aead_ctx ctx;
    crypto_aead_init_ietf(&ctx, key_, nonce);
    const int r = crypto_aead_read(&ctx, out, tag, aad, aadSize, in, size);
    crypto_wipe(&ctx, sizeof(ctx));
    return r == 0;
}

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]) noexcept { crypto_x25519(out, scalar, point); }

void elligatorMap(uint8_t point[32], const uint8_t hidden[32]) noexcept { crypto_elligator_map(point, hidden); }

namespace mlkem768 {

static_assert(kPublicKeyBytes == MLKEM768_PUBLICKEYBYTES && kSecretKeyBytes == MLKEM768_SECRETKEYBYTES &&
              kCiphertextBytes == MLKEM768_CIPHERTEXTBYTES && kSharedSecretBytes == MLKEM_BYTES);

bool keypair(uint8_t publicKey[kPublicKeyBytes], uint8_t secretKey[kSecretKeyBytes]) noexcept {
    return jz_mlkem_keypair(publicKey, secretKey) == 0;
}

bool encapsulate(uint8_t ciphertext[kCiphertextBytes], uint8_t shared[kSharedSecretBytes], const uint8_t publicKey[kPublicKeyBytes]) noexcept {
    return jz_mlkem_enc(ciphertext, shared, publicKey) == 0;
}

bool decapsulate(uint8_t shared[kSharedSecretBytes], const uint8_t ciphertext[kCiphertextBytes], const uint8_t secretKey[kSecretKeyBytes]) noexcept {
    return jz_mlkem_dec(shared, ciphertext, secretKey) == 0;
}

}  // namespace mlkem768

}  // namespace jamzero::crypto
