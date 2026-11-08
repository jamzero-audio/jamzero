#pragma once

#include <doctest.h>

#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "audionode/testkit/wav.hpp"

#ifndef AUDIONODE_FIXTURE_DIR
#error "AUDIONODE_FIXTURE_DIR must point at tests/fixtures/guitar"
#endif

namespace audionode::testing {

inline std::string fixturePath(const std::string& name) { return std::string(AUDIONODE_FIXTURE_DIR) + "/" + name; }

// Whole text file; fails the test when it is missing
inline std::string loadFixtureText(const std::string& name) {
    std::ifstream f(fixturePath(name), std::ios::binary);
    REQUIRE_MESSAGE(static_cast<bool>(f), "missing fixture " << name << " (run guitar-fixture-gen)");
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Whole binary file; fails the test when it is missing
inline std::vector<uint8_t> loadFixtureBytes(const std::string& name) {
    std::ifstream f(fixturePath(name), std::ios::binary);
    REQUIRE_MESSAGE(static_cast<bool>(f), "missing fixture " << name << " (run guitar-fixture-gen)");
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// First channel of a mono fixture WAV at the stated rate
inline std::vector<float> loadFixtureWav(const std::string& name, uint32_t expectedRate = 48000) {
    testkit::WavData wav;
    std::string err;
    REQUIRE_MESSAGE(testkit::readWav(fixturePath(name), wav, &err), name << ": " << err);
    REQUIRE(wav.channelCount() == 1);
    REQUIRE(wav.sampleRate == expectedRate);
    return wav.channels[0];
}

}  // namespace audionode::testing
