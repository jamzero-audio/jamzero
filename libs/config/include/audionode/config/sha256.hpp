#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace audionode::config {

// Incremental SHA-256 (FIPS 180-4)
class Sha256 {
public:
    Sha256() { reset(); }

    void reset() noexcept;
    void update(const uint8_t* data, size_t size) noexcept;
    // Finishes the hash; the object must be reset() before reuse
    std::array<uint8_t, 32> finish() noexcept;

private:
    void compress(const uint8_t* block) noexcept;

    uint32_t state_[8];
    uint8_t buffer_[64];
    size_t bufferSize_ = 0;
    uint64_t totalBytes_ = 0;
};

// Lowercase hex digest of a buffer
std::string sha256Hex(const uint8_t* data, size_t size);

}  // namespace audionode::config
