// ESP-IDF backend: PSA Crypto (TF-PSA-Crypto 1.1 in ESP-IDF 6.1), whose drivers use the ESP32-P4's SHA engine and TRNG
#include <cstring>
#include <new>

#include "jamzero/crypto/crypto.hpp"
#include "psa/crypto.h"

namespace jamzero::crypto {

namespace {

bool initPsa() noexcept {
    static const bool ok = psa_crypto_init() == PSA_SUCCESS;
    return ok;
}

// A transient key for one HMAC or HKDF computation
psa_key_id_t importKey(psa_key_type_t type, psa_algorithm_t alg, psa_key_usage_t usage, const uint8_t* key, size_t size) {
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, type);
    psa_set_key_algorithm(&attr, alg);
    psa_set_key_usage_flags(&attr, usage);
    psa_key_id_t id = PSA_KEY_ID_NULL;
    if (psa_import_key(&attr, key, size, &id) != PSA_SUCCESS) return PSA_KEY_ID_NULL;
    return id;
}

}  // namespace

const char* backendName() noexcept { return "psa"; }

bool randomBytes(uint8_t* out, size_t size) noexcept { return initPsa() && psa_generate_random(out, size) == PSA_SUCCESS; }

void sha256(const uint8_t* data, size_t size, uint8_t out[kHashBytes]) noexcept {
    size_t n = 0;
    if (!initPsa() || psa_hash_compute(PSA_ALG_SHA_256, data, size, out, kHashBytes, &n) != PSA_SUCCESS) std::memset(out, 0, kHashBytes);
}

namespace {
psa_hash_operation_t* operation(unsigned char* state) { return std::launder(reinterpret_cast<psa_hash_operation_t*>(state)); }
}  // namespace

Sha256::Sha256() noexcept {
    static_assert(sizeof(psa_hash_operation_t) <= sizeof(state_) && alignof(psa_hash_operation_t) <= 8, "Sha256::state_ is too small");
    auto* const op = new (state_) psa_hash_operation_t(PSA_HASH_OPERATION_INIT);
    ok_ = initPsa() && psa_hash_setup(op, PSA_ALG_SHA_256) == PSA_SUCCESS;
}

Sha256::~Sha256() { psa_hash_abort(operation(state_)); }

void Sha256::update(const uint8_t* data, size_t size) noexcept { ok_ = ok_ && psa_hash_update(operation(state_), data, size) == PSA_SUCCESS; }

void Sha256::finish(uint8_t out[kHashBytes]) noexcept {
    size_t n = 0;
    if (!ok_ || psa_hash_finish(operation(state_), out, kHashBytes, &n) != PSA_SUCCESS) std::memset(out, 0, kHashBytes);
}

void hmacSha256(const uint8_t* key, size_t keySize, const Bytes* parts, size_t partCount, uint8_t out[kHashBytes]) noexcept {
    std::memset(out, 0, kHashBytes);
    if (!initPsa()) return;
    // PSA refuses an empty HMAC key; HMAC pads keys with zeros, so one zero byte is the same key
    static const uint8_t zero = 0;
    const psa_algorithm_t alg = PSA_ALG_HMAC(PSA_ALG_SHA_256);
    const psa_key_id_t id = importKey(PSA_KEY_TYPE_HMAC, alg, PSA_KEY_USAGE_SIGN_MESSAGE, keySize ? key : &zero, keySize ? keySize : 1);
    if (id == PSA_KEY_ID_NULL) return;
    psa_mac_operation_t op = PSA_MAC_OPERATION_INIT;
    bool ok = psa_mac_sign_setup(&op, id, alg) == PSA_SUCCESS;
    for (size_t i = 0; ok && i < partCount; ++i) {
        if (parts[i].data && parts[i].size > 0) ok = psa_mac_update(&op, parts[i].data, parts[i].size) == PSA_SUCCESS;
    }
    size_t n = 0;
    if (!ok || psa_mac_sign_finish(&op, out, kHashBytes, &n) != PSA_SUCCESS) {
        psa_mac_abort(&op);
        std::memset(out, 0, kHashBytes);
    }
    psa_destroy_key(id);
}

bool hkdfSha256(const uint8_t* salt, size_t saltSize, const uint8_t* ikm, size_t ikmSize, const uint8_t* info, size_t infoSize,
                uint8_t* out, size_t outSize) noexcept {
    if (!initPsa() || outSize > 255 * kHashBytes) return false;
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    bool ok = psa_key_derivation_setup(&op, PSA_ALG_HKDF(PSA_ALG_SHA_256)) == PSA_SUCCESS &&
              psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, salt, saltSize) == PSA_SUCCESS &&
              psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SECRET, ikm, ikmSize) == PSA_SUCCESS &&
              psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_INFO, info, infoSize) == PSA_SUCCESS &&
              psa_key_derivation_output_bytes(&op, out, outSize) == PSA_SUCCESS;
    psa_key_derivation_abort(&op);
    return ok;
}

}  // namespace jamzero::crypto
