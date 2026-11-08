#pragma once

#include <cstdint>
#include <vector>

#include "audionode/audio_block.hpp"

namespace audionode::testing {

// Planar buffer owning its samples with block views for the audio interfaces
class Buf {
public:
    Buf(uint32_t channels, uint32_t frames) : data_(channels, std::vector<float>(frames, 0.0f)), frames_(frames) {
        for (auto& c : data_) ptrs_.push_back(c.data());
    }

    AudioBlock block() { return AudioBlock{ptrs_.data(), static_cast<uint32_t>(data_.size()), frames_, 0}; }
    ConstAudioBlock cblock() const {
        return ConstAudioBlock(const_cast<const float* const*>(ptrs_.data()), static_cast<uint32_t>(data_.size()), frames_);
    }
    std::vector<float>& ch(size_t i) { return data_[i]; }
    const std::vector<float>& ch(size_t i) const { return data_[i]; }
    uint32_t frames() const { return frames_; }

private:
    std::vector<std::vector<float>> data_;
    std::vector<float*> ptrs_;
    uint32_t frames_;
};

// Runs a processor over a whole signal block by block and returns the output
template <typename Processor>
std::vector<std::vector<float>> runProcessor(Processor& p, const std::vector<std::vector<float>>& in, uint32_t block,
                                             uint32_t outChannels = 0) {
    const uint32_t chans = static_cast<uint32_t>(in.size());
    const size_t total = in.empty() ? 0 : in[0].size();
    if (outChannels == 0) outChannels = chans;
    std::vector<std::vector<float>> out(outChannels, std::vector<float>(total, 0.0f));
    Buf bin(chans, block), bout(outChannels, block);
    for (size_t pos = 0; pos < total; pos += block) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(block, total - pos));
        for (uint32_t c = 0; c < chans; ++c) {
            for (uint32_t i = 0; i < n; ++i) bin.ch(c)[i] = in[c][pos + i];
        }
        ConstAudioBlock ib = bin.cblock();
        ib.frames = n;
        AudioBlock ob = bout.block();
        ob.frames = n;
        p.process(ib, ob);
        for (uint32_t c = 0; c < outChannels; ++c) {
            for (uint32_t i = 0; i < n; ++i) out[c][pos + i] = bout.ch(c)[i];
        }
    }
    return out;
}

}  // namespace audionode::testing
