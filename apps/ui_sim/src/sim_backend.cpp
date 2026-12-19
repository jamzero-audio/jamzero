#include "sim_backend.hpp"

#include "jamzero/desktop/file_browser.hpp"

namespace jamzero::uisim {

bool SimBackend::openFolder(const std::string& packageFolder) {
    if (packageDir_.empty()) return false;
    return desktop::showPackageInFileBrowser(packageDir_, packageFolder);
}

ui::HealthInfo SimBackend::health() {
    node::AudioNode& n = sim_.node(node_);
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

ui::DeviceInfo SimBackend::info() {
    const node::NodeConfig& config = sim_.node(node_).config();
    ui::DeviceInfo i;
    i.firmwareVersion = JAMZERO_VERSION " (simulator)";
    i.hardware = "Native simulator";
    i.sampleRate = config.sampleRate;
    i.blockFrames = config.blockFrames;
    for (const auto& ns : sim_.spec().nodes) {
        if (ns.name == node_) i.address = ns.endpoint.toString();
    }
    return i;
}

}  // namespace jamzero::uisim
