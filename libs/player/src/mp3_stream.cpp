#include "jamzero/player/mp3_stream.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#include "minimp3.h"

namespace jamzero::player {

namespace {

// Bytes kept in memory; minimp3 wants several frames after the current one to confirm a sync
constexpr size_t kBufferBytes = 16 * 1024;
constexpr size_t kReadBytes = 8 * 1024;
constexpr uint32_t kMaxFrameBytes = 1441;
// Frames decoded and dropped after a jump (bit reservoir and overlap warm-up)
constexpr uint32_t kSeekWarmFrames = 2;
// The same before an exact jump: the bit reservoir (511 bytes at most) and the overlap are then whole at the frame wanted
constexpr uint32_t kExactWarmFrames = 4;

uint32_t beU32(const uint8_t* p) { return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3]; }

}  // namespace

struct Mp3Stream::Impl {
    mp3dec_t dec;
    config::IFileSource* source = nullptr;
    std::string path;
    std::vector<uint8_t> buf;
    size_t pos = 0;
    size_t have = 0;
    uint64_t fileOffset = 0;  // offset of the next byte to read from the file
    bool eof = false;
    uint64_t streamStart = 0; // file offset of the first frame, the Xing frame when there is one (its table starts there)
    uint64_t firstFrame = 0;  // file offset of the first audio frame
    uint64_t audioBytes = 0;  // bytes from the first audio frame to the end of the file
    bool hasToc = false;      // Xing seek table present
    uint8_t toc[100] = {};    // position in 1/256 of the stream for each percent of the duration
    uint64_t tocBytes = 0;    // stream size the table is relative to
    uint32_t spf = 1152;
    uint32_t hz = 0;
    uint32_t constantKbps = 0;  // bitrate of a file of constant bitrate, 0 = variable
    uint32_t skip = 0;          // samples to drop from the next frame (an exact jump lands inside it)

    // Where the nth audio frame starts in a file of constant bitrate (its padding keeps it within a byte)
    uint64_t frameOffset(uint64_t n) const { return firstFrame + n * spf * 125 * constantKbps / hz; }

    // Moves the unread bytes to the front and tops the buffer up from the file
    void refill() {
        if (pos > 0) {
            std::memmove(buf.data(), buf.data() + pos, have - pos);
            have -= pos;
            pos = 0;
        }
        std::vector<uint8_t> chunk;
        while (!eof && have + kReadBytes <= buf.size()) {
            if (!source->readRange(path, fileOffset, static_cast<uint32_t>(kReadBytes), chunk, nullptr) || chunk.empty()) {
                eof = true;
                break;
            }
            std::memcpy(buf.data() + have, chunk.data(), chunk.size());
            have += chunk.size();
            fileOffset += chunk.size();
            if (chunk.size() < kReadBytes) eof = true;
        }
    }
};

Mp3Stream::Mp3Stream() : impl_(new Impl) { impl_->buf.resize(kBufferBytes); }

Mp3Stream::~Mp3Stream() = default;

bool Mp3Stream::open(config::IFileSource& source, const std::string& path, std::string* error) {
    open_ = false;
    info_ = Mp3Info{};
    Impl& s = *impl_;
    s.source = &source;
    s.path = path;
    s.pos = s.have = 0;
    s.fileOffset = 0;
    s.eof = false;
    s.skip = 0;
    exact_ = true;
    s.refill();
    auto fail = [&](const char* why) {
        if (error) *error = path + ": " + why;
        return false;
    };
    if (s.have == 0) return fail("empty or unreadable file");

    // ID3v2 tag: skip it so that binary data inside (cover art) cannot look like a frame
    uint64_t audioStart = 0;
    if (s.have >= 10 && std::memcmp(s.buf.data(), "ID3", 3) == 0) {
        const uint8_t* b = s.buf.data();
        const uint64_t size = (uint64_t{b[6] & 0x7Fu} << 21) | (uint64_t{b[7] & 0x7Fu} << 14) | (uint64_t{b[8] & 0x7Fu} << 7) | (b[9] & 0x7Fu);
        audioStart = 10 + size + ((b[5] & 0x10) ? 10 : 0);
        s.pos = s.have = 0;
        s.fileOffset = audioStart;
        s.eof = false;
        s.refill();
        if (s.have == 0) return fail("no audio after the tag");
    }

    // Probe with a scratch decoder so the real one starts on the first audio frame
    mp3dec_t probe;
    mp3dec_init(&probe);
    mp3dec_frame_info_t fi;
    std::vector<int16_t> scratch(kMp3MaxFrameSamples * 2);
    const int samples = mp3dec_decode_frame(&probe, s.buf.data(), static_cast<int>(s.have), scratch.data(), &fi);
    if (fi.frame_bytes == 0 || fi.hz == 0 || (fi.channels != 1 && fi.channels != 2)) return fail("not an MP3 file");
    if (samples == 0 && fi.frame_bytes == 0) return fail("not an MP3 file");
    info_.sampleRate = static_cast<uint32_t>(fi.hz);
    info_.channels = static_cast<uint32_t>(fi.channels);
    const uint32_t spf = fi.hz < 32000 ? 576 : 1152;

    // Xing/Info frame (VBR or LAME tag): holds the exact frame count and is not audio
    const uint8_t* frame = s.buf.data() + fi.frame_offset;
    const bool mpeg1 = ((frame[1] >> 3) & 3) == 3;
    const bool mono = (frame[3] >> 6) == 3;
    const size_t sideInfo = mpeg1 ? (mono ? 17 : 32) : (mono ? 9 : 17);
    const size_t tag = fi.frame_offset + 4 + ((frame[1] & 1) ? 0 : 2) + sideInfo;
    bool skipFirst = false;
    bool variable = false;
    if (tag + 12 <= s.have && (std::memcmp(frame + (tag - fi.frame_offset), "Xing", 4) == 0 || std::memcmp(frame + (tag - fi.frame_offset), "Info", 4) == 0)) {
        const uint8_t* x = s.buf.data() + tag;
        const uint32_t flags = beU32(x + 4);
        size_t field = 8;
        if (flags & 1u) {
            info_.totalSamples = uint64_t{beU32(x + field)} * spf;
            info_.totalExact = true;
            field += 4;
        }
        if (flags & 2u) {
            s.tocBytes = beU32(x + field);
            field += 4;
        }
        if ((flags & 4u) && tag + field + 100 <= s.have) {
            std::memcpy(s.toc, x + field, 100);
            s.hasToc = s.tocBytes > 0;
        }
        skipFirst = true;
        variable = x[0] == 'X';  // "Info" marks a constant bitrate
    }
    uint64_t fileSize = 0;
    if (!source.fileSize(path, fileSize)) fileSize = audioStart + s.have;
    const uint64_t audioBytes = fileSize > audioStart ? fileSize - audioStart : 0;
    if (!info_.totalExact) {
        // Constant bitrate estimate: audio bytes over bytes per second
        if (fi.bitrate_kbps > 0) info_.totalSamples = audioBytes * 8 * fi.hz / (uint64_t{static_cast<uint32_t>(fi.bitrate_kbps)} * 1000);
    }
    s.spf = spf;
    s.hz = info_.sampleRate;
    s.constantKbps = variable || fi.bitrate_kbps <= 0 ? 0 : static_cast<uint32_t>(fi.bitrate_kbps);
    s.streamStart = audioStart + fi.frame_offset;
    s.firstFrame = audioStart + fi.frame_offset + (skipFirst ? static_cast<uint64_t>(fi.frame_bytes - fi.frame_offset) : 0);  // frame_bytes counts the offset
    s.audioBytes = fileSize > s.firstFrame ? fileSize - s.firstFrame : 0;

    mp3dec_init(&s.dec);
    s.pos = skipFirst ? fi.frame_bytes : fi.frame_offset;
    open_ = true;
    return true;
}

bool Mp3Stream::seek(uint64_t sampleFrame) {
    if (!open_) return false;
    Impl& s = *impl_;
    const uint64_t total = info_.totalSamples;
    if (total > 0 && sampleFrame > total) sampleFrame = total;
    s.skip = 0;
    if (sampleFrame > 0 && s.constantKbps > 0 && seekConstant(sampleFrame)) {
        exact_ = true;
        return true;
    }
    exact_ = sampleFrame == 0;
    uint64_t offset = s.firstFrame;
    if (sampleFrame > 0 && total > 0) {
        if (s.hasToc) {
            // Xing table: 1/256 of the stream per entry, interpolated between percent steps (integer math, no double on the P4)
            const uint64_t q = sampleFrame * 25600 / total;  // 1/256 of a percent
            const uint32_t i = static_cast<uint32_t>(std::min<uint64_t>(q >> 8, 99));
            const uint32_t a = s.toc[i];
            const uint32_t b = i < 99 ? s.toc[i + 1] : 256;
            const uint64_t t = (uint64_t{a} << 8) + (static_cast<int64_t>(b) - a) * static_cast<int64_t>(q - (uint64_t{i} << 8));
            offset = s.streamStart + s.tocBytes * t / 65536;
        } else {
            offset = s.firstFrame + s.audioBytes * sampleFrame / total;  // constant bitrate: proportional
        }
        // The first frames after a jump only rebuild the bit reservoir: start earlier and drop them
        const uint64_t back = total > 0 ? uint64_t{kSeekWarmFrames} * s.spf * s.audioBytes / total : 0;
        offset = offset > s.firstFrame + back ? offset - back : s.firstFrame;
    }
    if (offset > s.firstFrame + s.audioBytes) offset = s.firstFrame + s.audioBytes;
    s.pos = s.have = 0;
    s.fileOffset = offset;
    s.eof = false;
    mp3dec_init(&s.dec);
    if (offset > s.firstFrame) {
        std::vector<int16_t> scratch(kMp3MaxFrameSamples * 2);
        for (uint32_t i = 0; i < kSeekWarmFrames; ++i) {
            if (decode(scratch.data()) == 0) break;
        }
    }
    return true;
}

bool Mp3Stream::seekConstant(uint64_t sampleFrame) {
    Impl& s = *impl_;
    const uint64_t frame = sampleFrame / s.spf;
    const uint64_t first = frame > kExactWarmFrames ? frame - kExactWarmFrames : 0;
    const uint64_t from = first > 0 ? s.frameOffset(first) - 1 : s.firstFrame;
    s.pos = s.have = 0;
    s.fileOffset = from;
    s.eof = false;
    mp3dec_init(&s.dec);
    std::vector<int16_t> scratch(kMp3MaxFrameSamples * 2);
    for (uint64_t n = first; n < frame; ++n) {
        if (s.have - s.pos < kMaxFrameBytes * 4 && !s.eof) s.refill();
        mp3dec_frame_info_t fi;
        mp3dec_decode_frame(&s.dec, s.buf.data() + s.pos, static_cast<int>(s.have - s.pos), scratch.data(), &fi);
        if (fi.frame_bytes == 0) return true;  // the end of the file
        if (n == first) {
            const uint64_t found = from + s.pos + static_cast<uint64_t>(fi.frame_offset);
            const uint64_t expected = s.frameOffset(first);
            if (found + 2 < expected || found > expected + 2) return false;  // the bitrate is not constant after all
        }
        s.pos += static_cast<size_t>(fi.frame_bytes);
    }
    s.skip = static_cast<uint32_t>(sampleFrame - frame * s.spf);
    return true;
}

uint32_t Mp3Stream::decode(int16_t* pcm) {
    if (!open_) return 0;
    Impl& s = *impl_;
    mp3dec_frame_info_t fi;
    for (;;) {
        if (s.have - s.pos < kMaxFrameBytes * 4 && !s.eof) s.refill();
        const size_t avail = s.have - s.pos;
        if (avail == 0) return 0;
        const int samples = mp3dec_decode_frame(&s.dec, s.buf.data() + s.pos, static_cast<int>(avail), pcm, &fi);
        if (fi.frame_bytes > 0) {
            s.pos += static_cast<size_t>(fi.frame_bytes);
        } else if (s.eof) {
            return 0;  // trailing bytes that are not a frame (ID3v1 tag, padding)
        } else {
            s.pos = s.have;  // no frame in a full buffer: skip it all
            continue;
        }
        if (samples > 0 && static_cast<uint32_t>(fi.channels) == info_.channels) {
            uint32_t count = static_cast<uint32_t>(samples);
            const uint32_t drop = std::min(s.skip, count - 1);
            s.skip = 0;
            if (drop > 0) {
                count -= drop;
                std::memmove(pcm, pcm + static_cast<size_t>(drop) * info_.channels, static_cast<size_t>(count) * info_.channels * sizeof(int16_t));
            }
            return count;
        }
    }
}

}  // namespace jamzero::player
