#include "jamzero/domain/room_code.hpp"

namespace jamzero::domain {

namespace {

// Trims spaces and checks printable ASCII and the length
bool trimmedPrintable(std::string_view in, size_t maxLength, std::string& out) {
    size_t begin = 0, end = in.size();
    while (begin < end && in[begin] == ' ') ++begin;
    while (end > begin && in[end - 1] == ' ') --end;
    const std::string_view t = in.substr(begin, end - begin);
    if (t.size() > maxLength) return false;
    for (const char c : t) {
        if (c < 0x20 || c > 0x7e) return false;
    }
    out = std::string(t);
    return true;
}

}  // namespace

bool normalizeRoomCode(std::string_view in, std::string& out) {
    std::string code;
    for (char c : in) {
        if (c == ' ' || c == '-') continue;
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (kRoomCodeAlphabet.find(c) == std::string_view::npos || code.size() == kRoomCodeLength) return false;
        code += c;
    }
    if (code.size() != kRoomCodeLength) return false;
    out = std::move(code);
    return true;
}

std::string formatRoomCode(std::string_view code) {
    if (code.size() != kRoomCodeLength) return std::string(code);
    return std::string(code.substr(0, 4)) + "-" + std::string(code.substr(4, 4)) + "-" + std::string(code.substr(8));
}

std::string roomIdForCode(std::string_view code) {
    std::string id(code);
    for (char& c : id) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return id;
}

bool normalizePlayerName(std::string_view in, std::string& out) {
    std::string name;
    if (!trimmedPrintable(in, kMaxPlayerNameLength, name) || name.empty()) return false;
    out = std::move(name);
    return true;
}

bool normalizeRoomName(std::string_view in, std::string& out) { return trimmedPrintable(in, kMaxRoomNameLength, out); }

}  // namespace jamzero::domain
