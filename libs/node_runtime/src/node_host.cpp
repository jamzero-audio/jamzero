#include "jamzero/node/node_host.hpp"

#include <algorithm>

namespace jamzero::node {

NodeHost::NodeHost(IAudioOutput& output, uint32_t maxFrames, uint32_t fadeFrames, uint32_t holdFrames)
    : fading_(output, maxFrames), fadeFrames_(fadeFrames), blockFrames_(std::max<uint32_t>(maxFrames, 1)), holdFrames_(holdFrames) {}

NodeHost::~NodeHost() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& n : owned_) {
        if (n && n->node) n->node->stop();
    }
}

void NodeHost::activate(std::shared_ptr<NodeInstance> next) {
    if (!next) return;
    std::lock_guard<std::mutex> lock(mutex_);
    next->seq = ++seqCounter_;
    owned_.push_back(next);
    latest_ = next;
    pending_.store(next.get(), std::memory_order_release);
}

std::shared_ptr<NodeInstance> NodeHost::current() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return latest_;
}

size_t NodeHost::collectRetired() {
    std::lock_guard<std::mutex> lock(mutex_);
    const uint64_t running = audioSeq_.load(std::memory_order_acquire);
    size_t released = 0;
    for (auto it = owned_.begin(); it != owned_.end();) {
        // Older than what the audio thread runs and not held by the network thread (use_count 1 = only us)
        if ((*it)->seq < running && it->use_count() == 1) {
            if ((*it)->node) (*it)->node->stop();
            it = owned_.erase(it);
            ++released;
        } else {
            ++it;
        }
    }
    return released;
}

void NodeHost::processAudioBlock() noexcept {
    if (active_ == nullptr) {
        // Very first instance: nothing to fade out
        NodeInstance* first = pending_.exchange(nullptr, std::memory_order_acq_rel);
        if (first == nullptr) return;
        active_ = first;
        audioSeq_.store(first->seq, std::memory_order_release);
    } else if (!fadingOut_ && pending_.load(std::memory_order_acquire) != nullptr) {
        fading_.fadeTo(0.0f, fadeFrames_);
        fadingOut_ = true;
    }

    if (fadingOut_ && fading_.settled()) {
        NodeInstance* next = pending_.exchange(nullptr, std::memory_order_acq_rel);
        if (next != nullptr) {
            active_ = next;
            audioSeq_.store(next->seq, std::memory_order_release);
        }
        fadingOut_ = false;
        holdLeft_ = holdFrames_;
        if (holdLeft_ == 0) fading_.fadeTo(1.0f, fadeFrames_);
    } else if (holdLeft_ > 0) {
        holdLeft_ = holdLeft_ > blockFrames_ ? holdLeft_ - blockFrames_ : 0;
        if (holdLeft_ == 0) fading_.fadeTo(1.0f, fadeFrames_);
    }
    active_->node->processAudioBlock();
}

std::shared_ptr<NodeInstance> NodeHost::networkNode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return latest_;
}

void NodeHost::networkPump(uint64_t ntpNow) {
    if (auto n = networkNode()) n->node->networkPump(ntpNow);
}

void NodeHost::networkSend() {
    if (auto n = networkNode()) n->node->networkSend();
}

void NodeHost::onPacket(const uint8_t* data, uint32_t size, const network::Endpoint& from, uint64_t ntpNow) {
    if (auto n = networkNode()) n->node->onPacket(data, size, from, ntpNow);
}

}  // namespace jamzero::node
