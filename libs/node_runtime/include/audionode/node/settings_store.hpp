#pragma once

#include <string>
#include <string_view>

#include "audionode/domain/command.hpp"

namespace audionode::node {

// What the node restores at boot on top of the package: the last mode, preset and room chosen on the device
struct SavedSettings {
    bool hasMode = false;
    domain::DeviceMode mode = domain::DeviceMode::Guitar;
    std::string presetId;  // empty = none saved
    bool hasRoom = false;  // an empty room id means "left the room"
    std::string room;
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

}  // namespace audionode::node
