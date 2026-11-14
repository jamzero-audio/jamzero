#include "audionode/node/settings_store.hpp"

namespace audionode::node {

namespace {

// Ids come from validated package files, so a line break or '=' can only mean a damaged file
bool plainText(const std::string& s) { return s.find_first_of("\r\n") == std::string::npos && s.size() <= 64; }

}  // namespace

std::string encodeSettings(const SavedSettings& s) {
    std::string out;
    if (s.hasMode) out += std::string("mode=") + domain::deviceModeName(s.mode) + "\n";
    if (!s.presetId.empty() && plainText(s.presetId)) out += "preset=" + s.presetId + "\n";
    if (s.hasRoom && plainText(s.room)) out += "room=" + s.room + "\n";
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
        }
    }
    if (any) out = std::move(s);
    return any;
}

}  // namespace audionode::node
