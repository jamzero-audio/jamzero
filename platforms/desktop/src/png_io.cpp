#include "jamzero/desktop/png_io.hpp"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

#if defined(JAMZERO_HAVE_ZLIB)
#include <zlib.h>
#endif

namespace jamzero::desktop {

#if !defined(JAMZERO_HAVE_ZLIB)

// A build without zlib (Windows, unless it is found) has no screenshots
bool writePng(const std::string&, const uint32_t*, uint32_t, uint32_t) { return false; }
bool readPng(const std::string&, std::vector<uint32_t>&, uint32_t&, uint32_t&) { return false; }

#else

namespace {

constexpr uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};

void put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(v >> shift));
}

uint32_t get32(const uint8_t* p) { return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3]; }

void putChunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
    put32(out, static_cast<uint32_t>(data.size()));
    std::vector<uint8_t> body(type, type + 4);
    body.insert(body.end(), data.begin(), data.end());
    out.insert(out.end(), body.begin(), body.end());
    put32(out, static_cast<uint32_t>(crc32(0, body.data(), static_cast<uInt>(body.size()))));
}

int paeth(int a, int b, int c) {
    const int p = a + b - c;
    const int pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

}  // namespace

bool writePng(const std::string& path, const uint32_t* pixels, uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) return false;
    std::vector<uint8_t> raw;
    raw.reserve((static_cast<size_t>(width) * 3 + 1) * height);
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(0);  // filter: none
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t p = pixels[static_cast<size_t>(y) * width + x];
            raw.push_back(static_cast<uint8_t>(p >> 16));
            raw.push_back(static_cast<uint8_t>(p >> 8));
            raw.push_back(static_cast<uint8_t>(p));
        }
    }
    uLongf packedSize = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> packed(packedSize);
    if (compress2(packed.data(), &packedSize, raw.data(), static_cast<uLong>(raw.size()), 9) != Z_OK) return false;
    packed.resize(packedSize);

    std::vector<uint8_t> file(kSignature, kSignature + 8);
    std::vector<uint8_t> header;
    put32(header, width);
    put32(header, height);
    header.insert(header.end(), {8, 2, 0, 0, 0});  // 8-bit RGB, deflate, no filter method, no interlace
    putChunk(file, "IHDR", header);
    putChunk(file, "IDAT", packed);
    putChunk(file, "IEND", {});

    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    return static_cast<bool>(out);
}

bool readPng(const std::string& path, std::vector<uint32_t>& pixels, uint32_t& width, uint32_t& height) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (file.size() < 8 || std::memcmp(file.data(), kSignature, 8) != 0) return false;

    std::vector<uint8_t> packed;
    uint32_t channels = 0;
    size_t pos = 8;
    bool haveHeader = false;
    while (pos + 12 <= file.size()) {
        const uint32_t length = get32(&file[pos]);
        const char* type = reinterpret_cast<const char*>(&file[pos + 4]);
        if (pos + 12 + length > file.size()) return false;
        const uint8_t* data = &file[pos + 8];
        if (std::memcmp(type, "IHDR", 4) == 0 && length >= 13) {
            width = get32(data);
            height = get32(data + 4);
            const bool depth8 = data[8] == 8;
            channels = data[9] == 2 ? 3 : data[9] == 6 ? 4 : 0;
            if (!depth8 || channels == 0 || data[12] != 0) return false;
            haveHeader = true;
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            packed.insert(packed.end(), data, data + length);
        }
        pos += 12 + length;
    }
    if (!haveHeader || width == 0 || height == 0 || width > 16384 || height > 16384) return false;

    const size_t stride = static_cast<size_t>(width) * channels;
    std::vector<uint8_t> raw((stride + 1) * height);
    uLongf rawSize = static_cast<uLongf>(raw.size());
    if (uncompress(raw.data(), &rawSize, packed.data(), static_cast<uLong>(packed.size())) != Z_OK || rawSize != raw.size()) return false;

    // Undo the scanline filters in place
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = &raw[y * (stride + 1)];
        const uint8_t filter = row[0];
        uint8_t* cur = row + 1;
        const uint8_t* prev = y > 0 ? &raw[(y - 1) * (stride + 1) + 1] : nullptr;
        for (size_t i = 0; i < stride; ++i) {
            const int a = i >= channels ? cur[i - channels] : 0;
            const int b = prev ? prev[i] : 0;
            const int c = prev && i >= channels ? prev[i - channels] : 0;
            int add = 0;
            switch (filter) {
                case 0: break;
                case 1: add = a; break;
                case 2: add = b; break;
                case 3: add = (a + b) / 2; break;
                case 4: add = paeth(a, b, c); break;
                default: return false;
            }
            cur[i] = static_cast<uint8_t>(cur[i] + add);
        }
    }
    pixels.resize(static_cast<size_t>(width) * height);
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* cur = &raw[y * (stride + 1) + 1];
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t* p = cur + static_cast<size_t>(x) * channels;
            pixels[static_cast<size_t>(y) * width + x] = 0xFF000000u | (uint32_t{p[0]} << 16) | (uint32_t{p[1]} << 8) | p[2];
        }
    }
    return true;
}

#endif

}  // namespace jamzero::desktop
