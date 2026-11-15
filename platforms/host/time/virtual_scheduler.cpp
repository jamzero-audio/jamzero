#include "audionode/host/virtual_scheduler.hpp"

namespace audionode::host {

void VirtualScheduler::schedule(uint64_t atNs, Task task) {
    std::lock_guard<std::mutex> lock(mutex_);
    const uint64_t now = now_.load(std::memory_order_relaxed);
    queue_.push(Entry{atNs < now ? now : atNs, seq_++, std::move(task)});
}

bool VirtualScheduler::runNext() {
    Entry e;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) return false;
        // Move the task out before running it: it may schedule new events
        e = std::move(const_cast<Entry&>(queue_.top()));
        queue_.pop();
    }
    now_.store(e.time, std::memory_order_relaxed);
    e.task();
    return true;
}

void VirtualScheduler::runUntil(uint64_t endNs) {
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (queue_.empty() || queue_.top().time > endNs) break;
        }
        runNext();
    }
    if (endNs > now_.load(std::memory_order_relaxed)) now_.store(endNs, std::memory_order_relaxed);
}

}  // namespace audionode::host
