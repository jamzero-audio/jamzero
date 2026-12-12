#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "jamzero/domain/command.hpp"
#include "jamzero/sim/sim_network.hpp"
#include "jamzero/network/aoo_session.hpp"
#include "jamzero/network/endpoint.hpp"

namespace jamzero::sim {

// Virtual audio device feeding a node (replaces the ADC)
struct CaptureSpec {
    std::string type = "silence";  // silence | sine | impulse | wav
    uint32_t channels = 1;
    double frequencyHz = 440.0;
    double amplitude = 0.5;
    uint64_t impulsePeriodFrames = 0;
    std::string wavPath;  // resolved against the scenario directory
    bool loop = true;
};

// Audio shield (ES8388 + front end) between the jacks and the node, instead of ideal virtual converters.
// The capture source then represents the signal at the input jack (1.0 = sourcePeakVolts) and the output WAV the analog signal
// across the load on the output jack, scaled to the DAC full scale.
struct ShieldSpec {
    std::string inputMode = "line";  // line | instrument
    double sourcePeakVolts = 1.0;
    double loadOhms = 32.0;  // 0 = open
    float inputGainDb = 0.0f;    // codec PGA
    float outputVolumeDb = 0.0f; // headphone driver
    bool noise = true;
    uint32_t adcDelayFrames = 16;  // assumed until measured on the board
    uint32_t dacDelayFrames = 16;
};

// Scheduled change of the shield settings, applied between two audio blocks
struct ShieldEventSpec {
    double atSeconds = 0.0;
    std::string node;
    std::optional<std::string> inputMode;
    std::optional<float> inputGainDb;
    std::optional<float> outputVolumeDb;
    std::optional<bool> outputMuted;
};

struct DestinationSpec {
    std::string node;
    uint32_t sink = 0;
};

// Guitar processing chain (amp model + cabinet IR) applied to a local input before it enters the bus
struct ChainSpec {
    std::string modelPath;  // NAM model or FIR amp profile; empty leaves the amp stage disabled
    std::string irPath;     // cabinet impulse response WAV; empty leaves the cabinet stage disabled
    bool irNormalize = false;
    float inputTrimDb = 0.0f;
    float outputGainDb = 0.0f;
    bool hasGate = false;
    float gateThresholdDb = -60.0f;
};

// Local capture channel(s) entering the AudioBus, optionally published as an AoO stream
struct LocalInputSpec {
    uint32_t id = 0;
    std::string name;
    uint32_t channels = 1;
    uint32_t captureChannel = 0;
    bool monitor = true;
    float gainDb = 0.0f;
    float pan = 0.0f;
    bool muted = false;
    bool hasSend = false;
    uint32_t sendStream = 0;
    std::vector<DestinationSpec> destinations;
    bool hasChain = false;
    ChainSpec chain;
};

// Incoming AoO stream entering the AudioBus
struct ReceiveSpec {
    uint32_t sink = 0;
    uint32_t inputId = 0;
    std::string name;
    uint32_t channels = 1;
    float gainDb = 0.0f;
    float pan = 0.0f;
    bool muted = false;
};

struct NodeSpec {
    std::string name;
    network::Endpoint endpoint;
    double clockPpm = 0.0;        // sample clock deviation from 48 kHz
    double startOffsetMs = 0.0;   // boot phase of the audio clock
    double ntpOffsetMs = 0.0;     // wall-clock offset of this node
    // The node's clock (AoO stamps, packet times) runs from its sample clock, as on a board, instead of a shared NTP time
    bool sampleClock = false;
    bool clockSync = true;        // the relayed clock (NodeConfig::clockSync)
    domain::DeviceMode mode = domain::DeviceMode::Audio;
    bool hasMode = false;      // "mode" given explicitly (overrides the package's mode)
    std::string packageDir;    // configuration package directory; replaces local/receive when set
    CaptureSpec capture;
    bool hasShield = false;
    ShieldSpec shield;
    std::vector<LocalInputSpec> local;
    std::vector<ReceiveSpec> receive;
    float masterGainDb = 0.0f;
    bool limiter = true;
    std::string outputWav;  // file name inside the output directory; defaults to "<name>.wav"
    network::AooSessionConfig aoo;  // nodeId/sampleRate/blockFrames are filled in by the simulator
};

struct LinkSpec {
    std::string from;
    std::string to;
    sim::LinkConfig config;
};

// Scheduled change of a link (interruptions, degradation): either toggles it or replaces its config
struct NetworkEventSpec {
    double atSeconds = 0.0;
    std::string from;
    std::string to;
    bool bothDirections = true;
    std::optional<bool> up;
    std::optional<sim::LinkConfig> config;
};

struct CommandSpec {
    double atSeconds = 0.0;
    std::string node;
    domain::Command command;
};

struct ScenarioSpec {
    std::string name = "scenario";
    uint64_t seed = 1;
    double durationSeconds = 5.0;
    uint32_t sampleRate = 48000;
    uint32_t blockFrames = 64;
    double netTickUs = 1000.0;         // period of the network task's periodic send/resend wakeup
    double netTaskLatencyUs = 100.0;   // delay between a finished audio block and the network task running
    sim::LinkConfig defaultLink;
    std::vector<LinkSpec> links;
    std::vector<NetworkEventSpec> networkEvents;
    std::vector<CommandSpec> commands;
    std::vector<ShieldEventSpec> shieldEvents;
    std::vector<NodeSpec> nodes;
    std::string baseDir = ".";
};

// Parses and validates a scenario; `baseDir` resolves relative WAV paths
bool parseScenario(const std::string& jsonText, const std::string& baseDir, ScenarioSpec& out, std::string* error);
bool loadScenarioFile(const std::string& path, ScenarioSpec& out, std::string* error);

// Cross-reference checks (nodes, sinks, ids, channels)
bool validateScenario(const ScenarioSpec& spec, std::string* error);

}  // namespace jamzero::sim
