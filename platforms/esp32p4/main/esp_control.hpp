#pragma once

#include "jamzero/control/tcp_server.hpp"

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
// The TCP server's loop counters (zeros before it started)
control::ControlServer::LoopStats tcpControlStats();

}  // namespace jamzero::esp
