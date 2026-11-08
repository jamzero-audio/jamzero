#include "audionode/config/wav_ir.hpp"

#include <cmath>
#include <cstring>

namespace audionode::config {

namespace {

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

bool fail(std::string* error, const char* msg) {
    if (error) *error = msg;
    return false;
}

}  // namespace

bool decodeImpulseWav(const uint8_t* data, size_t size, uint32_t maxSamples, ImpulseResponse& out, std::string* error) {
    if (size < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) {
        return fail(error, "not a RIFF/WAVE file");
    }

    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t sampleRate = 0;
    bool haveFmt = false;
    const uint8_t* pcm = nullptr;
    size_t pcmSize = 0;

    size_t pos = 12;
    while (pos + 8 <= size) {
        const uint8_t* chunk = data + pos;
        const size_t chunkSize = rd32(chunk + 4);
        const size_t body = pos + 8;
        if (chunkSize > size - body) return fail(error, "chunk exceeds file size");
        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            if (chunkSize < 16) return fail(error, "fmt chunk too small");
            format = rd16(chunk + 8);
            channels = rd16(chunk + 10);
            sampleRate = rd32(chunk + 12);
            bits = rd16(chunk + 22);
            if (format == 0xFFFE && chunkSize >= 26) format = rd16(chunk + 8 + 24);
            haveFmt = true;
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            pcm = data + body;
            pcmSize = chunkSize;
        }
        pos = body + chunkSize + (chunkSize & 1);
    }

    if (!haveFmt) return fail(error, "missing fmt chunk");
    if (pcm == nullptr) return fail(error, "missing data chunk");
    if (channels == 0 || channels > 2) return fail(error, "impulse response must have 1 or 2 channels");
    if (sampleRate < 8000 || sampleRate > 384000) return fail(error, "invalid sample rate");
    const bool isFloat = format == 3;
    if (!(format == 1 || isFloat)) return fail(error, "unsupported format tag");
    if (isFloat ? bits != 32 : !(bits == 8 || bits == 16 || bits == 24 || bits == 32)) {
        return fail(error, "unsupported bit depth");
    }

    const size_t bytesPerSample = bits / 8;
    const size_t frames = pcmSize / (bytesPerSample * channels);
    if (frames == 0) return fail(error, "impulse response is empty");
    if (frames > maxSamples) return fail(error, "impulse response is too long");

    out.sampleRate = sampleRate;
    out.samples.assign(frames, 0.0f);
    double energy = 0.0;
    for (size_t f = 0; f < frames; ++f) {
        const uint8_t* p = pcm + f * channels * bytesPerSample;  // first channel only
        float v = 0.0f;
        if (isFloat) {
            const uint32_t u = rd32(p);
            std::memcpy(&v, &u, 4);
            if (!std::isfinite(v)) return fail(error, "impulse response contains a non-finite sample");
        } else if (bits == 8) {
            v = (static_cast<int>(p[0]) - 128) / 128.0f;
        } else if (bits == 16) {
            v = static_cast<int16_t>(rd16(p)) / 32768.0f;
        } else if (bits == 24) {
            const int32_t s = static_cast<int32_t>((uint32_t{p[0]} << 8) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 24));
            v = static_cast<float>(s >> 8) / 8388608.0f;
        } else {
            v = static_cast<float>(static_cast<int32_t>(rd32(p)) / 2147483648.0);
        }
        out.samples[f] = v;
        energy += static_cast<double>(v) * v;
    }
    if (!(energy > 1e-12)) return fail(error, "impulse response is silent");
    return true;
}

}  // namespace audionode::config
