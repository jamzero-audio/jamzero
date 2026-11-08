#pragma once

#include <cstddef>
#include <memory>

#include "audionode/spsc_queue.hpp"

namespace audionode {

// Leak-free, lock-free ownership handoff of heap objects from a control thread to the audio thread.
// The audio thread never allocates or frees: replaced objects travel back to the control thread.
template <typename T>
class Handoff {
public:
    explicit Handoff(size_t pendingCapacity = 4)
        : pending_(pendingCapacity), retired_(2 * pending_.capacity() + 2) {}

    ~Handoff() {
        T* p = nullptr;
        while (pending_.tryPop(p)) delete p;
        while (retired_.tryPop(p)) delete p;
    }

    Handoff(const Handoff&) = delete;
    Handoff& operator=(const Handoff&) = delete;

    // Control thread: queues an object for the audio thread; false when the queue is full
    bool publish(std::unique_ptr<T> object) {
        reclaim();
        T* raw = object.get();
        if (!pending_.tryPush(raw)) return false;
        object.release();
        return true;
    }

    // Control thread: frees objects the audio thread has finished with
    void reclaim() {
        T* p = nullptr;
        while (retired_.tryPop(p)) delete p;
    }

    // Audio thread: newest published object, or nullptr; superseded objects are retired immediately.
    // Nothing is taken while the return path is nearly full so retirement can never fail.
    T* takeNewest() noexcept {
        if (retired_.capacity() - retired_.size() <= pending_.capacity() + 1) return nullptr;
        T* newest = nullptr;
        T* p = nullptr;
        while (pending_.tryPop(p)) {
            if (newest != nullptr) retire(newest);
            newest = p;
        }
        return newest;
    }

    // Audio thread: hands an object back for deletion on the control thread
    void retire(T* object) noexcept {
        if (object != nullptr) retired_.tryPush(object);
    }

private:
    SpscQueue<T*> pending_;
    SpscQueue<T*> retired_;
};

}  // namespace audionode
