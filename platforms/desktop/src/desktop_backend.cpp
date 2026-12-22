#include "jamzero/desktop/desktop_backend.hpp"

#include "jamzero/desktop/file_browser.hpp"

namespace jamzero::desktop {

std::shared_ptr<const domain::DeviceState> DesktopBackend::state() { return current().device().snapshot(); }

domain::DeviceCapabilities DesktopBackend::capabilities() { return current().device().capabilities(); }

ui::HealthInfo DesktopBackend::health() {
    node::AudioNode& n = current();
    const network::NetworkStats net = n.session().stats();
    ui::HealthInfo h;
    h.available = true;
    h.deadlineMisses = n.deadlineMisses();
    h.blocksDropped = net.blocksDropped;
    h.packetLossPercent = net.reportedPacketLoss * 100.0;
    h.activePeers = net.activePeers;
    h.activeStreams = net.activeStreams;
    return h;
}

ui::DeviceInfo DesktopBackend::info() {
    ui::DeviceInfo i;
    i.firmwareVersion = JAMZERO_VERSION " (desktop)";
    i.hardware = hardware_;
    i.address = address_;
    i.mcp = mcp_;
    i.sampleRate = node_.sampleRate();
    i.blockFrames = node_.blockFrames();
    return i;
}

ui::AudioSetup DesktopBackend::audioSetup(bool listDevices) {
    ui::AudioSetup a;
    if (!audio_) return a;
    if (listDevices) {
        std::vector<AudioDeviceInfo> inputs, outputs;
        if (DuplexAudio::list(inputs, outputs, nullptr)) {
            for (const auto& d : outputs) a.outputs.push_back({d.name, d.isDefault});
            for (const auto& d : inputs) a.inputs.push_back({d.name, d.isDefault});
        }
    }
    const AudioDeviceChoice c = audio_->choice();
    a.output = c.output;
    a.input = c.input;
    a.capture = c.capture;
    a.inputChannel = c.inputChannel;
    a.running = audio_->running();
    a.outputOpen = audio_->outputName();
    a.inputOpen = audio_->inputName();
    a.inputChannelCount = audio_->inputChannelCount();
    a.sampleRate = audio_->sampleRate();
    a.periodFrames = audio_->periodFrames();
    return a;
}

bool DesktopBackend::selectAudioDevices(const ui::AudioSelection& selection, std::string* error) {
    if (!audio_) return ui::IUiBackend::selectAudioDevices(selection, error);
    const AudioDeviceChoice choice{selection.output, selection.input, selection.capture, selection.inputChannel};
    if (!audio_->select(choice, error)) return false;
    if (!choicePath_.empty()) saveAudioDeviceChoice(choicePath_, choice);  // the next launch opens the same devices
    return true;
}

bool DesktopBackend::openFolder(const std::string& packageFolder) {
    return showPackageInFileBrowser(node_.packageDir(), packageFolder);
}

}  // namespace jamzero::desktop
