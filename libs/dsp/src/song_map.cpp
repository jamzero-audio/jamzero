#include "jamzero/dsp/song_map.hpp"

#include <algorithm>

namespace jamzero::dsp {

double SongMap::stepAt(double frame, double& stepsPerFrameHere) const noexcept {
    stepsPerFrameHere = stepsPerFrame;
    if (anchors.empty()) return 0.0;
    const auto next = std::upper_bound(anchors.begin(), anchors.end(), frame, [](double f, const Anchor& a) { return f < a.frame; });
    if (next == anchors.begin()) return anchors.front().step + (frame - anchors.front().frame) * stepsPerFrame;
    const Anchor& a = *(next - 1);
    if (next != anchors.end()) stepsPerFrameHere = (next->step - a.step) / (next->frame - a.frame);
    return a.step + (frame - a.frame) * stepsPerFrameHere;
}

}  // namespace jamzero::dsp
