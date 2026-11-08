#include "audionode/testkit/wav.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace audionode::testkit {

namespace {

constexpr uint16_t kFormatPcm = 1;
constexpr uint16_t kFormatFloat = 3;
constexpr uint16_t kFormatExtensible = 0xFFFE;

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void wr16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFF));
    v.push_back(static_cast<uint8_t>(x >> 8));
}
void wr32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>((x >> (8 * i)) & 0xFF));
}

bool fail(std::string* error, const std::string& msg) {
    if (error) *error = msg;
    return false;
}

}  // namespace

bool parseWav(const std::vector<uint8_t>& bytes, WavData& out, std::string* error, const WavLimits& limits) {
    if (bytes.size() > limits.maxFileBytes) return fail(error, "wav: file too large");
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        return fail(error, "wav: not a RIFF/WAVE file");
    }

    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t sampleRate = 0;
    bool haveFmt = false;
    const uint8_t* data = nullptr;
    size_t dataSize = 0;

    size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
        const uint8_t* chunk = bytes.data() + pos;
        const size_t size = rd32(chunk + 4);
        const size_t body = pos + 8;
        if (size > bytes.size() - body) {
            // Tolerate a truncated final data chunk, reject everything else
            if (std::memcmp(chunk, "data", 4) == 0) {
                data = bytes.data() + body;
                dataSize = bytes.size() - body;
                break;
            }
            return fail(error, "wav: chunk exceeds file size");
        }
        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            if (size < 16) return fail(error, "wav: fmt chunk too small");
            format = rd16(chunk + 8);
            channels = rd16(chunk + 10);
            sampleRate = rd32(chunk + 12);
            bits = rd16(chunk + 22);
            if (format == kFormatExtensible && size >= 26) format = rd16(chunk + 8 + 24);
            haveFmt = true;
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            data = bytes.data() + body;
            dataSize = size;
        }
        pos = body + size + (size & 1);
    }

    if (!haveFmt) return fail(error, "wav: missing fmt chunk");
    if (!data) return fail(error, "wav: missing data chunk");
    if (channels == 0 || channels > limits.maxChannels) return fail(error, "wav: unsupported channel count");
    if (sampleRate == 0 || sampleRate > 768000) return fail(error, "wav: invalid sample rate");

    const bool isFloat = format == kFormatFloat;
    if (!(format == kFormatPcm || isFloat)) return fail(error, "wav: unsupported format tag");
    if (isFloat ? bits != 32 : !(bits == 8 || bits == 16 || bits == 24 || bits == 32)) {
        return fail(error, "wav: unsupported bit depth");
    }

    const size_t bytesPerSample = bits / 8;
    const size_t frames = dataSize / (bytesPerSample * channels);
    out.sampleRate = sampleRate;
    out.channels.assign(channels, std::vector<float>(frames));
    for (size_t f = 0; f < frames; ++f) {
        for (uint16_t c = 0; c < channels; ++c) {
            const uint8_t* p = data + (f * channels + c) * bytesPerSample;
            float v = 0.0f;
            if (isFloat) {
                uint32_t u = rd32(p);
                std::memcpy(&v, &u, 4);
            } else if (bits == 8) {
                v = (static_cast<int>(p[0]) - 128) / 128.0f;
            } else if (bits == 16) {
                v = static_cast<int16_t>(rd16(p)) / 32768.0f;
            } else if (bits == 24) {
                int32_t s = (p[0] << 8) | (p[1] << 16) | (static_cast<int32_t>(p[2]) << 24);
                v = static_cast<float>(s >> 8) / 8388608.0f;
            } else {
                v = static_cast<float>(static_cast<int32_t>(rd32(p)) / 2147483648.0);
            }
            out.channels[c][f] = v;
        }
    }
    return true;
}

bool readWav(const std::string& path, WavData& out, std::string* error, const WavLimits& limits) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return fail(error, "wav: cannot open " + path);
    const std::streamsize size = file.tellg();
    if (size < 0 || static_cast<uint64_t>(size) > limits.maxFileBytes) return fail(error, "wav: file too large");
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size)) return fail(error, "wav: read error");
    return parseWav(bytes, out, error, limits);
}

std::vector<uint8_t> serializeWav(const WavData& data, WavFormat format) {
    const uint16_t channels = static_cast<uint16_t>(data.channelCount());
    const size_t frames = data.frames();
    const uint16_t bits = format == WavFormat::Pcm16 ? 16 : (format == WavFormat::Pcm24 ? 24 : 32);
    const uint16_t tag = format == WavFormat::Float32 ? kFormatFloat : kFormatPcm;
    const uint32_t bytesPerFrame = static_cast<uint32_t>(channels) * (bits / 8);
    const uint32_t dataBytes = static_cast<uint32_t>(frames * bytesPerFrame);

    std::vector<uint8_t> v;
    v.reserve(44 + dataBytes);
    v.insert(v.end(), {'R', 'I', 'F', 'F'});
    wr32(v, 36 + dataBytes);
    v.insert(v.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    wr32(v, 16);
    wr16(v, tag);
    wr16(v, channels);
    wr32(v, data.sampleRate);
    wr32(v, data.sampleRate * bytesPerFrame);
    wr16(v, static_cast<uint16_t>(bytesPerFrame));
    wr16(v, bits);
    v.insert(v.end(), {'d', 'a', 't', 'a'});
    wr32(v, dataBytes);

    for (size_t f = 0; f < frames; ++f) {
        for (uint16_t c = 0; c < channels; ++c) {
            const float x = std::min(std::max(data.channels[c][f], -1.0f), 1.0f);
            if (format == WavFormat::Float32) {
                uint32_t u;
                std::memcpy(&u, &x, 4);
                wr32(v, u);
            } else if (format == WavFormat::Pcm16) {
                wr16(v, static_cast<uint16_t>(static_cast<int16_t>(std::lrintf(x * 32767.0f))));
            } else {
                const int32_t s = static_cast<int32_t>(std::lrintf(x * 8388607.0f));
                v.push_back(static_cast<uint8_t>(s & 0xFF));
                v.push_back(static_cast<uint8_t>((s >> 8) & 0xFF));
                v.push_back(static_cast<uint8_t>((s >> 16) & 0xFF));
            }
        }
    }
    return v;
}

bool writeWav(const std::string& path, const WavData& data, WavFormat format, std::string* error) {
    if (data.channels.empty()) return fail(error, "wav: no channels to write");
    for (const auto& ch : data.channels) {
        if (ch.size() != data.channels[0].size()) return fail(error, "wav: channel length mismatch");
    }
    const std::vector<uint8_t> bytes = serializeWav(data, format);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return fail(error, "wav: cannot create " + path);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(file);
}

}  // namespace audionode::testkit
