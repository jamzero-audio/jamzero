#pragma once

#include <functional>
#include <memory>

#include "freertos/FreeRTOS.h"
#include "jamzero/control/control.hpp"
#include "jamzero/domain/command.hpp"

namespace jamzero::node {
class NodeController;
}

namespace jamzero::esp {

// Every command of the live node runs on one task, the control task, whose stack is in internal RAM (preparing a preset reads
// flash, which switches the cache off) and deep enough for it. The screen, the cable and TCP hand their commands over and wait,
// so their own tasks keep small stacks instead of one large internal stack each.

// Called once by the control task: it becomes the task that runs the commands
void startCommandTask(node::NodeController& controller);
// Runs queued commands on the control task for `wait` ticks, then returns
void serviceCommands(TickType_t wait);
// Runs a command on the control task and waits for its status (directly when called from it)
domain::CommandStatus runCommand(const domain::Command& command);

// Runs `work` on the control task and waits for it (directly when called from it): what writes the flash for a task whose stack
// is in PSRAM. False when the live node does not run
bool runOnCommandTask(const std::function<void()>& work);

// A control target whose commands go through runCommand; everything else reads the node directly
class QueuedTarget final : public control::Target {
public:
    explicit QueuedTarget(control::Target& inner) : inner_(inner) {}
    std::shared_ptr<const domain::DeviceState> state() override { return inner_.state(); }
    domain::CommandStatus submit(const domain::Command& command) override { return runCommand(command); }
    domain::DeviceCapabilities capabilities() override { return inner_.capabilities(); }
    control::Health health() override { return inner_.health(); }

private:
    control::Target& inner_;
};

}  // namespace jamzero::esp
