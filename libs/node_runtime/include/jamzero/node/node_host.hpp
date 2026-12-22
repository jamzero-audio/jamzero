#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#include "jamzero/config/sequence.hpp"
#include "jamzero/guitar/guitar_chain.hpp"
#include "jamzero/node/audio_node.hpp"
#include "jamzero/node/fading_output.hpp"
#include "jamzero/player/track_player.hpp"

namespace jamzero::node {

// One complete audio graph: the node plus the guitar chain attached to its local input
struct NodeInstance {
    std::shared_ptr<player::TrackPlayer> track;  // shared by the instances of one package; outlives the node that reads it
    std::shared_ptr<guitar::GuitarChain> chain;  // declared first so it outlives the node that points at it; a room change keeps it
    std::unique_ptr<AudioNode> node;
    domain::DeviceMode mode = domain::DeviceMode::Audio;
    std::string room;
    // The sequence the chain follows and its text as read last (control side, under the controller's lock)
    config::Sequence sequence;
    std::string sequenceText;
    uint64_t seq = 0;  // assigned on activation
};

// Runs the active NodeInstance and swaps it for a new one without touching the audio thread's real-time rules.
//
// Threads:
//  - audio:   processAudioBlock()
//  - network: networkPump(), networkSend(), onPacket()
//  - control: activate(), current(), collectRetired()
//
// A new instance is fully built and started before activate(). The audio thread fades the output down, adopts
// the new instance at a block boundary, keeps it silent for a hold time and fades back up, so graph changes never click.
// The hold covers the new instance's first blocks: on the ESP32-P4 they run on cold caches (up to 3 blocks of time each with
// a NAM model) and a late block plays silence; heard during the fade-in it clicked, in the hold it is silence like the rest. Old instances are
// released by the control thread once the audio thread has moved on.
class NodeHost {
public:
    // maxFrames: the block length; fadeFrames: each fade; holdFrames: silence between the swap and the fade-in
    NodeHost(IAudioOutput& output, uint32_t maxFrames, uint32_t fadeFrames = 240, uint32_t holdFrames = 480);
    ~NodeHost();

    NodeHost(const NodeHost&) = delete;
    NodeHost& operator=(const NodeHost&) = delete;

    // Output every instance must be built with
    IAudioOutput& output() { return fading_; }
    // Copies what leaves for the device, fades included, to `tap` (the recorder); it must outlive the host. Any thread.
    void setOutputTap(IAudioOutput* tap) noexcept { fading_.setTap(tap); }

    // --- Control thread ---
    void activate(std::shared_ptr<NodeInstance> next);
    std::shared_ptr<NodeInstance> current() const;
    // Stops and frees instances the audio thread no longer uses; returns how many were released
    size_t collectRetired();

    // --- Audio thread ---
    void processAudioBlock() noexcept;
    uint64_t activeSeq() const noexcept { return audioSeq_.load(std::memory_order_acquire); }

    // --- Network thread ---
    void networkPump(uint64_t ntpNow);
    void networkSend();
    void onPacket(const uint8_t* data, uint32_t size, const network::Endpoint& from, uint64_t ntpNow = 0);

private:
    std::shared_ptr<NodeInstance> networkNode() const;

    FadingOutput fading_;
    uint32_t fadeFrames_;
    uint32_t blockFrames_;
    uint32_t holdFrames_;
    uint32_t holdLeft_ = 0;  // audio thread only: frames of silence left before the fade-in

    std::atomic<NodeInstance*> pending_{nullptr};
    std::atomic<uint64_t> audioSeq_{0};
    NodeInstance* active_ = nullptr;  // audio thread only
    bool fadingOut_ = false;          // audio thread only

    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<NodeInstance>> owned_;
    std::shared_ptr<NodeInstance> latest_;
    uint64_t seqCounter_ = 0;
};

}  // namespace jamzero::node
