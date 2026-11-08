#pragma once

#include <cstddef>

namespace audionode::network {

// Initializes the process-wide AoO library once; the first call decides the real-time memory pool size
void initAooRuntime(size_t memoryPoolBytes = 0);

// AoO library version string, e.g. "2.0-pre4"
const char* aooVersionString();

}  // namespace audionode::network
