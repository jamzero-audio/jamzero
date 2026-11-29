#pragma once

#include "jamzero/control/json.hpp"
#include <string>
#include <vector>

#include "jamzero/control/control.hpp"

namespace jamzero::control {

// JSON forms of the control protocol (see "Control protocol" in AGENTS.md). Encoders serve the server; decoders serve a client
// (a remote UI), take what any peer sent and never throw.

// --- Server side ---
Json describeJson(const Description& d);
Json stateJson(const domain::DeviceState& s);  // everything: core, library, tuner, player
Json coreJson(const domain::DeviceState& s);   // without the library lists, the tuner and the player
Json libraryJson(const domain::DeviceState& s);
Json tunerJson(const domain::TunerState& t);
Json playerJson(const domain::DeviceState& s);
Json healthJson(const Health& h);

// --- Client side ---
// Applies the parts `j` holds (core fields, "library", "tuner", "player") to `state`; false when `j` is not a state
bool decodeState(const Json& j, domain::DeviceState& state);
// Applies a "player" notification (the track is named by id, so the track list must be known)
void decodePlayer(const Json& j, domain::DeviceState& state);
void decodeTuner(const Json& j, domain::TunerState& tuner);
bool decodeHealth(const Json& j, Health& health);
bool decodeDescription(const Json& j, Description& d);
// The effect types of a description as the device state lists them
std::vector<domain::EffectTypeInfo> effectTypes(const Description& d);

// A command of the UI (rows and indices of `state`) as a request (identifiers); false when an index names nothing in `state`
bool encodeCommand(const domain::DeviceState& state, const domain::Command& command, std::string& method, Json& params);
// The command status a response carries: its result, or its error's name
domain::CommandStatus decodeStatus(const Json& response);

}  // namespace jamzero::control
