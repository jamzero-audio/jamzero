#pragma once

#include <string>

namespace audionode::desktop {

// The package a computer uses when none is named: ~/Documents/Audio Node (Documents\Audio Node on Windows). The standalone node
// and the plugin share it, so a preset saved in one is found by the other.
std::string defaultUserPackageDir();

// Makes `dir` a usable package when it is not one yet: config.json in guitar mode with one plain preset, and the presets, models,
// impulses and tracks folders. An existing config.json is left alone. False with a reason when the folder cannot be written.
bool ensureUserPackage(const std::string& dir, std::string* error = nullptr);

}  // namespace audionode::desktop
