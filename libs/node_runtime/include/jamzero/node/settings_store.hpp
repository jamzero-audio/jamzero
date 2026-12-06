#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "jamzero/domain/command.hpp"

namespace jamzero::node {

// A room made or joined on the device: its code ("7E1F2A9C") and the local name given to it ("" = none)
struct SavedRoom {
    std::string code;
    std::string name;
    bool operator==(const SavedRoom& o) const { return code == o.code && name == o.name; }
};

// What the node restores at boot on top of the package: the last mode, preset and room chosen on the device, the rooms it
// remembers and the player name
struct SavedSettings {
    bool hasMode = false;
    domain::DeviceMode mode = domain::DeviceMode::Guitar;
    std::string presetId;  // empty = none saved
    bool hasRoom = false;  // an empty room id means "left the room"
    std::string room;
    std::string playerName;        // empty = none saved
    bool screenTurned = false;     // the screen is shown the other way up
    std::vector<SavedRoom> rooms;  // most recent first
    std::string deviceSecret;      // 64 hexadecimal digits, drawn once per device (member ids in rooms); empty = none yet
};

// Writable storage for SavedSettings (the package itself is read-only); called from the control thread only
class ISettingsStore {
public:
    virtual ~ISettingsStore() = default;
    // False when nothing usable is stored
    virtual bool load(SavedSettings& out) = 0;
    virtual bool save(const SavedSettings& settings) = 0;
};

// Text form shared by every store: one "key=value" line per field; unknown or malformed lines are ignored
std::string encodeSettings(const SavedSettings& settings);
bool decodeSettings(std::string_view text, SavedSettings& out);

// Keeps the settings in RAM (tests, and platforms without storage)
class MemorySettingsStore final : public ISettingsStore {
public:
    bool load(SavedSettings& out) override {
        if (!has_) return false;
        out = value_;
        return true;
    }
    bool save(const SavedSettings& settings) override {
        value_ = settings;
        has_ = true;
        ++saves;
        return true;
    }
    int saves = 0;

private:
    SavedSettings value_;
    bool has_ = false;
};

}  // namespace jamzero::node
