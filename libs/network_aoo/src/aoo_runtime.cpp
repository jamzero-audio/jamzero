#include "jamzero/network/aoo_runtime.hpp"

#include <mutex>

#include "aoo.h"

namespace jamzero::network {

void initAooRuntime(size_t memoryPoolBytes, AooAllocator allocator) {
    static std::once_flag once;
    std::call_once(once, [memoryPoolBytes, allocator] {
        AooSettings settings;  // memPoolSize == 0 selects AoO's default pool
        if (memoryPoolBytes > 0) settings.memPoolSize = memoryPoolBytes;
        if (allocator) settings.allocFunc = allocator;  // AooSize is size_t, AOO_CALL is empty outside Windows
        aoo_initialize(&settings);
    });
}

const char* aooVersionString() { return aoo_getVersionString(); }

}  // namespace jamzero::network
