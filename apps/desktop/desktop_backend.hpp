#pragma once

#include <string>

#include "audionode/desktop/desktop_node.hpp"
#include "audionode/ui/backend.hpp"

namespace audionode::desktop {

// Connects the touchscreen UI to the running desktop node; the UI sees only the domain state and ControlCommands
class DesktopBackend final : public ui::IUiBackend {
public:
    DesktopBackend(DesktopNode& node, std::string address, std::string hardware)
        : node_(node), address_(std::move(address)), hardware_(std::move(hardware)) {}

    std::shared_ptr<const domain::DeviceState> state() override;
    domain::DeviceCapabilities capabilities() override;
    ui::HealthInfo health() override;
    ui::DeviceInfo info() override;
    domain::CommandStatus submit(const domain::Command& command) override { return node_.controller().submit(command); }
    bool canOpenFolders() override { return true; }
    bool openFolder(const std::string& packageFolder) override;

private:
    node::AudioNode& current() const { return *node_.host().current()->node; }

    DesktopNode& node_;
    std::string address_;
    std::string hardware_;
};

}  // namespace audionode::desktop
