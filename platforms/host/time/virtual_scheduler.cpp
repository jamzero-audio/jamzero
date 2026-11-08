#include "audionode/host/virtual_scheduler.hpp"

namespace audionode::host {

void VirtualScheduler::schedule(uint64_t atNs, Task task) {
    queue_.push(Entry{atNs < now_ ? now_ : atNs, seq_++, std::move(task)});
}

bool VirtualScheduler::runNext() {
    if (queue_.empty()) return false;
    // Move the task out before running it: it may schedule new events
    Entry e = std::move(const_cast<Entry&>(queue_.top()));
    queue_.pop();
    now_ = e.time;
    e.task();
    return true;
}

void VirtualScheduler::runUntil(uint64_t endNs) {
    while (!queue_.empty() && queue_.top().time <= endNs) runNext();
    if (endNs > now_) now_ = endNs;
}

}  // namespace audionode::host
