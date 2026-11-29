#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace jamzero::domain {

// A room created on a device is known by a code of 8 characters that the other musicians type to join it. The alphabet leaves
// out the characters that read alike (0/O, 1/I/L): 31 symbols, about 40 bits. Canonical form: 8 upper-case characters.
constexpr size_t kRoomCodeLength = 8;
constexpr std::string_view kRoomCodeAlphabet = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";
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
// "K7QM2XPA" -> "K7QM-2XPA", as the screen shows it
std::string formatRoomCode(std::string_view code);
// The room id a code has on the network and in the device state: the code in lower case ("k7qm2xpa")
std::string roomIdForCode(std::string_view code);
// Trims a player name and checks it: printable ASCII, 1 to kMaxPlayerNameLength characters
bool normalizePlayerName(std::string_view in, std::string& out);
// Trims the local name of a room: printable ASCII, at most kMaxRoomNameLength characters; empty is allowed (the code is shown)
bool normalizeRoomName(std::string_view in, std::string& out);

}  // namespace jamzero::domain
