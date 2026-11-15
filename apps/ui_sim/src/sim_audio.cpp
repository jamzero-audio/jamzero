#include "sim_audio.hpp"

#include <chrono>

namespace audionode::uisim {

namespace {
constexpr auto kServicePeriod = std::chrono::milliseconds(5);
}

bool SimAudio::open(const desktop::DuplexConfig& config, std::string* error) {
    inputChannel_ = config.inputChannel;
    desktop::DuplexConfig c = config;
    c.sampleRate = pump_.sampleRate();
    c.capture = pump_.hasLiveInput();
    return audio_.open(c, &SimAudio::callback, this, error);
}

bool SimAudio::start(std::string* error) {
    serviceRun_ = true;
    service_ = std::thread([this] {
        while (serviceRun_.load(std::memory_order_relaxed)) {
            pump_.servicePlayer();
            std::this_thread::sleep_for(kServicePeriod);
        }
    });
    started_ = true;
    return audio_.start(error);
}

void SimAudio::stop() {
    if (!started_) return;
    started_ = false;
    audio_.stop();  // waits for a running callback, so nothing touches the pump afterwards
    serviceRun_ = false;
    if (service_.joinable()) service_.join();
}

void SimAudio::callback(void* user, const float* in, uint32_t deviceChannels, float* out, uint32_t frames) {
    auto* self = static_cast<SimAudio*>(user);
    if (in && self->pump_.hasLiveInput()) self->pump_.pushInput(in, frames, deviceChannels, self->inputChannel_);
    self->pump_.render(out, frames);
}

}  // namespace audionode::uisim
