#include "desktop_backend.hpp"

#include "audionode/desktop/file_browser.hpp"

namespace audionode::desktop {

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
    i.firmwareVersion = "0.1.0 (desktop)";
    i.hardware = hardware_;
    i.address = address_;
    i.sampleRate = node_.sampleRate();
    i.blockFrames = node_.blockFrames();
    return i;
}

bool DesktopBackend::openFolder(const std::string& packageFolder) {
    return openInFileBrowser(packageFolderPath(node_.packageDir(), packageFolder));
}

}  // namespace audionode::desktop
