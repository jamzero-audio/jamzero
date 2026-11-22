#include "jamzero/metrics/trace_buffer.hpp"

namespace jamzero::metrics {

namespace {

struct EventInfo {
    const char* name;
    EventPhase phase;
};

constexpr EventInfo kEventInfo[] = {
#define X(name, phase) {#name, static_cast<EventPhase>(phase == 'I' ? 'i' : phase)},
    JAMZERO_TRACE_EVENTS(X)
#undef X
};

}  // namespace

const char* eventName(EventType type) noexcept {
    const auto i = static_cast<size_t>(type);
    return i < static_cast<size_t>(EventType::Count) ? kEventInfo[i].name : "UNKNOWN";
}

EventPhase eventPhase(EventType type) noexcept {
    const auto i = static_cast<size_t>(type);
    return i < static_cast<size_t>(EventType::Count) ? kEventInfo[i].phase : EventPhase::Instant;
}

}  // namespace jamzero::metrics
