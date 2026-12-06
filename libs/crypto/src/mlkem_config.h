/* mlkem-native configuration for JamZero: ML-KEM-768 only, our namespace, the platform's random source (crypto::randomBytes) */
#ifndef JAMZERO_MLKEM_CONFIG_H
#define JAMZERO_MLKEM_CONFIG_H
#define MLK_CONFIG_PARAMETER_SET 768
#define MLK_CONFIG_NAMESPACE_PREFIX jz_mlkem
#define MLK_CONFIG_CUSTOM_RANDOMBYTES
#if !defined(__ASSEMBLER__)
#include <stddef.h>
#include <stdint.h>
int jamzero_crypto_random(uint8_t* out, size_t size);
static inline int mlk_randombytes(uint8_t* out, size_t size) { return jamzero_crypto_random(out, size); }
#endif
#include "mlkem_native_config.h"
#endif
