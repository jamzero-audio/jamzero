#include "jamzero/player/wav_stream.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "jamzero/config/paths.hpp"
#include "jamzero/player/mp3_stream.hpp"

namespace jamzero::player {

namespace {

uint16_t u16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t u32(const uint8_t* p) { return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24); }

// Chunks read before the data chunk is found (LIST, bext, ... are skipped)
constexpr int kMaxChunks = 64;

}  // namespace

bool isPlayableFile(const std::string& path) {
    return path.size() > 4 && (config::hasExtension(path, ".mp3") || config::hasExtension(path, ".wav"));
}

std::unique_ptr<IDecoder> openDecoder(config::IFileSource& source, const std::string& path, std::string* error) {
    std::unique_ptr<IDecoder> decoder;
    if (config::hasExtension(path, ".mp3")) decoder = std::make_unique<Mp3Stream>();
    else if (config::hasExtension(path, ".wav")) decoder = std::make_unique<WavStream>();
    if (!decoder) {
        if (error) *error = path + ": not an MP3 or WAV file";
        return nullptr;
    }
    if (!decoder->open(source, path, error)) return nullptr;
    return decoder;
}

bool WavStream::open(config::IFileSource& source, const std::string& path, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = path + ": " + why;
        return false;
    };
    uint64_t size = 0;
    if (!source.fileSize(path, size)) return fail("file not found");
    std::vector<uint8_t> head;
    std::string why;
    if (!source.readRange(path, 0, 12, head, &why)) return fail(why);
    if (head.size() < 12 || std::memcmp(head.data(), "RIFF", 4) != 0 || std::memcmp(head.data() + 8, "WAVE", 4) != 0) {
        return fail("not a WAV file");
    }
    bool haveFormat = false;
    uint16_t tag = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    uint64_t offset = 12;
    for (int chunk = 0; chunk < kMaxChunks && offset + 8 <= size; ++chunk) {
        if (!source.readRange(path, offset, 8, head, &why) || head.size() < 8) return fail("truncated chunk");
        const uint32_t length = u32(head.data() + 4);
        const uint64_t body = offset + 8;
        if (std::memcmp(head.data(), "fmt ", 4) == 0) {
            if (length < 16 || length > 64) return fail("bad format chunk");
            std::vector<uint8_t> fmt;
            if (!source.readRange(path, body, length, fmt, &why) || fmt.size() < length) return fail("truncated format chunk");
            tag = u16(fmt.data());
            channels = u16(fmt.data() + 2);
            rate = u32(fmt.data() + 4);
            bits = u16(fmt.data() + 14);
            if (tag == 0xFFFE) {
                if (length < 40) return fail("bad extensible format chunk");
                tag = u16(fmt.data() + 24);  // the sub-format GUID starts with the plain format tag
            }
            haveFormat = true;
        } else if (std::memcmp(head.data(), "data", 4) == 0) {
            if (!haveFormat) return fail("data before the format chunk");
            if (channels == 0 || channels > 8) return fail("unsupported channel count " + std::to_string(channels));
            if (rate < 8000 || rate > 384000) return fail("unsupported sample rate " + std::to_string(rate));
            if (tag == 1 && bits == 16) format_ = Format::Int16;
            else if (tag == 1 && bits == 24) format_ = Format::Int24;
            else if (tag == 1 && bits == 32) format_ = Format::Int32;
            else if (tag == 3 && bits == 32) format_ = Format::Float32;
            else return fail("unsupported WAV encoding (format " + std::to_string(tag) + ", " + std::to_string(bits) + " bits)");
            fileChannels_ = channels;
            frameBytes_ = channels * (bits / 8u);
            dataOffset_ = body;
            // A recording cut short (power lost) may say 0 or more than the file holds: the file size decides
            const uint64_t available = size - body;
            const uint64_t bytes = length == 0 || length > available ? available : length;
            frames_ = bytes / frameBytes_;
            info_.sampleRate = rate;
            info_.channels = std::min<uint32_t>(channels, 2);
            info_.totalSamples = frames_;
            info_.totalExact = true;
            source_ = &source;
            path_ = path;
            position_ = 0;
            buffer_.resize(static_cast<size_t>(kMaxDecodeFrames) * frameBytes_);
            return true;
        }
        offset = body + length + (length & 1u);  // chunks are padded to an even size
    }
    return fail("no audio data");
}

bool WavStream::seek(uint64_t sampleFrame) {
    if (!source_) return false;
    position_ = std::min(sampleFrame, frames_);
    return true;
}

uint32_t WavStream::decode(int16_t* pcm) {
    if (!source_ || position_ >= frames_) return 0;
    const uint32_t want = static_cast<uint32_t>(std::min<uint64_t>(kMaxDecodeFrames, frames_ - position_));
    if (!source_->readRange(path_, dataOffset_ + position_ * frameBytes_, want * frameBytes_, buffer_, nullptr)) return 0;
    const uint32_t frames = static_cast<uint32_t>(buffer_.size() / frameBytes_);
    const uint32_t out = info_.channels;
    const uint32_t sampleBytes = frameBytes_ / fileChannels_;
    for (uint32_t i = 0; i < frames; ++i) {
        for (uint32_t c = 0; c < out; ++c) {
            const uint8_t* p = buffer_.data() + static_cast<size_t>(i) * frameBytes_ + c * sampleBytes;
            int16_t v = 0;
            switch (format_) {
                case Format::Int16: v = static_cast<int16_t>(u16(p)); break;
                case Format::Int24: v = static_cast<int16_t>(u16(p + 1)); break;  // the top 16 bits
                case Format::Int32: v = static_cast<int16_t>(u16(p + 2)); break;
                case Format::Float32: {
                    float f;
                    std::memcpy(&f, p, 4);
                    if (!(f == f)) f = 0.0f;  // NaN
                    v = static_cast<int16_t>(std::lrint(std::clamp(f, -1.0f, 32767.0f / 32768.0f) * 32768.0f));
                    break;
                }
            }
            pcm[i * out + c] = v;
        }
    }
    position_ += frames;
    return frames;
}

}  // namespace jamzero::player
