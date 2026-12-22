#pragma once

#include <memory>
#include <string>

#include "jamzero/config/file_source.hpp"

namespace jamzero::desktop {

// The package a computer uses when none is named, in the system's application data folder: ~/Library/Application Support/JamZero
// (macOS), %APPDATA%\JamZero (Windows), ~/.local/share/jamzero (Linux). The standalone node and the plugin share it, so a preset
// saved in one is found by the other.
std::string defaultUserPackageDir();

// Makes `dir` a usable package when it is not one yet: config.json in guitar mode with one plain preset, and the presets, models,
// impulses and tracks folders. An existing config.json is left alone. False with a reason when the folder cannot be written.
bool ensureUserPackage(const std::string& dir, std::string* error = nullptr);

// The factory amps (the models of packages/pedal, without its presets), compiled into the program
std::shared_ptr<config::IFileSource> factoryPackage();

}  // namespace jamzero::desktop
