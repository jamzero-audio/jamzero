#pragma once

#include <cstdint>

namespace audionode::metrics {

// X(name, phase) with phase: B = begin, E = end, I = instant
#define AUDIONODE_TRACE_EVENTS(X)          \
    X(AUDIO_DMA_READY, 'I')                \
    X(AUDIO_PROCESS_BEGIN, 'B')            \
    X(AUDIO_PROCESS_END, 'E')              \
    X(LSTM_PROCESS_BEGIN, 'B')             \
    X(LSTM_PROCESS_END, 'E')               \
    X(IR_PROCESS_BEGIN, 'B')               \
    X(IR_PROCESS_END, 'E')                 \
    X(AOO_PACKET_ENQUEUE, 'I')             \
    X(AOO_PACKET_SEND, 'I')                \
    X(AOO_PACKET_RECEIVE, 'I')             \
    X(AOO_PACKET_DEQUEUE, 'I')             \
    X(DAC_BUFFER_COMMIT, 'I')              \
    X(AUDIO_UNDERRUN, 'I')                 \
    X(PRESET_CHANGE, 'I')                  \
    X(ROOM_CHANGE, 'I')                    \
    X(UI_UPDATE, 'I')

// Logical events shared by the simulator and the firmware
enum class EventType : uint16_t {
#define X(name, phase) name,
    AUDIONODE_TRACE_EVENTS(X)
#undef X
    Count
};

enum class EventPhase : char { Begin = 'B', End = 'E', Instant = 'i' };

// Stable text name of an event
const char* eventName(EventType type) noexcept;

// Chrome/Perfetto phase of an event
EventPhase eventPhase(EventType type) noexcept;

}  // namespace audionode::metrics
