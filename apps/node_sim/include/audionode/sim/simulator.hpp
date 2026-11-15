#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "audionode/audio_io.hpp"
#include "audionode/host/sim_network.hpp"
#include "audionode/host/virtual_audio.hpp"
#include "audionode/host/virtual_scheduler.hpp"
#include "audionode/metrics/trace_buffer.hpp"
#include "audionode/node/audio_node.hpp"
#include "audionode/sim/scenario.hpp"

namespace audionode::sim {

// Outcome of a scheduled command, kept for the summary
struct CommandResult {
    double atSeconds = 0.0;
    std::string node;
    std::string command;
    std::string status;
};

// Deterministic multi-node simulation built on the real shared libraries (AudioBus, AoO, domain).
// Only the sockets, the audio hardware and the clock are replaced.
class Simulator {
public:
    explicit Simulator(ScenarioSpec spec, size_t traceCapacity = 1 << 20);
    ~Simulator();

    Simulator(const Simulator&) = delete;
    Simulator& operator=(const Simulator&) = delete;

    // Live audio, before build(): the node reads `input` instead of its scenario capture and writes to `output` instead of the
    // recording (either may be null). Virtual time then has to follow the caller's audio clock through runFor().
    void useLiveIo(const std::string& node, IAudioInput* input, IAudioOutput* output);

    // Before build(): the card player is no longer serviced after every block; the caller runs servicePlayer() on its own thread
    void setPlayerServiceExternal(bool external) { playerServiceExternal_ = external; }
    void servicePlayer(const std::string& node);

    // Creates and starts all nodes; no virtual time passes
    bool build(std::string* error = nullptr);

    // Advances virtual time through the whole scenario
    void run();

    // Advances virtual time by a number of seconds (build() must have succeeded)
    void runFor(double seconds);

    const ScenarioSpec& spec() const { return spec_; }
    double nowSeconds() const;

    node::AudioNode& node(const std::string& name);
    // Applies a control command to a node now, the way a touchscreen or a scheduled command would
    domain::CommandStatus submit(const std::string& node, const domain::Command& command);
    const host::CaptureOutput& output(const std::string& name) const;
    host::SimNetwork& network() { return *network_; }
    metrics::TraceBuffer& trace() { return trace_; }
    const std::vector<CommandResult>& commandResults() const { return commandResults_; }

    // Hash of the exact output samples of a node, used to verify reproducibility
    uint64_t outputHash(const std::string& name) const;

    // Machine readable scenario summary (JSON)
    std::string summaryJson() const;

    // Writes output WAVs, per-node reports (JSON/CSV), summary.json and the Perfetto trace
    bool writeOutputs(const std::string& directory, bool writeTrace, std::string* error) const;

private:
    struct SimNode;

    SimNode& find(const std::string& name) const;
    void scheduleBlock(SimNode& n, uint64_t blockIndex);
    void scheduleNetTick(SimNode& n, uint64_t tick);
    void scheduleExternalEvents();
    uint64_t blockTimeNs(const SimNode& n, uint64_t blockIndex) const;

    ScenarioSpec spec_;
    host::VirtualScheduler scheduler_;
    std::unique_ptr<host::SimNetwork> network_;
    metrics::TraceBuffer trace_;
    std::vector<std::unique_ptr<SimNode>> nodes_;
    std::vector<CommandResult> commandResults_;
    struct LiveIo {
        IAudioInput* input = nullptr;
        IAudioOutput* output = nullptr;
    };

    std::map<std::string, LiveIo> liveIo_;
    bool playerServiceExternal_ = false;
    uint64_t endNs_ = 0;
    bool built_ = false;
    bool eventsScheduled_ = false;
};

}  // namespace audionode::sim
