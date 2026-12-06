#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace jamzero::domain {

// A room created on a device is known by a code of 12 hexadecimal digits that the other musicians type to join it (48 bits:
// a pad of 16 large keys on the touch screen). It is the room's only credential: its first 4 digits are public (the tag the
// members find each other by), the other 32 are the secret of the room's encryption (network/room_security.hpp), which an
// attacker can only guess online, a few guesses a minute. Canonical form: 12 upper-case digits.
constexpr size_t kRoomCodeLength = 12;
constexpr std::string_view kRoomCodeAlphabet = "0123456789ABCDEF";
constexpr size_t kMaxPlayerNameLength = 24;
constexpr size_t kMaxRoomNameLength = 32;

// A new code from a source of random 32-bit numbers (called once per character)
template <typename Random>
std::string generateRoomCode(Random&& random) {
    std::string code;
    for (size_t i = 0; i < kRoomCodeLength; ++i) code += kRoomCodeAlphabet[random() % kRoomCodeAlphabet.size()];
    return code;
}

// Reads a typed code: spaces and dashes are ignored, lower case is accepted; false unless 12 characters of the alphabet remain
bool normalizeRoomCode(std::string_view in, std::string& out);
// "7E1F2A9C11B0" -> "7E1F-2A9C-11B0", as the screen shows it
std::string formatRoomCode(std::string_view code);
// The room id a code has in the device state, the settings and the control protocol: the code in lower case ("7e1f2a9c11b0");
// never sent over the network (the room's tag is: network::roomTagForCode)
std::string roomIdForCode(std::string_view code);
// Trims a player name and checks it: printable ASCII, 1 to kMaxPlayerNameLength characters
bool normalizePlayerName(std::string_view in, std::string& out);
// Trims the local name of a room: printable ASCII, at most kMaxRoomNameLength characters; empty is allowed (the code is shown)
bool normalizeRoomName(std::string_view in, std::string& out);

}  // namespace jamzero::domain
