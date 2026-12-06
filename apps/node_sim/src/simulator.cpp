#include "jamzero/sim/simulator.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "jamzero/guitar/guitar_chain.hpp"
#include "jamzero/desktop/directory_file_source.hpp"
#include "jamzero/sim/shield_rig.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/guitar/neural_model.hpp"
#include "jamzero/metrics/json_writer.hpp"
#include "jamzero/metrics/report.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/wav.hpp"

namespace jamzero::sim {

namespace {

// Reference point of simulated wall-clock (NTP) time, in seconds
constexpr double kNtpBaseSeconds = 1000.0;

// Virtual time for trace/event stamps; cycles() reports host nanoseconds so processing cost can be measured
class SimClock final : public IClock {
public:
    explicit SimClock(const sim::VirtualScheduler& scheduler) : scheduler_(scheduler) {}
    uint64_t nowNs() const noexcept override { return scheduler_.nowNs(); }
    uint64_t cycles() const noexcept override {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }

private:
    const sim::VirtualScheduler& scheduler_;
};

// Reads a whole file into a string
bool readTextFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// Builds a prepared guitar chain with the scenario's model and IR installed
std::unique_ptr<guitar::GuitarChain> buildGuitarChain(const ChainSpec& spec, uint32_t sampleRate, uint32_t blockFrames,
                                                      std::string* error) {
    auto chain = std::make_unique<guitar::GuitarChain>();
    chain->prepare(sampleRate, blockFrames);

    guitar::GuitarPreset preset;
    preset.inputTrimDb = spec.inputTrimDb;
    preset.outputGainDb = spec.outputGainDb;
    preset.gateEnabled = spec.hasGate;
    preset.gate.thresholdDb = spec.gateThresholdDb;
    preset.ampEnabled = !spec.modelPath.empty();
    preset.cabEnabled = !spec.irPath.empty();
    chain->applyPreset(preset);

    std::string err;
    if (!spec.modelPath.empty()) {
        std::string json;
        if (!readTextFile(spec.modelPath, json)) {
            *error = "cannot read model " + spec.modelPath;
            return nullptr;
        }
        auto model = guitar::loadNeuralModel(json, &err);
        if (!model || !chain->installModel(std::move(model), &err)) {
            *error = spec.modelPath + ": " + err;
            return nullptr;
        }
    }
    if (!spec.irPath.empty()) {
        testkit::WavData ir;
        if (!testkit::readWav(spec.irPath, ir, &err) || ir.channelCount() < 1) {
            *error = spec.irPath + ": " + (err.empty() ? "no channels" : err);
            return nullptr;
        }
        if (!chain->installImpulseResponse(ir.channels[0].data(), ir.channels[0].size(), ir.sampleRate, &err,
                                           spec.irNormalize)) {
            *error = spec.irPath + ": " + err;
            return nullptr;
        }
    }
    return chain;
}

std::string hex64(uint64_t v) {
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

}  // namespace

struct Simulator::SimNode {
    NodeSpec spec;
    uint16_t id = 0;
    std::unique_ptr<SimClock> clock;
    std::unique_ptr<IAudioInput> input;
    std::unique_ptr<sim::CaptureOutput> output;
    std::unique_ptr<sim::ShieldRig> shield;                   // between the jacks (input/output above) and the node
    std::vector<std::unique_ptr<guitar::GuitarChain>> chains;  // chains of hand-built nodes (declared before the host)
    std::unique_ptr<node::NodeHost> host;                      // runs and swaps the node graphs
    std::unique_ptr<node::NodeController> controller;          // only for nodes configured by a package
    double blockNs = 0.0;
    uint64_t startNs = 0;
    uint64_t blocksRun = 0;

    node::AudioNode& current() const { return *host->current()->node; }
};

Simulator::Simulator(ScenarioSpec spec, size_t traceCapacity) : spec_(std::move(spec)), trace_(traceCapacity) {}

Simulator::~Simulator() = default;

double Simulator::nowSeconds() const { return static_cast<double>(scheduler_.nowNs()) * 1e-9; }

Simulator::SimNode& Simulator::find(const std::string& name) const {
    for (const auto& n : nodes_) {
        if (n->spec.name == name) return *n;
    }
    throw std::out_of_range("unknown node " + name);
}

node::AudioNode& Simulator::node(const std::string& name) { return find(name).current(); }

void Simulator::useLiveIo(const std::string& node, IAudioInput* input, IAudioOutput* output) { liveIo_[node] = {input, output}; }

void Simulator::service(const std::string& node) {
    SimNode& target = find(node);
    if (target.controller) target.controller->service();
}

domain::CommandStatus Simulator::submit(const std::string& node, const domain::Command& command) {
    SimNode& target = find(node);
    return target.controller ? target.controller->submit(command) : target.current().device().apply(command);
}

const sim::CaptureOutput& Simulator::output(const std::string& name) const { return *find(name).output; }

double Simulator::nodeSeconds(const SimNode& n, uint64_t trueNs) const {
    const double scale = n.spec.sampleClock ? 1.0 + n.spec.clockPpm * 1e-6 : 1.0;
    return kNtpBaseSeconds + static_cast<double>(trueNs) * 1e-9 * scale + n.spec.ntpOffsetMs * 1e-3;
}

uint64_t Simulator::blockTimeNs(const SimNode& n, uint64_t blockIndex) const {
    return n.startNs + static_cast<uint64_t>(static_cast<double>(blockIndex) * n.blockNs + 0.5);
}

bool Simulator::build(std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };
    if (built_) return true;
    if (!validateScenario(spec_, error)) return false;

    endNs_ = static_cast<uint64_t>(spec_.durationSeconds * 1e9);
    network_ = std::make_unique<sim::SimNetwork>(scheduler_, spec_.seed);
    network_->setDefaultLink(spec_.defaultLink);
    for (const auto& l : spec_.links) {
        const auto find_ep = [&](const std::string& name) {
            for (const auto& n : spec_.nodes) {
                if (n.name == name) return n.endpoint;
            }
            return network::Endpoint{};
        };
        network_->setLink(find_ep(l.from), find_ep(l.to), l.config);
    }

    const auto endpointOf = [&](const std::string& name) {
        for (const auto& n : spec_.nodes) {
            if (n.name == name) return n.endpoint;
        }
        return network::Endpoint{};
    };

    uint16_t nextId = 0;
    for (const auto& ns : spec_.nodes) {
        auto sn = std::make_unique<SimNode>();
        sn->spec = ns;
        sn->id = nextId++;
        sn->clock = std::make_unique<SimClock>(scheduler_);
        sn->blockNs = spec_.blockFrames * 1e9 / (spec_.sampleRate * (1.0 + ns.clockPpm * 1e-6));
        sn->startNs = static_cast<uint64_t>(ns.startOffsetMs * 1e6);

        // Virtual capture device, or the live one given to useLiveIo()
        const CaptureSpec& cap = ns.capture;
        const auto live = liveIo_.find(ns.name);
        IAudioInput* liveIn = live != liveIo_.end() ? live->second.input : nullptr;
        IAudioOutput* liveOut = live != liveIo_.end() ? live->second.output : nullptr;
        if (liveIn) {
            if (liveIn->channelCount() != cap.channels) {
                return fail(ns.name + ": live input has " + std::to_string(liveIn->channelCount()) + " channels, the capture has " +
                            std::to_string(cap.channels));
            }
        } else if (cap.type == "sine") {
            sn->input = std::make_unique<sim::SineInput>(cap.channels, cap.frequencyHz, cap.amplitude, spec_.sampleRate);
        } else if (cap.type == "impulse") {
            sn->input = std::make_unique<sim::ImpulseInput>(cap.channels, cap.impulsePeriodFrames,
                                                             static_cast<float>(cap.amplitude));
        } else if (cap.type == "wav") {
            testkit::WavData wav;
            std::string werr;
            if (!testkit::readWav(cap.wavPath, wav, &werr)) return fail(ns.name + ": " + werr);
            if (wav.sampleRate != spec_.sampleRate) {
                return fail(ns.name + ": " + cap.wavPath + " has sample rate " + std::to_string(wav.sampleRate) +
                            ", expected " + std::to_string(spec_.sampleRate));
            }
            sn->input = std::make_unique<sim::WavInput>(std::move(wav), cap.channels, cap.loop);
        } else {
            sn->input = std::make_unique<sim::SilenceInput>(cap.channels);
        }

        // A live output replaces the recording, which then stays empty
        const size_t recordFrames =
            static_cast<size_t>(spec_.durationSeconds * spec_.sampleRate * (1.0 + std::abs(ns.clockPpm) * 1e-6)) +
            4u * spec_.blockFrames;
        const size_t maxFrames = liveOut ? 0 : recordFrames;
        sn->output = std::make_unique<sim::CaptureOutput>(2, maxFrames);

        // The node talks to ideal virtual converters, or to the audio shield model whose jacks are those converters
        IAudioInput* source = liveIn ? liveIn : sn->input.get();
        IAudioInput* deviceIn = source;
        IAudioOutput* deviceOut = liveOut ? liveOut : static_cast<IAudioOutput*>(sn->output.get());
        if (ns.hasShield) {
            sim::ShieldRigConfig rc;
            rc.board.sampleRate = spec_.sampleRate;
            rc.board.blockFrames = spec_.blockFrames;
            rc.board.seed = spec_.seed * 1000 + sn->id;
            rc.board.sourcePeakVolts = ns.shield.sourcePeakVolts;
            rc.board.loadOhms = ns.shield.loadOhms;
            rc.board.jackChannels = cap.channels;
            rc.board.noise = ns.shield.noise;
            rc.board.adcDelayFrames = ns.shield.adcDelayFrames;
            rc.board.dacDelayFrames = ns.shield.dacDelayFrames;
            rc.shield.inputMode = ns.shield.inputMode == "instrument" ? device::InputMode::Instrument : device::InputMode::Line;
            rc.shield.codec.adcPgaDb = ns.shield.inputGainDb;
            rc.shield.codec.outputVolumeDb = ns.shield.outputVolumeDb;
            sn->shield = std::make_unique<sim::ShieldRig>(rc, *source, deviceOut);
            std::string serr;
            if (!sn->shield->begin(&serr)) return fail(ns.name + ": " + serr);
            deviceIn = &sn->shield->input();
            deviceOut = &sn->shield->output();
        }

        sn->host = std::make_unique<node::NodeHost>(*deviceOut, spec_.blockFrames);
        const uint64_t deadlineTicks = static_cast<uint64_t>(spec_.blockFrames * 1e9 / spec_.sampleRate);
        std::string nerr;

        if (!ns.packageDir.empty()) {
            // Configuration package on the (virtual) SD card decides the graph, presets and rooms
            node::ControllerSettings settings;
            settings.nodeId = sn->id;
            settings.costUnit = "host_ns";
            settings.deadlineTicks = deadlineTicks;
            settings.overrideMode = ns.hasMode;
            settings.mode = ns.mode;
            settings.roomPort = ns.endpoint.port;
            settings.instanceId = 1000u + sn->id;  // deterministic: the first node is the clock reference
            settings.adaptiveLatency = false;      // measured on the computer's clock: not deterministic
            sn->controller = std::make_unique<node::NodeController>(*sn->host, *deviceIn, network_->transport(ns.endpoint),
                                                                    *sn->clock, settings, &trace_);
            if (!sn->controller->importPackage(std::make_shared<desktop::DirectoryFileSource>(ns.packageDir), &nerr)) {
                return fail(ns.name + ": package " + ns.packageDir + ": " + nerr);
            }
        } else {
            // Node configuration derived from the scenario
            node::NodeConfig cfg;
            cfg.nodeId = sn->id;
            cfg.name = ns.name;
            cfg.mode = ns.mode;
            cfg.sampleRate = spec_.sampleRate;
            cfg.blockFrames = spec_.blockFrames;
            cfg.captureChannels = deviceIn->channelCount();
            cfg.aoo = ns.aoo;
            cfg.costUnit = "host_ns";
            cfg.deadlineTicks = deadlineTicks;
            cfg.clockSync = ns.clockSync;
            cfg.clockInstance = 1000u + sn->id;
            cfg.routing.masterGainDb = ns.masterGainDb;
            cfg.routing.limiterEnabled = ns.limiter;

            for (const auto& l : ns.local) {
                audiobus::InputSpec in;
                in.id = l.id;
                in.name = l.name;
                in.origin = audiobus::InputOrigin::Local;
                in.channels = l.channels;
                in.gainDb = l.gainDb;
                in.pan = l.pan;
                in.muted = l.muted;
                in.monitor = l.monitor;
                in.sendToNetwork = l.hasSend;
                cfg.routing.inputs.push_back(in);
                cfg.localInputs.push_back({l.id, l.captureChannel});
                if (cfg.inputTrimStream == 0) cfg.inputTrimStream = l.id;
                if (l.hasSend) {
                    node::SendStreamConfig ss;
                    ss.busInputId = l.id;
                    ss.aooStreamId = l.sendStream;
                    for (const auto& d : l.destinations) ss.destinations.push_back({endpointOf(d.node), d.sink});
                    cfg.sendStreams.push_back(std::move(ss));
                }
            }
            for (const auto& r : ns.receive) {
                audiobus::InputSpec in;
                in.id = r.inputId;
                in.name = r.name;
                in.origin = audiobus::InputOrigin::Network;
                in.channels = r.channels;
                in.gainDb = r.gainDb;
                in.pan = r.pan;
                in.muted = r.muted;
                cfg.routing.inputs.push_back(in);
                cfg.receiveStreams.push_back({r.sink, r.channels, r.inputId});
            }

            auto instance = std::make_shared<node::NodeInstance>();
            instance->mode = ns.mode;
            instance->node = std::make_unique<node::AudioNode>(std::move(cfg), network_->transport(ns.endpoint), *deviceIn,
                                                               sn->host->output(), *sn->clock, &trace_);
            if (!instance->node->prepare(&nerr)) return fail(ns.name + ": " + nerr);

            for (const auto& l : ns.local) {
                if (!l.hasChain) continue;
                auto chain = buildGuitarChain(l.chain, spec_.sampleRate, spec_.blockFrames, &nerr);
                if (!chain) return fail(ns.name + ": guitar chain: " + nerr);
                if (!instance->node->bus().swapInputProcessor(l.id, chain.get())) return fail(ns.name + ": cannot attach chain");
                sn->chains.push_back(std::move(chain));
            }
            sn->host->activate(instance);
        }

        node::NodeHost* hostPtr = sn->host.get();
        SimNode* nodePtr = sn.get();
        network_->attach(ns.endpoint, [this, hostPtr, nodePtr](const uint8_t* data, uint32_t size, const network::Endpoint& from) {
            hostPtr->onPacket(data, size, from, network::AooSession::ntpFromSeconds(nodeSeconds(*nodePtr, scheduler_.nowNs())));
        });
        nodes_.push_back(std::move(sn));
    }

    for (auto& n : nodes_) {
        // Packaged nodes start inside the controller; hand-built nodes start here
        if (!n->controller && !n->current().start()) return fail(n->spec.name + ": failed to start");
        scheduleBlock(*n, 0);
        scheduleNetTick(*n, 0);
    }
    scheduleExternalEvents();
    built_ = true;
    return true;
}

void Simulator::scheduleBlock(SimNode& n, uint64_t blockIndex) {
    const uint64_t at = blockTimeNs(n, blockIndex);
    if (at > endNs_) return;
    scheduler_.schedule(at, [this, &n, blockIndex] {
        n.host->processAudioBlock();
        ++n.blocksRun;
        // The service thread (card player, tuner), once per block here unless the caller runs it on its own thread
        if (n.controller && !playerServiceExternal_) n.controller->service();
        if (blockIndex % 256 == 255) n.host->collectRetired();

        // The network task wakes up shortly after the audio task has queued the block
        const uint64_t ntp = network::AooSession::ntpFromSeconds(nodeSeconds(n, blockTimeNs(n, blockIndex)));
        const uint64_t pumpAt = scheduler_.nowNs() + static_cast<uint64_t>(spec_.netTaskLatencyUs * 1e3);
        scheduler_.schedule(pumpAt, [&n, ntp] {
            n.host->networkPump(ntp);
            n.host->networkSend();
        });
        scheduleBlock(n, blockIndex + 1);
    });
}

void Simulator::scheduleNetTick(SimNode& n, uint64_t tick) {
    const uint64_t at = n.startNs + static_cast<uint64_t>(static_cast<double>(tick) * spec_.netTickUs * 1e3);
    if (at > endNs_) return;
    scheduler_.schedule(at, [this, &n, tick] {
        n.host->networkSend();
        scheduleNetTick(n, tick + 1);
    });
}

void Simulator::scheduleExternalEvents() {
    if (eventsScheduled_) return;
    eventsScheduled_ = true;

    for (const auto& ev : spec_.networkEvents) {
        scheduler_.schedule(static_cast<uint64_t>(ev.atSeconds * 1e9), [this, ev] {
            const network::Endpoint a = find(ev.from).spec.endpoint;
            const network::Endpoint b = find(ev.to).spec.endpoint;
            const auto apply = [&](const network::Endpoint& x, const network::Endpoint& y) {
                if (ev.config) network_->setLink(x, y, *ev.config);
                if (ev.up) network_->setLinkUp(x, y, *ev.up);
            };
            apply(a, b);
            if (ev.bothDirections) apply(b, a);
        });
    }

    for (const auto& ev : spec_.shieldEvents) {
        scheduler_.schedule(static_cast<uint64_t>(ev.atSeconds * 1e9), [this, ev] {
            device::AudioShield& shield = find(ev.node).shield->shield();
            if (ev.inputMode) shield.setInputMode(*ev.inputMode == "instrument" ? device::InputMode::Instrument : device::InputMode::Line);
            if (ev.inputGainDb) shield.setInputGainDb(*ev.inputGainDb);
            if (ev.outputVolumeDb) shield.setOutputVolumeDb(*ev.outputVolumeDb);
            if (ev.outputMuted) shield.setOutputMuted(*ev.outputMuted);
        });
    }

    commandResults_.reserve(spec_.commands.size());
    for (const auto& cs : spec_.commands) {
        scheduler_.schedule(static_cast<uint64_t>(cs.atSeconds * 1e9), [this, cs] {
            const auto status = submit(cs.node, cs.command);
            commandResults_.push_back(
                {cs.atSeconds, cs.node, domain::commandTypeName(cs.command.type), domain::commandStatusName(status)});
        });
    }
}

void Simulator::run() {
    if (!built_) return;
    scheduler_.runUntil(endNs_);
    for (auto& n : nodes_) {
        n->host->collectRetired();
        n->current().stop();
    }
}

void Simulator::runFor(double seconds) {
    if (!built_) return;
    scheduler_.runUntil(scheduler_.nowNs() + static_cast<uint64_t>(seconds * 1e9));
}

uint64_t Simulator::outputHash(const std::string& name) const {
    const sim::CaptureOutput& out = output(name);
    const testkit::WavData wav = out.toWav(spec_.sampleRate);
    uint64_t h = 0;
    for (const auto& ch : wav.channels) h = h * 1099511628211ull ^ testkit::hashSignal(ch);
    return h;
}

std::string Simulator::summaryJson() const {
    using metrics::JsonWriter;
    JsonWriter w;
    w.beginObject();
    w.key("scenario").value(spec_.name);
    w.key("seed").value(spec_.seed);
    w.key("duration_s").value(spec_.durationSeconds);
    w.key("sample_rate").value(spec_.sampleRate);
    w.key("block_frames").value(spec_.blockFrames);
    w.key("data_origin").beginObject();
    w.key("audio_and_network_behavior").value("simulated");
    w.key("audio_process_cost").value("host_measured (this machine, not representative of ESP32-P4)");
    w.endObject();

    w.key("nodes").beginArray();
    for (const auto& n : nodes_) {
        const auto& out = *n->output;
        w.beginObject();
        w.key("name").value(n->spec.name);
        w.key("address").value(n->spec.endpoint.toString());
        w.key("clock_ppm").value(n->spec.clockPpm);
        w.key("output_wav").value(n->spec.outputWav);
        w.key("output_frames").value(static_cast<uint64_t>(out.frames()));
        w.key("output_dropped_frames").value(out.droppedFrames());
        w.key("output_hash").value(hex64(outputHash(n->spec.name)));
        w.key("audio_blocks").value(n->blocksRun);
        w.key("mode").value(domain::deviceModeName(n->host->current()->mode));
        if (n->shield) {
            const sim::ShieldBoard& board = n->shield->board();
            const sim::Es8388Events& ev = board.codec().events();
            const sim::ShieldStats& st = board.stats();
            const device::I2sStats io = board.i2s_const().stats();
            w.key("shield").beginObject();
            w.key("input_mode").value(n->shield->shield().inputMode() == device::InputMode::Instrument ? "instrument" : "line");
            w.key("latency_frames").value(board.latencyFrames());
            w.key("latency_ms").value(board.latencyFrames() * 1000.0 / spec_.sampleRate);
            w.key("codec_delay_is_assumed").value(true);
            w.key("adc_clipped_frames").value(st.adcClippedFrames);
            w.key("driver_clipped_frames").value(st.driverClippedFrames);
            w.key("dac_input_clipped_samples").value(n->shield->device().conversionStats().clippedSamples);
            w.key("line_mode_switches").value(st.lineModeSwitches);
            w.key("audible_mode_steps").value(st.audibleModeSteps);
            w.key("sequence_violations").value(ev.sequenceViolations);
            w.key("input_clicks").value(ev.inputClicks);
            w.key("output_clicks").value(ev.outputClicks);
            w.key("input_unsettled").value(ev.inputUnsettled);
            w.key("i2s_frames_read").value(io.framesRead);
            w.key("i2s_frames_written").value(io.framesWritten);
            w.endObject();
        }
        if (n->controller) {
            const node::ControllerStats cs = n->controller->stats();
            w.key("package").beginObject();
            w.key("path").value(n->spec.packageDir);
            w.key("room").value(n->controller->room());
            w.key("imports").value(cs.imports);
            w.key("mode_changes").value(cs.modeChanges);
            w.key("room_changes").value(cs.roomChanges);
            w.key("preset_changes").value(cs.presetChanges);
            w.key("failed_commands").value(cs.failedCommands);
            w.endObject();
        }
        w.endObject();
    }
    w.endArray();

    const auto endpointName = [&](const network::Endpoint& ep) {
        for (const auto& n : nodes_) {
            if (n->spec.endpoint == ep) return n->spec.name;
        }
        return ep.toString();
    };
    const auto writeStats = [&](const sim::LinkStats& s) {
        w.key("sent").value(s.sent);
        w.key("delivered").value(s.delivered);
        w.key("bytes_delivered").value(s.bytesDelivered);
        w.key("lost_random").value(s.lostRandom);
        w.key("lost_burst").value(s.lostBurst);
        w.key("lost_queue").value(s.lostQueue);
        w.key("lost_link_down").value(s.lostLinkDown);
        w.key("lost_no_receiver").value(s.lostNoReceiver);
        w.key("duplicated").value(s.duplicated);
        w.key("reordered").value(s.reordered);
    };
    w.key("network").beginObject();
    w.key("totals").beginObject();
    writeStats(network_->totals());
    w.endObject();
    w.key("links").beginArray();
    for (const auto& [from, to, stats] : network_->allLinkStats()) {
        w.beginObject();
        w.key("from").value(endpointName(from));
        w.key("to").value(endpointName(to));
        writeStats(stats);
        w.endObject();
    }
    w.endArray();
    w.endObject();

    w.key("commands").beginArray();
    for (const auto& c : commandResults_) {
        w.beginObject();
        w.key("at_s").value(c.atSeconds);
        w.key("node").value(c.node);
        w.key("command").value(c.command);
        w.key("status").value(c.status);
        w.endObject();
    }
    w.endArray();
    w.key("trace_events_dropped").value(trace_.dropped());
    w.endObject();
    return w.str();
}

bool Simulator::writeOutputs(const std::string& directory, bool writeTrace, std::string* error) const {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec) {
        if (error) *error = "cannot create " + directory + ": " + ec.message();
        return false;
    }
    const auto writeText = [&](const std::string& name, const std::string& text) {
        std::ofstream f(directory + "/" + name, std::ios::trunc);
        f << text;
        return static_cast<bool>(f);
    };

    metrics::NodeNames names;
    for (const auto& n : nodes_) {
        std::string werr;
        if (!testkit::writeWav(directory + "/" + n->spec.outputWav, n->output->toWav(spec_.sampleRate),
                               testkit::WavFormat::Pcm24, &werr)) {
            if (error) *error = werr;
            return false;
        }
        const metrics::Report report = n->current().buildReport(metrics::DataOrigin::Simulated, metrics::DataOrigin::HostMeasured);
        if (!writeText(n->spec.name + ".report.json", report.toJson()) ||
            !writeText(n->spec.name + ".report.csv", report.toCsv())) {
            if (error) *error = "cannot write report for " + n->spec.name;
            return false;
        }
        names[n->id] = n->spec.name;
    }
    if (writeTrace && !writeText("trace.json", metrics::traceToChromeJson(trace_, names))) {
        if (error) *error = "cannot write trace.json";
        return false;
    }
    if (!writeText("summary.json", summaryJson())) {
        if (error) *error = "cannot write summary.json";
        return false;
    }
    return true;
}

}  // namespace jamzero::sim
