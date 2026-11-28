// On the ESP32-P4 toolchain int32_t is `long`, so oscpack's stream operators make `msg << someInt` ambiguous (int converts to
// int32, int64, float, ... equally well); this exact match for int forwards to the 32-bit OSC integer. AoO's C++ sources only.
#pragma once

#include "osc/OscOutboundPacketStream.h"

// client.cpp stores an int-returning send function as AooSendFunc (AooInt32 = long here) and is built with -fpermissive for
// that conversion: correct only while int and long have the same size and are returned the same way (ILP32)
static_assert(sizeof(int) == sizeof(long), "AoO's client send function needs int and long to match");

namespace osc {
inline OutboundPacketStream& operator<<(OutboundPacketStream& s, int v) { return s << static_cast<int32>(v); }
}  // namespace osc
