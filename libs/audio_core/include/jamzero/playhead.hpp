#pragma once

namespace jamzero {

// Where a playing file is, read on the audio thread after its block was taken
class IPlayhead {
public:
    virtual ~IPlayhead() = default;
    // Output frame of the file at the first sample of the current block; false while nothing plays or the place is not known exactly
    virtual bool playhead(double& frame) const noexcept = 0;
};

}  // namespace jamzero
