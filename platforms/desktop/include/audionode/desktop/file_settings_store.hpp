#pragma once

#include <string>

#include "audionode/node/settings_store.hpp"

namespace audionode::desktop {

// Settings kept in one small text file (the stand-in for the device's non-volatile storage)
class FileSettingsStore final : public node::ISettingsStore {
public:
    explicit FileSettingsStore(std::string path) : path_(std::move(path)) {}

    bool load(node::SavedSettings& out) override;
    // Writes a temporary file and renames it over the old one, so a crash never leaves half a file
    bool save(const node::SavedSettings& settings) override;

private:
    std::string path_;
};

}  // namespace audionode::desktop
