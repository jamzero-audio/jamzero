#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace jamzero::update {

// The files of a release the pedal needs, by their names there
constexpr const char* kFirmwareName = "jamzero-pedal-firmware.bin";
constexpr const char* kPackageName = "jamzero-pedal-package.bin";  // the presets and amps that come with the firmware
constexpr size_t kMaxReleaseBytes = 256 * 1024;                    // GitHub's answer, the release notes included

using Hash = std::array<uint8_t, 32>;  // SHA-256

struct File {
    std::string url;
    uint32_t size = 0;
    Hash hash{};
};

struct Release {
    std::string version;
    File firmware;
    File package;
};

// Is `candidate` a later version than `current`? Both "major.minor.patch", numbers only; false when either is not
bool isNewer(const std::string& candidate, const std::string& current);

// Reads GitHub's description of a release (GET /repos/<owner>/<name>/releases/latest): the version from its tag (v0.2.0), and the
// address, size and SHA-256 GitHub gives for each file. Nothing is signed: what the repository publishes is trusted, over HTTPS.
// False with a reason
bool readRelease(const std::string& json, Release& out, std::string* error);

// The same description, for a computer's app: the version and one file of the release, by its name (JamZero-macos.zip). False
// with a reason
bool readReleaseFile(const std::string& json, const std::string& name, std::string& version, File& out, std::string* error);

}  // namespace jamzero::update
