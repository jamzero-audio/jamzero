#include "sim_backend.hpp"

#include "audionode/desktop/file_browser.hpp"

namespace audionode::uisim {

bool SimBackend::openFolder(const std::string& packageFolder) {
    if (packageDir_.empty()) return false;
    return desktop::openInFileBrowser(desktop::packageFolderPath(packageDir_, packageFolder));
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
    i.firmwareVersion = "0.1.0 (simulator)";
    i.hardware = "Native simulator";
    i.sampleRate = config.sampleRate;
    i.blockFrames = config.blockFrames;
    for (const auto& ns : sim_.spec().nodes) {
        if (ns.name == node_) i.address = ns.endpoint.toString();
    }
    return i;
}

}  // namespace audionode::uisim
