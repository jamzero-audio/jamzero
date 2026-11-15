#pragma once

#include <cstdint>
#include <string>

namespace audionode::uisim {

// Asks the OS audio driver for a hardware I/O buffer of `frames` for the named device (empty = the default device).
// SDL2 leaves the macOS hardware buffer at its default (512 frames, 10.7 ms at 48 kHz) whatever it is asked, which would
// be most of the round-trip latency. Returns the buffer the driver ended up with (0 when it cannot be set or read).
uint32_t requestDeviceBufferFrames(const std::string& deviceName, bool input, uint32_t frames);

}  // namespace audionode::uisim
