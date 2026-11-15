#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace audionode::desktop {

// Writes 0xAARRGGBB pixels (alpha ignored) as an 8-bit RGB PNG
bool writePng(const std::string& path, const uint32_t* pixels, uint32_t width, uint32_t height);

// Reads a non-interlaced 8-bit RGB or RGBA PNG into 0xFFRRGGBB pixels
bool readPng(const std::string& path, std::vector<uint32_t>& pixels, uint32_t& width, uint32_t& height);

}  // namespace audionode::desktop
