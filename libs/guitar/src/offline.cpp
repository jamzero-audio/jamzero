#include "audionode/guitar/offline.hpp"

#include <algorithm>

namespace audionode::guitar {

std::vector<float> renderOffline(GuitarChain& chain, uint32_t sampleRate, const std::vector<float>& input,
                                 uint32_t blockFrames, uint32_t tailFrames) {
    std::vector<float> block(blockFrames, 0.0f);
    float* ptr = block.data();
    AudioBlock io{&ptr, 1, blockFrames, 0};

    // Pre-roll with silence (about 50 ms) so pending models and bypass fades are fully in place
    const uint32_t preroll = std::max<uint32_t>(4, static_cast<uint32_t>(sampleRate * 0.05 / blockFrames) + 1);
    for (uint32_t i = 0; i < preroll; ++i) {
        std::fill(block.begin(), block.end(), 0.0f);
        io.frames = blockFrames;
        chain.process(ConstAudioBlock(io), io);
    }
    chain.reset();

    const size_t total = input.size() + tailFrames;
    std::vector<float> out(total, 0.0f);
    for (size_t pos = 0; pos < total; pos += blockFrames) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(blockFrames, total - pos));
        std::fill(block.begin(), block.end(), 0.0f);
        for (uint32_t i = 0; i < n && pos + i < input.size(); ++i) block[i] = input[pos + i];
        io.frames = blockFrames;
        chain.process(ConstAudioBlock(io), io);
        std::copy(block.begin(), block.begin() + n, out.begin() + static_cast<std::ptrdiff_t>(pos));
    }
    return out;
}

}  // namespace audionode::guitar
