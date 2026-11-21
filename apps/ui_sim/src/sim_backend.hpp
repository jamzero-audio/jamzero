#pragma once

#include <string>

#include "audionode/sim/simulator.hpp"
#include "audionode/ui/backend.hpp"

namespace audionode::uisim {

// Connects the touchscreen UI to one node of the native simulator; the UI sees only the domain state and ControlCommands
class SimBackend final : public ui::IUiBackend {
public:
    // `packageDir` is the folder of the node's package (empty: the folder buttons are hidden)
    SimBackend(sim::Simulator& simulator, std::string node, std::string packageDir = {})
        : sim_(simulator), node_(std::move(node)), packageDir_(std::move(packageDir)) {}

    std::shared_ptr<const domain::DeviceState> state() override { return sim_.node(node_).device().snapshot(); }
    domain::DeviceCapabilities capabilities() override { return sim_.node(node_).device().capabilities(); }
    ui::HealthInfo health() override;
    ui::DeviceInfo info() override;
    domain::CommandStatus submit(const domain::Command& command) override { return sim_.submit(node_, command); }
    bool canOpenFolders() override { return !packageDir_.empty(); }
    bool openFolder(const std::string& packageFolder) override;

private:
    sim::Simulator& sim_;
    std::string node_;
    std::string packageDir_;
};

}  // namespace audionode::uisim
