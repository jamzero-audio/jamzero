// Computer backend: BearSSL's SHA-256, HMAC and HKDF, and the system's random source
#include <cerrno>
#include <cstring>
#include <new>

#include "jamzero/crypto/crypto.hpp"

extern "C" {
#include "bearssl_hash.h"
#include "bearssl_hmac.h"
#include "bearssl_kdf.h"
}

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#else
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/random.h>
#endif
#endif

namespace jamzero::crypto {

const char* backendName() noexcept { return "bearssl"; }

bool randomBytes(uint8_t* out, size_t size) noexcept {
#if defined(_WIN32)
    return BCryptGenRandom(nullptr, out, static_cast<ULONG>(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    while (size > 0) {
        const size_t n = size < 256 ? size : 256;  // getentropy's limit
        if (getentropy(out, n) != 0) return false;
        out += n;
        size -= n;
    }
    return true;
#endif
}

void sha256(const uint8_t* data, size_t size, uint8_t out[kHashBytes]) noexcept {
    br_sha256_context ctx;
    br_sha256_init(&ctx);
    br_sha256_update(&ctx, data, size);
    br_sha256_out(&ctx, out);
}

namespace {
br_sha256_context* context(unsigned char* state) { return std::launder(reinterpret_cast<br_sha256_context*>(state)); }
}  // namespace

Sha256::Sha256() noexcept {
    static_assert(sizeof(br_sha256_context) <= sizeof(state_) && alignof(br_sha256_context) <= 8, "Sha256::state_ is too small");
    br_sha256_init(new (state_) br_sha256_context);
}

Sha256::~Sha256() = default;

void Sha256::update(const uint8_t* data, size_t size) noexcept { br_sha256_update(context(state_), data, size); }

void Sha256::finish(uint8_t out[kHashBytes]) noexcept { br_sha256_out(context(state_), out); }

void hmacSha256(const uint8_t* key, size_t keySize, const Bytes* parts, size_t partCount, uint8_t out[kHashBytes]) noexcept {
    br_hmac_key_context kc;
    br_hmac_key_init(&kc, &br_sha256_vtable, key, keySize);
    br_hmac_context ctx;
    br_hmac_init(&ctx, &kc, 0);
    for (size_t i = 0; i < partCount; ++i) {
        if (parts[i].data && parts[i].size > 0) br_hmac_update(&ctx, parts[i].data, parts[i].size);
    }
    br_hmac_out(&ctx, out);
    wipe(&kc, sizeof(kc));
    wipe(&ctx, sizeof(ctx));
}

bool hkdfSha256(const uint8_t* salt, size_t saltSize, const uint8_t* ikm, size_t ikmSize, const uint8_t* info, size_t infoSize,
                uint8_t* out, size_t outSize) noexcept {
    if (outSize > 255 * kHashBytes) return false;
    br_hkdf_context ctx;
    // An empty salt is a string of HashLen zeros (RFC 5869), which is what BearSSL does for a zero-length salt
    br_hkdf_init(&ctx, &br_sha256_vtable, saltSize ? salt : reinterpret_cast<const uint8_t*>(""), saltSize);
    br_hkdf_inject(&ctx, ikm, ikmSize);
    br_hkdf_flip(&ctx);
    br_hkdf_produce(&ctx, info, infoSize, out, outSize);
    wipe(&ctx, sizeof(ctx));
    return true;
}

}  // namespace jamzero::crypto
