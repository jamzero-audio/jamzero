#include "jamzero/desktop/audio_session.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace jamzero::desktop {

namespace fs = std::filesystem;

bool loadAudioDeviceChoice(const std::string& path, AudioDeviceChoice& choice) {
    std::ifstream file(path);
    if (!file) return false;
    AudioDeviceChoice read;
    std::string line;
    bool any = false;
    while (std::getline(file, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "output") read.output = value;
        else if (key == "input") read.input = value;
        else if (key == "capture") read.capture = value != "0";
        else if (key == "input_channel") read.inputChannel = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
        else continue;
        any = true;
    }
    if (!any || read.inputChannel > 63) return false;
    choice = read;
    return true;
}

bool saveAudioDeviceChoice(const std::string& path, const AudioDeviceChoice& choice) {
    std::error_code ec;
    if (fs::path(path).has_parent_path()) fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string temp = path + ".tmp";
    {
        std::ofstream file(temp, std::ios::trunc);
        file << "output=" << choice.output << "\ninput=" << choice.input << "\ncapture=" << (choice.capture ? 1 : 0)
             << "\ninput_channel=" << choice.inputChannel << "\n";
        if (!file) return false;
    }
    fs::rename(temp, path, ec);
    return !ec;
}

std::string defaultAudioDeviceChoicePath() {
#if defined(_WIN32)
    const char* home = std::getenv("APPDATA");
    const fs::path dir = fs::path(home ? home : ".") / "jamzero";
#else
    const char* home = std::getenv("HOME");
    const fs::path dir = fs::path(home ? home : ".") / ".config" / "jamzero";
#endif
    return (dir / "audio-devices.settings").string();
}

bool AudioSession::open(const AudioDeviceChoice& choice, std::string* error) {
    DuplexConfig config = base_;
    config.outputDevice = choice.output;
    config.inputDevice = choice.input;
    config.capture = choice.capture;
    config.inputChannel = choice.inputChannel;
    auto device = std::make_unique<DuplexAudio>();
    node_.setInputChannel(choice.inputChannel);
    if (!device->open(config, &DesktopNode::deviceCallback, &node_, error)) return false;
    if (choice.capture && choice.inputChannel >= device->inputChannels()) {
        if (error) *error = "the input device has " + std::to_string(device->inputChannels()) + " channel(s), channel " + std::to_string(choice.inputChannel + 1) + " does not exist";
        return false;
    }
    if (!node_.setDeviceRate(device->sampleRate(), error) || !device->start(error)) return false;
    device_ = std::move(device);
    choice_ = choice;
    return true;
}

bool AudioSession::start(const AudioDeviceChoice& choice, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    device_.reset();
    return open(choice, error);
}

bool AudioSession::select(const AudioDeviceChoice& choice, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (device_ && choice == choice_) return true;
    const AudioDeviceChoice previous = choice_;
    const bool hadDevice = device_ != nullptr;
    device_.reset();  // stops the callback before anything of the node is touched
    if (open(choice, error)) return true;
    if (hadDevice) {
        std::string ignored;
        open(previous, &ignored);
    }
    return false;
}

void AudioSession::stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    device_.reset();
}

bool AudioSession::running() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return device_ != nullptr;
}

AudioDeviceChoice AudioSession::choice() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return choice_;
}

std::string AudioSession::outputName() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return device_ ? device_->outputName() : std::string();
}

std::string AudioSession::inputName() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return device_ ? device_->inputName() : std::string();
}

uint32_t AudioSession::inputChannelCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return device_ ? device_->inputChannels() : 0;
}

uint32_t AudioSession::sampleRate() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return device_ ? device_->sampleRate() : 0;
}

uint32_t AudioSession::periodFrames() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return device_ ? device_->periodFrames() : 0;
}

uint64_t AudioSession::inputGaps() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return device_ ? device_->inputGaps() : 0;
}

DevicePackets AudioSession::packets() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return device_ ? device_->packets() : DevicePackets{};
}

std::string AudioSession::describe() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return device_ ? device_->describe() : std::string("audio device closed\n");
}

}  // namespace jamzero::desktop
