#pragma once

#include <cstdint>

namespace jamzero::bench {

// Network cost of an encrypted device room of 2 to 4 members, all in one process on the simulated network: per member and per
// block, the time in the network pump, the send and the received datagrams, and inside them AoO's parts, the seals and opens.
// Printed with printf; the same code runs on the host and on the ESP32-P4 (probes/room_bench). Returns false on a setup error.
// bitDepth: the PCM on the wire (16, 24 or 32 float)
bool runRoomBench(int members, double seconds, int bitDepth = 24);

}  // namespace jamzero::bench
