#include <doctest.h>

#include <vector>

#include "audionode/desktop/live_audio.hpp"

using namespace audionode;
using namespace audionode::desktop;

namespace {

constexpr uint32_t kBlock = 64;

// Reads one mono block into `out`
void readBlock(LiveInput& in, std::vector<float>& out) {
    out.assign(kBlock, -2.0f);
    float* channels[1] = {out.data()};
    AudioBlock block;
    block.channels = channels;
    block.channelCount = 1;
    block.frames = kBlock;
    in.read(block);
}

// Pushes `frames` mono frames of a ramp starting at `first` (value = frame index)
void pushRamp(LiveInput& in, uint32_t first, uint32_t frames) {
    std::vector<float> data(frames);
    for (uint32_t i = 0; i < frames; ++i) data[i] = static_cast<float>(first + i);
    in.push(data.data(), frames, 1, 0);
}

}  // namespace

TEST_CASE("LiveInput answers silence until the margin has arrived, then plays the frames in order") {
    LiveInput in(1, kBlock, kBlock);  // prefill = 128 frames
    std::vector<float> out;

    pushRamp(in, 0, kBlock);
    readBlock(in, out);
    CHECK(out[0] == 0.0f);  // still priming: silence, nothing consumed
    CHECK(out[kBlock - 1] == 0.0f);
    CHECK(in.stats().underruns == 0);

    pushRamp(in, kBlock, kBlock);
    readBlock(in, out);
    for (uint32_t i = 0; i < kBlock; ++i) CHECK(out[i] == static_cast<float>(i));
    pushRamp(in, 2 * kBlock, kBlock);
    readBlock(in, out);
    for (uint32_t i = 0; i < kBlock; ++i) CHECK(out[i] == static_cast<float>(kBlock + i));
    CHECK(in.stats().underruns == 0);
}

TEST_CASE("LiveInput counts an underrun, plays silence and primes again") {
    LiveInput in(1, kBlock, 0);  // prefill = one block
    std::vector<float> out;
    pushRamp(in, 1, kBlock);
    readBlock(in, out);
    CHECK(out[0] == 1.0f);

    readBlock(in, out);  // the device did not deliver
    CHECK(in.stats().underruns == 1);
    for (float v : out) CHECK(v == 0.0f);

    pushRamp(in, 100, kBlock);
    readBlock(in, out);
    CHECK(out[0] == 100.0f);  // back, from the first frame that arrived after the gap
}

TEST_CASE("LiveInput drops the oldest frames when the device runs ahead, so the delay stays bounded") {
    LiveInput in(1, kBlock, kBlock);
    std::vector<float> out;
    pushRamp(in, 0, 1000);  // far above the high water mark
    readBlock(in, out);
    CHECK(in.stats().droppedFrames > 0);
    // What is read is recent audio: the ring keeps about one prefill of frames before the newest one
    CHECK(out[0] >= 1000.0f - static_cast<float>(in.prefillFrames()));
    CHECK(in.bufferedFrames() <= in.prefillFrames());
}

TEST_CASE("LiveInput takes the requested channel of a multichannel device") {
    LiveInput in(1, kBlock, 0);
    std::vector<float> stereo(2 * kBlock);
    for (uint32_t i = 0; i < kBlock; ++i) {
        stereo[2 * i] = 0.25f;
        stereo[2 * i + 1] = -0.5f;
    }
    in.push(stereo.data(), kBlock, 2, 1);
    std::vector<float> out;
    readBlock(in, out);
    CHECK(out[10] == -0.5f);
}

TEST_CASE("LiveInput refuses frames only when its ring is full") {
    LiveInput in(1, kBlock, 0);
    for (int i = 0; i < 200; ++i) pushRamp(in, 0, kBlock);  // nobody reads
    CHECK(in.stats().overflowFrames > 0);
    in.reset();
    CHECK(in.stats().overflowFrames == 0);
}

TEST_CASE("LiveOutput queues blocks, drains exactly what is asked and clamps") {
    LiveOutput out(2, 256);
    std::vector<float> left(kBlock, 0.5f), right(kBlock, 3.0f);
    const float* channels[2] = {left.data(), right.data()};
    out.write(ConstAudioBlock(channels, 2, kBlock));
    out.write(ConstAudioBlock(channels, 2, kBlock));
    CHECK(out.availableFrames() == 2 * kBlock);

    std::vector<float> device(2 * 100);
    out.drain(device.data(), 100);
    CHECK(device[0] == 0.5f);
    CHECK(device[1] == 1.0f);  // clamped
    CHECK(out.availableFrames() == 28);
    CHECK(out.starvedFrames() == 0);

    out.drain(device.data(), 100);  // only 28 frames left: the rest is silence
    CHECK(out.starvedFrames() == 72);
    CHECK(device[2 * 27] == 0.5f);
    CHECK(device[2 * 28] == 0.0f);
}

TEST_CASE("LiveOutput drops what does not fit and counts it") {
    LiveOutput out(2, 100);
    std::vector<float> mono(kBlock, 0.1f);
    const float* channels[1] = {mono.data()};
    out.write(ConstAudioBlock(channels, 1, kBlock));
    out.write(ConstAudioBlock(channels, 1, kBlock));  // mono is copied to both channels; only 36 frames fit
    CHECK(out.availableFrames() == 100);
    CHECK(out.droppedFrames() == 28);
}
