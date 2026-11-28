#pragma once

#include <cstdint>
#include <string>

#include "jamzero/control/session.hpp"

namespace jamzero::esp {

// The control protocol (libs/control) on the board. Both run on the control core, never the audio core.

// On the console UART (the board's USB cable): JSON-RPC lines among the log lines, which a client skips. The cable is a local
// client (as loopback). Installs the UART driver, so printf goes through it from then on.
void startSerialControl(control::Api& api, const control::SessionConfig& config);

// On TCP once the network is up; false with a reason
bool startTcpControl(control::Api& api, const control::SessionConfig& config, uint16_t port, std::string* error);

}  // namespace jamzero::esp
