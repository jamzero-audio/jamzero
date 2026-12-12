#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <new>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// For the libraries that link jamzero_json; nothing on the audio thread uses it
namespace jamzero {

// Where JSON documents (the control protocol's, the model files) allocate their nodes: a document is thousands of small
// blocks, which a platform with scarce internal RAM (the ESP32-P4) moves to external RAM
struct JsonHeap {
    void* (*allocate)(std::size_t bytes) = nullptr;  // nullptr when out of memory
    void (*release)(void* block) = nullptr;
};

namespace detail {
inline JsonHeap& jsonHeapStorage() noexcept {
    static JsonHeap heap{&std::malloc, &std::free};
    return heap;
}
}  // namespace detail

// The heap JSON documents use now
inline const JsonHeap& jsonHeap() noexcept { return detail::jsonHeapStorage(); }

// Sets the heap of every JSON document made after it (call before any control thread starts); nullptr members = malloc
inline void setJsonHeap(const JsonHeap& heap) noexcept {
    detail::jsonHeapStorage() = {heap.allocate ? heap.allocate : &std::malloc, heap.release ? heap.release : &std::free};
}

// A standard allocator over jsonHeap()
template <class T>
struct JsonAllocator {
    using value_type = T;
    JsonAllocator() noexcept = default;
    template <class U>
    JsonAllocator(const JsonAllocator<U>&) noexcept {}
    T* allocate(std::size_t n) {
        if (n > static_cast<std::size_t>(-1) / sizeof(T)) throw std::bad_alloc();
        void* p = jsonHeap().allocate(n * sizeof(T));
        if (!p) throw std::bad_alloc();
        return static_cast<T*>(p);
    }
    void deallocate(T* p, std::size_t) noexcept { jsonHeap().release(p); }
    template <class U>
    bool operator==(const JsonAllocator<U>&) const noexcept { return true; }
    template <class U>
    bool operator!=(const JsonAllocator<U>&) const noexcept { return false; }
};

// nlohmann's JSON type with its objects and arrays on jsonHeap()
using Json = nlohmann::basic_json<std::map, std::vector, std::string, bool, std::int64_t, std::uint64_t, double, JsonAllocator>;

}  // namespace jamzero
