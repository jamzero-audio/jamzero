# Cryptographic primitives of the room encryption: PSA Crypto on ESP-IDF (hardware SHA, TRNG), BearSSL elsewhere (SHA-256,
# HMAC, HKDF); Monocypher (Poly1305, X25519, Elligator 2), ChaCha12 written here and mlkem-native (ML-KEM-768) on both. Versions in third_party/VERSIONS.txt.
set(JZ_TP ${JAMZERO_ROOT}/third_party)
if(ESP_PLATFORM)
    set(JAMZERO_CRYPTO_BACKEND src/backend_psa.cpp)
else()
    set(JAMZERO_CRYPTO_BACKEND src/backend_bearssl.cpp)
endif()

# The vendored C code: built with its own warnings off (it is not ours to fix)
add_library(jamzero_crypto_vendor STATIC
    ${JZ_TP}/monocypher/monocypher.c
    src/mlkem.c
)
target_include_directories(jamzero_crypto_vendor
    PUBLIC ${JZ_TP}/monocypher ${JZ_TP}/mlkem-native/mlkem
    PRIVATE src)
target_compile_definitions(jamzero_crypto_vendor PUBLIC MLK_CONFIG_FILE="mlkem_config.h")
target_include_directories(jamzero_crypto_vendor PUBLIC src)
if(NOT ESP_PLATFORM)
    target_sources(jamzero_crypto_vendor PRIVATE
        ${JZ_TP}/bearssl/src/codec/ccopy.c ${JZ_TP}/bearssl/src/codec/dec32be.c ${JZ_TP}/bearssl/src/codec/enc32be.c
        ${JZ_TP}/bearssl/src/codec/dec64be.c ${JZ_TP}/bearssl/src/codec/enc64be.c ${JZ_TP}/bearssl/src/codec/dec32le.c
        ${JZ_TP}/bearssl/src/codec/enc32le.c ${JZ_TP}/bearssl/src/codec/dec64le.c ${JZ_TP}/bearssl/src/codec/enc64le.c
        ${JZ_TP}/bearssl/src/hash/sha2small.c ${JZ_TP}/bearssl/src/mac/hmac.c ${JZ_TP}/bearssl/src/kdf/hkdf.c)
    target_include_directories(jamzero_crypto_vendor PUBLIC ${JZ_TP}/bearssl/inc PRIVATE ${JZ_TP}/bearssl/src)
endif()
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(jamzero_crypto_vendor PRIVATE -w -O2)
endif()
set_target_properties(jamzero_crypto_vendor PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(jamzero_crypto STATIC src/common.cpp src/chacha_poly.cpp ${JAMZERO_CRYPTO_BACKEND})
add_library(jamzero::crypto ALIAS jamzero_crypto)
target_include_directories(jamzero_crypto PUBLIC include)
target_link_libraries(jamzero_crypto PRIVATE jamzero_crypto_vendor)
if(WIN32)
    target_link_libraries(jamzero_crypto PRIVATE bcrypt)
endif()
jamzero_target_defaults(jamzero_crypto)
