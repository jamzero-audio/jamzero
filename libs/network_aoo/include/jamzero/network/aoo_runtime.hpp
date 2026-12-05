#pragma once

#include <cstddef>

namespace jamzero::network {

// AoO's allocator: malloc (oldSize 0), free (newSize 0) or realloc (both set); used only when AoO is built with
// AOO_CUSTOM_ALLOCATOR
using AooAllocator = void* (*)(void* ptr, size_t oldSize, size_t newSize);

// Initializes the process-wide AoO library once; the first call decides the real-time memory pool size and the allocator
void initAooRuntime(size_t memoryPoolBytes = 0, AooAllocator allocator = nullptr);

// AoO library version string, e.g. "2.0-pre4"
const char* aooVersionString();

}  // namespace jamzero::network
