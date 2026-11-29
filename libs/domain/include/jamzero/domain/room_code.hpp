#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace jamzero::domain {

// A room created on a device is known by a code of 8 hexadecimal digits that the other musicians type to join it (32 bits:
// a pad of 16 large keys on the touch screen). Canonical form: 8 upper-case digits.
constexpr size_t kRoomCodeLength = 8;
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

// Reads a typed code: spaces and dashes are ignored, lower case is accepted; false unless 8 characters of the alphabet remain
bool normalizeRoomCode(std::string_view in, std::string& out);
// "7E1F2A9C" -> "7E1F-2A9C", as the screen shows it
std::string formatRoomCode(std::string_view code);
// The room id a code has on the network and in the device state: the code in lower case ("7e1f2a9c")
std::string roomIdForCode(std::string_view code);
// Trims a player name and checks it: printable ASCII, 1 to kMaxPlayerNameLength characters
bool normalizePlayerName(std::string_view in, std::string& out);
// Trims the local name of a room: printable ASCII, at most kMaxRoomNameLength characters; empty is allowed (the code is shown)
bool normalizeRoomName(std::string_view in, std::string& out);

}  // namespace jamzero::domain
