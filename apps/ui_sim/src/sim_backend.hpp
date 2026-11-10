#pragma once

#include <string>

#include "audionode/sim/simulator.hpp"
#include "audionode/ui/backend.hpp"

namespace audionode::uisim {

// Connects the touchscreen UI to one node of the native simulator; the UI sees only the domain state and ControlCommands
class SimBackend final : public ui::IUiBackend {
public:
    SimBackend(sim::Simulator& simulator, std::string node) : sim_(simulator), node_(std::move(node)) {}

    std::shared_ptr<const domain::DeviceState> state() override { return sim_.node(node_).device().snapshot(); }
    domain::DeviceCapabilities capabilities() override { return sim_.node(node_).device().capabilities(); }
    ui::HealthInfo health() override;
    ui::DeviceInfo info() override;
    domain::CommandStatus submit(const domain::Command& command) override { return sim_.submit(node_, command); }

private:
    sim::Simulator& sim_;
    std::string node_;
};

}  // namespace audionode::uisim
