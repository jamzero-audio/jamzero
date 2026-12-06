#include "jamzero/node/settings_store.hpp"

namespace jamzero::node {

namespace {

// Ids come from validated package files, so a line break or '=' can only mean a damaged file
bool plainText(const std::string& s) { return s.find_first_of("\r\n") == std::string::npos && s.size() <= 64; }

}  // namespace

std::string encodeSettings(const SavedSettings& s) {
    std::string out;
    if (s.hasMode) out += std::string("mode=") + domain::deviceModeName(s.mode) + "\n";
    if (!s.presetId.empty() && plainText(s.presetId)) out += "preset=" + s.presetId + "\n";
    if (s.hasRoom && plainText(s.room)) out += "room=" + s.room + "\n";
    if (!s.playerName.empty() && plainText(s.playerName)) out += "player=" + s.playerName + "\n";
    if (s.screenTurned) out += "screen=turned\n";
    if (s.deviceSecret.size() == 64) out += "device_secret=" + s.deviceSecret + "\n";
    // One line per room of the device, most recent first: its code, a space, its local name
    for (const SavedRoom& r : s.rooms) {
        if (plainText(r.code) && plainText(r.name) && r.code.find(' ') == std::string::npos) out += "known_room=" + r.code + " " + r.name + "\n";
    }
    return out;
}

bool decodeSettings(std::string_view text, SavedSettings& out) {
    SavedSettings s;
    bool any = false;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string key(line.substr(0, eq));
        const std::string value(line.substr(eq + 1));
        if (value.size() > 64) continue;
        if (key == "mode") {
            if (domain::parseDeviceMode(value.c_str(), s.mode)) s.hasMode = any = true;
        } else if (key == "preset") {
            if (!value.empty()) {
                s.presetId = value;
                any = true;
            }
        } else if (key == "room") {
            s.room = value;
            s.hasRoom = any = true;
        } else if (key == "player") {
            s.playerName = value;
            any = true;
        } else if (key == "screen") {
            s.screenTurned = value == "turned";
            any = true;
        } else if (key == "device_secret") {
            if (value.size() == 64 && value.find_first_not_of("0123456789abcdef") == std::string::npos) {
                s.deviceSecret = value;
                any = true;
            }
        } else if (key == "known_room") {
            const size_t space = value.find(' ');
            if (space == 0 || space == std::string::npos) continue;
            s.rooms.push_back({value.substr(0, space), value.substr(space + 1)});
            any = true;
        }
    }
    if (any) out = std::move(s);
    return any;
}

}  // namespace jamzero::node
