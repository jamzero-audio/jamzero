#include "jamzero/testkit/alloc_guard.hpp"

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {

std::atomic<uint64_t> g_allocations{0};
std::atomic<int> g_activeGuards{0};

void* countedAlloc(std::size_t size, std::size_t alignment) {
    if (g_activeGuards.load(std::memory_order_relaxed) > 0) g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (size == 0) size = 1;
    void* p = nullptr;
    if (alignment <= alignof(std::max_align_t)) {
        p = std::malloc(size);
    } else {
#if defined(_WIN32)
        p = _aligned_malloc(size, alignment);
#else
        if (posix_memalign(&p, alignment, size) != 0) p = nullptr;
#endif
    }
    if (!p) throw std::bad_alloc();
    return p;
}

// Windows frees an aligned block with its own call; new only makes one above the default alignment
void freeAligned(void* p, [[maybe_unused]] std::size_t alignment) {
#if defined(_WIN32)
    if (alignment > alignof(std::max_align_t)) return _aligned_free(p);
#endif
    std::free(p);
}

}  // namespace

namespace jamzero::testkit {

AllocGuard::AllocGuard() {
    g_activeGuards.fetch_add(1);
    start_ = g_allocations.load();
}

AllocGuard::~AllocGuard() { g_activeGuards.fetch_sub(1); }

uint64_t AllocGuard::allocations() const { return g_allocations.load() - start_; }

}  // namespace jamzero::testkit

void* operator new(std::size_t size) { return countedAlloc(size, alignof(std::max_align_t)); }
void* operator new[](std::size_t size) { return countedAlloc(size, alignof(std::max_align_t)); }
void* operator new(std::size_t size, std::align_val_t al) { return countedAlloc(size, static_cast<std::size_t>(al)); }
void* operator new[](std::size_t size, std::align_val_t al) { return countedAlloc(size, static_cast<std::size_t>(al)); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t al) noexcept { freeAligned(p, static_cast<std::size_t>(al)); }
void operator delete[](void* p, std::align_val_t al) noexcept { freeAligned(p, static_cast<std::size_t>(al)); }
void operator delete(void* p, std::size_t, std::align_val_t al) noexcept { freeAligned(p, static_cast<std::size_t>(al)); }
void operator delete[](void* p, std::size_t, std::align_val_t al) noexcept { freeAligned(p, static_cast<std::size_t>(al)); }
