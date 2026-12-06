// ChaCha-Poly1305 with a choice of rounds: RFC 8439's AEAD construction (96-bit nonce, block counter from 1, Poly1305 one-time
// key from block 0, tag over aad | pad | ciphertext | pad | lengths), the ChaCha core written here, Poly1305 from Monocypher.
#include <cstring>

#include "jamzero/crypto/crypto.hpp"
#include "monocypher.h"

namespace jamzero::crypto {
namespace {

inline uint32_t load32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
inline void store32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}
inline uint32_t rotl(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

#define JZ_QR(a, b, c, d)          \
    a += b; d = rotl(d ^ a, 16);   \
    c += d; b = rotl(b ^ c, 12);   \
    a += b; d = rotl(d ^ a, 8);    \
    c += d; b = rotl(b ^ c, 7)

// One 64-byte keystream block: the state's words after `rounds` rounds, plus the input words, little endian
void chachaBlock(const uint32_t in[16], int rounds, uint8_t out[64]) {
    uint32_t x0 = in[0], x1 = in[1], x2 = in[2], x3 = in[3], x4 = in[4], x5 = in[5], x6 = in[6], x7 = in[7];
    uint32_t x8 = in[8], x9 = in[9], x10 = in[10], x11 = in[11], x12 = in[12], x13 = in[13], x14 = in[14], x15 = in[15];
    for (int i = 0; i < rounds; i += 2) {
        JZ_QR(x0, x4, x8, x12); JZ_QR(x1, x5, x9, x13); JZ_QR(x2, x6, x10, x14); JZ_QR(x3, x7, x11, x15);
        JZ_QR(x0, x5, x10, x15); JZ_QR(x1, x6, x11, x12); JZ_QR(x2, x7, x8, x13); JZ_QR(x3, x4, x9, x14);
    }
    const uint32_t x[16] = {x0, x1, x2, x3, x4, x5, x6, x7, x8, x9, x10, x11, x12, x13, x14, x15};
    for (int i = 0; i < 16; ++i) store32(out + 4 * i, x[i] + in[i]);
}
#undef JZ_QR

void initState(uint32_t s[16], const uint8_t key[32], const uint8_t nonce[12]) {
    s[0] = 0x61707865u;  // "expand 32-byte k"
    s[1] = 0x3320646eu;
    s[2] = 0x79622d32u;
    s[3] = 0x6b206574u;
    for (int i = 0; i < 8; ++i) s[4 + i] = load32(key + 4 * i);
    s[12] = 0;
    for (int i = 0; i < 3; ++i) s[13 + i] = load32(nonce + 4 * i);
}

// XOR with the keystream from block 1 on (in may equal out)
void crypt(uint32_t s[16], int rounds, const uint8_t* in, size_t size, uint8_t* out) {
    uint8_t ks[64];
    s[12] = 1;
    while (size > 0) {
        chachaBlock(s, rounds, ks);
        ++s[12];
        const size_t n = size < 64 ? size : 64;
        for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(in[i] ^ ks[i]);
        in += n;
        out += n;
        size -= n;
    }
    crypto_wipe(ks, sizeof(ks));
}

void tag(const uint8_t polyKey[32], const uint8_t* aad, size_t aadSize, const uint8_t* ct, size_t size, uint8_t mac[16]) {
    static const uint8_t zero[16] = {};
    crypto_poly1305_ctx ctx;
    crypto_poly1305_init(&ctx, polyKey);
    crypto_poly1305_update(&ctx, aad, aadSize);
    crypto_poly1305_update(&ctx, zero, (16 - aadSize % 16) % 16);
    crypto_poly1305_update(&ctx, ct, size);
    crypto_poly1305_update(&ctx, zero, (16 - size % 16) % 16);
    uint8_t lengths[16];
    for (int i = 0; i < 8; ++i) {
        lengths[i] = static_cast<uint8_t>(static_cast<uint64_t>(aadSize) >> (8 * i));
        lengths[8 + i] = static_cast<uint8_t>(static_cast<uint64_t>(size) >> (8 * i));
    }
    crypto_poly1305_update(&ctx, lengths, 16);
    crypto_poly1305_final(&ctx, mac);
}

}  // namespace

bool chachaPolySeal(int rounds, const uint8_t key[kKeyBytes], const uint8_t nonce[kNonceBytes], const uint8_t* aad,
                    size_t aadSize, const uint8_t* in, size_t size, uint8_t* out) noexcept {
    if (rounds <= 0 || rounds % 2 != 0) return false;
    uint32_t s[16];
    initState(s, key, nonce);
    uint8_t block0[64];
    chachaBlock(s, rounds, block0);
    crypt(s, rounds, in, size, out);
    tag(block0, aad, aadSize, out, size, out + size);
    crypto_wipe(block0, sizeof(block0));
    crypto_wipe(s, sizeof(s));
    return true;
}

bool chachaPolyOpen(int rounds, const uint8_t key[kKeyBytes], const uint8_t nonce[kNonceBytes], const uint8_t* aad,
                    size_t aadSize, const uint8_t* in, size_t sizeWithTag, uint8_t* out) noexcept {
    if (rounds <= 0 || rounds % 2 != 0 || sizeWithTag < kTagBytes) return false;
    const size_t size = sizeWithTag - kTagBytes;
    uint32_t s[16];
    initState(s, key, nonce);
    uint8_t block0[64], mac[16];
    chachaBlock(s, rounds, block0);
    tag(block0, aad, aadSize, in, size, mac);  // over the ciphertext, before anything is decrypted
    const bool ok = crypto_verify16(mac, in + size) == 0;
    if (ok) crypt(s, rounds, in, size, out);
    crypto_wipe(block0, sizeof(block0));
    crypto_wipe(s, sizeof(s));
    return ok;
}

uint32_t chachaKeystreamWord(int rounds, const uint8_t key[kKeyBytes], const uint8_t nonce[kNonceBytes], uint32_t counter,
                             uint8_t out[64]) noexcept {
    uint32_t s[16];
    initState(s, key, nonce);
    s[12] = counter;
    chachaBlock(s, rounds, out);
    return load32(out);
}

}  // namespace jamzero::crypto
