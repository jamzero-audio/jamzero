#include "jamzero/sim/scenario.hpp"

#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace jamzero::sim {

using json = nlohmann::json;

namespace {

struct ScenarioError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(const std::string& path, const std::string& msg) { throw ScenarioError(path + ": " + msg); }

// Rejects keys that are not part of the schema so typos do not silently change a scenario
void checkKeys(const json& j, const std::string& path, const std::set<std::string>& allowed) {
    if (!j.is_object()) fail(path, "expected an object");
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (allowed.count(it.key()) == 0) fail(path, "unknown key '" + it.key() + "'");
    }
}

template <typename T>
T get(const json& j, const std::string& path, const char* key, T def) {
    const auto it = j.find(key);
    if (it == j.end()) return def;
    try {
        return it->get<T>();
    } catch (const json::exception&) {
        fail(path + "." + key, "wrong type");
    }
}

template <typename T>
T require(const json& j, const std::string& path, const char* key) {
    if (!j.contains(key)) fail(path, std::string("missing required key '") + key + "'");
    return get<T>(j, path, key, T{});
}

const std::set<std::string> kLinkKeys = {"base_delay_ms", "jitter_ms", "loss", "burst_start_probability",
                                         "burst_mean_length", "duplicate_rate", "reorder_rate",
                                         "reorder_extra_delay_ms", "bandwidth_kbps", "queue_limit_bytes", "up"};

sim::LinkConfig parseLink(const json& j, const std::string& path, std::set<std::string> extra = {}) {
    std::set<std::string> allowed = kLinkKeys;
    allowed.insert(extra.begin(), extra.end());
    checkKeys(j, path, allowed);
    sim::LinkConfig c;
    c.baseDelayMs = get<double>(j, path, "base_delay_ms", c.baseDelayMs);
    c.jitterMs = get<double>(j, path, "jitter_ms", c.jitterMs);
    c.lossRate = get<double>(j, path, "loss", c.lossRate);
    c.burstStartProbability = get<double>(j, path, "burst_start_probability", c.burstStartProbability);
    c.burstMeanLength = get<double>(j, path, "burst_mean_length", c.burstMeanLength);
    c.duplicateRate = get<double>(j, path, "duplicate_rate", c.duplicateRate);
    c.reorderRate = get<double>(j, path, "reorder_rate", c.reorderRate);
    c.reorderExtraDelayMs = get<double>(j, path, "reorder_extra_delay_ms", c.reorderExtraDelayMs);
    c.bandwidthKbps = get<double>(j, path, "bandwidth_kbps", c.bandwidthKbps);
    c.queueLimitBytes = get<uint32_t>(j, path, "queue_limit_bytes", c.queueLimitBytes);
    c.up = get<bool>(j, path, "up", c.up);
    for (const double p : {c.lossRate, c.burstStartProbability, c.duplicateRate, c.reorderRate}) {
        if (p < 0.0 || p > 1.0) fail(path, "probabilities must be within [0, 1]");
    }
    if (c.baseDelayMs < 0 || c.jitterMs < 0 || c.bandwidthKbps < 0) fail(path, "negative delay or bandwidth");
    return c;
}

network::Endpoint parseAddress(const std::string& text, const std::string& path) {
    unsigned a, b, c, d, port;
    char tail;
    if (std::sscanf(text.c_str(), "%u.%u.%u.%u:%u%c", &a, &b, &c, &d, &port, &tail) != 5 || a > 255 || b > 255 ||
        c > 255 || d > 255 || port == 0 || port > 65535) {
        fail(path, "expected \"a.b.c.d:port\"");
    }
    return network::Endpoint::make(uint8_t(a), uint8_t(b), uint8_t(c), uint8_t(d), uint16_t(port));
}

CaptureSpec parseCapture(const json& j, const std::string& path, const std::string& baseDir) {
    checkKeys(j, path, {"type", "channels", "frequency_hz", "amplitude", "period_frames", "path", "loop"});
    CaptureSpec c;
    c.type = get<std::string>(j, path, "type", c.type);
    c.channels = get<uint32_t>(j, path, "channels", c.channels);
    c.frequencyHz = get<double>(j, path, "frequency_hz", c.frequencyHz);
    c.amplitude = get<double>(j, path, "amplitude", c.amplitude);
    c.impulsePeriodFrames = get<uint64_t>(j, path, "period_frames", c.impulsePeriodFrames);
    c.loop = get<bool>(j, path, "loop", c.loop);
    const std::string p = get<std::string>(j, path, "path", "");
    if (!p.empty()) c.wavPath = (p[0] == '/') ? p : baseDir + "/" + p;
    if (c.type != "silence" && c.type != "sine" && c.type != "impulse" && c.type != "wav") {
        fail(path + ".type", "unknown capture type '" + c.type + "'");
    }
    if (c.type == "wav" && c.wavPath.empty()) fail(path, "wav capture requires 'path'");
    if (c.channels < 1 || c.channels > 8) fail(path + ".channels", "must be within [1, 8]");
    return c;
}

ShieldSpec parseShield(const json& j, const std::string& path) {
    checkKeys(j, path, {"input_mode", "source_peak_volts", "load_ohms", "input_gain_db", "output_volume_db", "noise",
                        "adc_delay_frames", "dac_delay_frames"});
    ShieldSpec c;
    c.inputMode = get<std::string>(j, path, "input_mode", c.inputMode);
    c.sourcePeakVolts = get<double>(j, path, "source_peak_volts", c.sourcePeakVolts);
    c.loadOhms = get<double>(j, path, "load_ohms", c.loadOhms);
    c.inputGainDb = get<float>(j, path, "input_gain_db", c.inputGainDb);
    c.outputVolumeDb = get<float>(j, path, "output_volume_db", c.outputVolumeDb);
    c.noise = get<bool>(j, path, "noise", c.noise);
    c.adcDelayFrames = get<uint32_t>(j, path, "adc_delay_frames", c.adcDelayFrames);
    c.dacDelayFrames = get<uint32_t>(j, path, "dac_delay_frames", c.dacDelayFrames);
    if (c.inputMode != "line" && c.inputMode != "instrument") fail(path + ".input_mode", "expected line or instrument");
    if (c.sourcePeakVolts <= 0.0 || c.sourcePeakVolts > 20.0) fail(path + ".source_peak_volts", "must be within (0, 20]");
    if (c.loadOhms < 0.0) fail(path + ".load_ohms", "must not be negative");
    if (c.inputGainDb < 0.0f || c.inputGainDb > 24.0f) fail(path + ".input_gain_db", "must be within [0, 24]");
    if (c.outputVolumeDb < -45.0f || c.outputVolumeDb > 4.5f) fail(path + ".output_volume_db", "must be within [-45, 4.5]");
    if (c.adcDelayFrames > 1024 || c.dacDelayFrames > 1024) fail(path, "codec delays must not exceed 1024 frames");
    return c;
}

ChainSpec parseChain(const json& j, const std::string& path, const std::string& baseDir) {
    checkKeys(j, path, {"model", "ir", "ir_normalize", "trim_db", "output_gain_db", "gate_db"});
    ChainSpec c;
    const auto resolve = [&](const char* key) {
        const std::string p = get<std::string>(j, path, key, "");
        return p.empty() || p[0] == '/' ? p : baseDir + "/" + p;
    };
    c.modelPath = resolve("model");
    c.irPath = resolve("ir");
    c.irNormalize = get<bool>(j, path, "ir_normalize", c.irNormalize);
    c.inputTrimDb = get<float>(j, path, "trim_db", c.inputTrimDb);
    c.outputGainDb = get<float>(j, path, "output_gain_db", c.outputGainDb);
    if (j.contains("gate_db")) {
        c.hasGate = true;
        c.gateThresholdDb = get<float>(j, path, "gate_db", c.gateThresholdDb);
    }
    if (c.modelPath.empty() && c.irPath.empty()) fail(path, "chain needs a 'model' and/or an 'ir'");
    return c;
}

LocalInputSpec parseLocal(const json& j, const std::string& path, const std::string& baseDir) {
    checkKeys(j, path, {"id", "name", "channels", "capture_channel", "monitor", "gain_db", "pan", "muted", "send", "chain"});
    LocalInputSpec l;
    l.id = require<uint32_t>(j, path, "id");
    l.name = get<std::string>(j, path, "name", "local" + std::to_string(l.id));
    l.channels = get<uint32_t>(j, path, "channels", l.channels);
    l.captureChannel = get<uint32_t>(j, path, "capture_channel", l.captureChannel);
    l.monitor = get<bool>(j, path, "monitor", l.monitor);
    l.gainDb = get<float>(j, path, "gain_db", l.gainDb);
    l.pan = get<float>(j, path, "pan", l.pan);
    l.muted = get<bool>(j, path, "muted", l.muted);
    if (j.contains("chain")) {
        l.hasChain = true;
        l.chain = parseChain(j["chain"], path + ".chain", baseDir);
    }
    if (j.contains("send")) {
        const json& s = j["send"];
        const std::string sp = path + ".send";
        checkKeys(s, sp, {"stream", "to"});
        l.hasSend = true;
        l.sendStream = require<uint32_t>(s, sp, "stream");
        if (s.contains("to")) {
            if (!s["to"].is_array()) fail(sp + ".to", "expected an array");
            for (size_t i = 0; i < s["to"].size(); ++i) {
                const std::string dp = sp + ".to[" + std::to_string(i) + "]";
                checkKeys(s["to"][i], dp, {"node", "sink"});
                l.destinations.push_back({require<std::string>(s["to"][i], dp, "node"),
                                          require<uint32_t>(s["to"][i], dp, "sink")});
            }
        }
    }
    return l;
}

ReceiveSpec parseReceive(const json& j, const std::string& path) {
    checkKeys(j, path, {"sink", "input_id", "name", "channels", "gain_db", "pan", "muted"});
    ReceiveSpec r;
    r.sink = require<uint32_t>(j, path, "sink");
    r.inputId = require<uint32_t>(j, path, "input_id");
    r.name = get<std::string>(j, path, "name", "remote" + std::to_string(r.inputId));
    r.channels = get<uint32_t>(j, path, "channels", r.channels);
    r.gainDb = get<float>(j, path, "gain_db", r.gainDb);
    r.pan = get<float>(j, path, "pan", r.pan);
    r.muted = get<bool>(j, path, "muted", r.muted);
    return r;
}

void parseAoo(const json& j, const std::string& path, network::AooSessionConfig& c) {
    checkKeys(j, path, {"latency_ms", "dynamic_resampling", "resend", "resend_buffer_ms", "packet_size",
                        "bit_depth", "tx_ring_blocks", "rx_ring_blocks", "rx_prefill_blocks"});
    c.sinkLatencySeconds = get<double>(j, path, "latency_ms", c.sinkLatencySeconds * 1000.0) / 1000.0;
    c.dynamicResampling = get<bool>(j, path, "dynamic_resampling", c.dynamicResampling);
    c.resendEnabled = get<bool>(j, path, "resend", c.resendEnabled);
    c.resendBufferSeconds = get<double>(j, path, "resend_buffer_ms", c.resendBufferSeconds * 1000.0) / 1000.0;
    c.packetSizeBytes = get<uint32_t>(j, path, "packet_size", c.packetSizeBytes);
    c.txRingBlocks = get<uint32_t>(j, path, "tx_ring_blocks", c.txRingBlocks);
    c.rxRingBlocks = get<uint32_t>(j, path, "rx_ring_blocks", c.rxRingBlocks);
    c.rxPrefillBlocks = get<uint32_t>(j, path, "rx_prefill_blocks", c.rxPrefillBlocks);
    const std::string depth = get<std::string>(j, path, "bit_depth", "");
    if (depth == "int16") c.bitDepth = network::PcmBitDepth::Int16;
    else if (depth == "int24") c.bitDepth = network::PcmBitDepth::Int24;
    else if (depth == "float32") c.bitDepth = network::PcmBitDepth::Float32;
    else if (!depth.empty()) fail(path + ".bit_depth", "expected int16, int24 or float32");
}

NodeSpec parseNode(const json& j, const std::string& path, const std::string& baseDir) {
    checkKeys(j, path, {"name", "address", "clock_ppm", "start_offset_ms", "ntp_offset_ms", "sample_clock", "clock_sync", "mode", "capture",
                        "local", "receive", "master_gain_db", "limiter", "output_wav", "aoo", "package", "shield"});
    NodeSpec n;
    n.name = require<std::string>(j, path, "name");
    n.endpoint = parseAddress(require<std::string>(j, path, "address"), path + ".address");
    n.clockPpm = get<double>(j, path, "clock_ppm", n.clockPpm);
    n.startOffsetMs = get<double>(j, path, "start_offset_ms", n.startOffsetMs);
    n.ntpOffsetMs = get<double>(j, path, "ntp_offset_ms", n.ntpOffsetMs);
    n.sampleClock = get<bool>(j, path, "sample_clock", n.sampleClock);
    n.clockSync = get<bool>(j, path, "clock_sync", n.clockSync);
    n.masterGainDb = get<float>(j, path, "master_gain_db", n.masterGainDb);
    n.limiter = get<bool>(j, path, "limiter", n.limiter);
    n.outputWav = get<std::string>(j, path, "output_wav", n.name + ".wav");

    const std::string mode = get<std::string>(j, path, "mode", "audio");
    if (!domain::parseDeviceMode(mode.c_str(), n.mode)) fail(path + ".mode", "unknown mode '" + mode + "'");
    n.hasMode = j.contains("mode");
    const std::string package = get<std::string>(j, path, "package", "");
    if (!package.empty()) n.packageDir = package[0] == '/' ? package : baseDir + "/" + package;

    if (j.contains("capture")) n.capture = parseCapture(j["capture"], path + ".capture", baseDir);
    if (j.contains("shield")) {
        n.hasShield = true;
        n.shield = parseShield(j["shield"], path + ".shield");
    }
    if (j.contains("local")) {
        for (size_t i = 0; i < j["local"].size(); ++i) {
            n.local.push_back(parseLocal(j["local"][i], path + ".local[" + std::to_string(i) + "]", baseDir));
        }
    }
    if (j.contains("receive")) {
        for (size_t i = 0; i < j["receive"].size(); ++i) {
            n.receive.push_back(parseReceive(j["receive"][i], path + ".receive[" + std::to_string(i) + "]"));
        }
    }
    if (j.contains("aoo")) parseAoo(j["aoo"], path + ".aoo", n.aoo);
    return n;
}

domain::Command parseCommand(const json& j, const std::string& path) {
    const std::string type = require<std::string>(j, path, "type");
    if (type == "change_mode") {
        domain::DeviceMode mode;
        const std::string m = require<std::string>(j, path, "mode");
        if (!domain::parseDeviceMode(m.c_str(), mode)) fail(path + ".mode", "unknown mode '" + m + "'");
        return domain::Command::changeMode(mode);
    }
    if (type == "select_preset") return domain::Command::selectPreset(require<int32_t>(j, path, "index"));
    if (type == "select_room") return domain::Command::selectRoom(require<int32_t>(j, path, "index"));
    if (type == "set_volume") return domain::Command::setVolume(require<float>(j, path, "value"));
    if (type == "set_gain") return domain::Command::setGain(require<float>(j, path, "value"));
    if (type == "set_mute") return domain::Command::setMute(require<bool>(j, path, "muted"));
    if (type == "set_stream_gain") {
        return domain::Command::setStreamGain(require<uint32_t>(j, path, "stream"), require<float>(j, path, "value"));
    }
    if (type == "set_stream_mute") {
        return domain::Command::setStreamMute(require<uint32_t>(j, path, "stream"), require<bool>(j, path, "muted"));
    }
    fail(path + ".type", "unknown command type '" + type + "'");
}

}  // namespace

bool parseScenario(const std::string& jsonText, const std::string& baseDir, ScenarioSpec& out, std::string* error) {
    try {
        const json j = json::parse(jsonText);
        const std::string root = "scenario";
        checkKeys(j, root, {"schema_version", "name", "seed", "duration_s", "sample_rate", "block_frames", "net_tick_us",
                            "net_task_latency_us", "default_link", "links", "network_events", "commands", "shield_events", "nodes"});
        if (get<int>(j, root, "schema_version", 0) != 1) fail(root + ".schema_version", "unsupported (expected 1)");

        ScenarioSpec s;
        s.baseDir = baseDir;
        s.name = get<std::string>(j, root, "name", s.name);
        s.seed = get<uint64_t>(j, root, "seed", s.seed);
        s.durationSeconds = get<double>(j, root, "duration_s", s.durationSeconds);
        s.sampleRate = get<uint32_t>(j, root, "sample_rate", s.sampleRate);
        s.blockFrames = get<uint32_t>(j, root, "block_frames", s.blockFrames);
        s.netTickUs = get<double>(j, root, "net_tick_us", s.netTickUs);
        s.netTaskLatencyUs = get<double>(j, root, "net_task_latency_us", s.netTaskLatencyUs);
        if (j.contains("default_link")) s.defaultLink = parseLink(j["default_link"], root + ".default_link");

        if (j.contains("links")) {
            for (size_t i = 0; i < j["links"].size(); ++i) {
                const std::string p = root + ".links[" + std::to_string(i) + "]";
                LinkSpec l;
                l.from = require<std::string>(j["links"][i], p, "from");
                l.to = require<std::string>(j["links"][i], p, "to");
                l.config = parseLink(j["links"][i], p, {"from", "to", "both_directions"});
                s.links.push_back(l);
                if (get<bool>(j["links"][i], p, "both_directions", true)) {
                    s.links.push_back(LinkSpec{l.to, l.from, l.config});
                }
            }
        }
        if (j.contains("network_events")) {
            for (size_t i = 0; i < j["network_events"].size(); ++i) {
                const std::string p = root + ".network_events[" + std::to_string(i) + "]";
                const json& e = j["network_events"][i];
                checkKeys(e, p, {"at_s", "from", "to", "both_directions", "up", "link"});
                NetworkEventSpec ev;
                ev.atSeconds = require<double>(e, p, "at_s");
                ev.from = require<std::string>(e, p, "from");
                ev.to = require<std::string>(e, p, "to");
                ev.bothDirections = get<bool>(e, p, "both_directions", true);
                if (e.contains("up")) ev.up = get<bool>(e, p, "up", true);
                if (e.contains("link")) ev.config = parseLink(e["link"], p + ".link");
                if (!ev.up && !ev.config) fail(p, "needs 'up' or 'link'");
                s.networkEvents.push_back(ev);
            }
        }
        if (j.contains("commands")) {
            for (size_t i = 0; i < j["commands"].size(); ++i) {
                const std::string p = root + ".commands[" + std::to_string(i) + "]";
                const json& c = j["commands"][i];
                checkKeys(c, p, {"at_s", "node", "type", "mode", "index", "stream", "value", "muted"});
                CommandSpec cs;
                cs.atSeconds = require<double>(c, p, "at_s");
                cs.node = require<std::string>(c, p, "node");
                cs.command = parseCommand(c, p);
                s.commands.push_back(cs);
            }
        }
        if (j.contains("shield_events")) {
            for (size_t i = 0; i < j["shield_events"].size(); ++i) {
                const std::string p = root + ".shield_events[" + std::to_string(i) + "]";
                const json& e = j["shield_events"][i];
                checkKeys(e, p, {"at_s", "node", "input_mode", "input_gain_db", "output_volume_db", "output_muted"});
                ShieldEventSpec ev;
                ev.atSeconds = require<double>(e, p, "at_s");
                ev.node = require<std::string>(e, p, "node");
                if (e.contains("input_mode")) {
                    ev.inputMode = get<std::string>(e, p, "input_mode", "");
                    if (*ev.inputMode != "line" && *ev.inputMode != "instrument") fail(p + ".input_mode", "expected line or instrument");
                }
                if (e.contains("input_gain_db")) ev.inputGainDb = get<float>(e, p, "input_gain_db", 0.0f);
                if (e.contains("output_volume_db")) ev.outputVolumeDb = get<float>(e, p, "output_volume_db", 0.0f);
                if (e.contains("output_muted")) ev.outputMuted = get<bool>(e, p, "output_muted", false);
                if (!ev.inputMode && !ev.inputGainDb && !ev.outputVolumeDb && !ev.outputMuted) fail(p, "changes nothing");
                s.shieldEvents.push_back(ev);
            }
        }
        if (!j.contains("nodes") || !j["nodes"].is_array() || j["nodes"].empty()) {
            fail(root + ".nodes", "at least one node is required");
        }
        for (size_t i = 0; i < j["nodes"].size(); ++i) {
            s.nodes.push_back(parseNode(j["nodes"][i], root + ".nodes[" + std::to_string(i) + "]", baseDir));
        }

        std::string verr;
        if (!validateScenario(s, &verr)) fail(root, verr);
        out = std::move(s);
        return true;
    } catch (const ScenarioError& e) {
        if (error) *error = e.what();
    } catch (const json::exception& e) {
        if (error) *error = std::string("invalid JSON: ") + e.what();
    }
    return false;
}

bool loadScenarioFile(const std::string& path, ScenarioSpec& out, std::string* error) {
    std::ifstream file(path);
    if (!file) {
        if (error) *error = "cannot open scenario file " + path;
        return false;
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    const size_t slash = path.find_last_of('/');
    const std::string baseDir = slash == std::string::npos ? "." : path.substr(0, slash);
    return parseScenario(buffer.str(), baseDir, out, error);
}

bool validateScenario(const ScenarioSpec& spec, std::string* error) {
    auto bad = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };
    if (spec.durationSeconds <= 0.0 || spec.durationSeconds > 3600.0) return bad("duration_s must be within (0, 3600]");
    if (spec.sampleRate < 8000 || spec.sampleRate > 192000) return bad("sample_rate out of range");
    if (spec.blockFrames != 32 && spec.blockFrames != 64 && spec.blockFrames != 128) {
        return bad("block_frames must be 32, 64 or 128");
    }
    if (spec.netTickUs <= 0.0) return bad("net_tick_us must be positive");
    if (spec.netTaskLatencyUs < 0.0) return bad("net_task_latency_us must not be negative");

    std::map<std::string, const NodeSpec*> byName;
    std::set<network::Endpoint> endpoints;
    for (const auto& n : spec.nodes) {
        if (n.name.empty()) return bad("node without a name");
        if (!byName.emplace(n.name, &n).second) return bad("duplicate node name '" + n.name + "'");
        if (!endpoints.insert(n.endpoint).second) return bad("duplicate address " + n.endpoint.toString());
        if (std::abs(n.clockPpm) > 10000.0) return bad(n.name + ": clock_ppm out of range");
    }

    for (const auto& n : spec.nodes) {
        std::set<uint32_t> ids, sendStreams, sinks;
        if (!n.packageDir.empty() && (!n.local.empty() || !n.receive.empty())) {
            return bad(n.name + ": a node with a package takes its inputs from the package, not from 'local'/'receive'");
        }
        for (const auto& l : n.local) {
            if (!ids.insert(l.id).second) return bad(n.name + ": duplicate input id " + std::to_string(l.id));
            if (l.channels < 1 || l.channels > 2) return bad(n.name + ": local input channels must be 1 or 2");
            if (l.hasChain && l.channels != 1) return bad(n.name + ": a guitar chain needs a mono local input");
            if (l.captureChannel + l.channels > n.capture.channels) {
                return bad(n.name + ": local input " + std::to_string(l.id) + " exceeds capture channels");
            }
            if (l.hasSend) {
                if (!sendStreams.insert(l.sendStream).second) return bad(n.name + ": duplicate send stream");
                for (const auto& d : l.destinations) {
                    const auto it = byName.find(d.node);
                    if (it == byName.end()) return bad(n.name + ": unknown destination node '" + d.node + "'");
                    if (d.node == n.name) return bad(n.name + ": a node cannot send to itself");
                    bool sinkFound = !it->second->packageDir.empty();  // sinks of packaged nodes live in their package
                    for (const auto& r : it->second->receive) {
                        if (r.sink == d.sink) {
                            sinkFound = true;
                            if (r.channels != l.channels) {
                                return bad(n.name + ": channel mismatch towards " + d.node + " sink " +
                                           std::to_string(d.sink));
                            }
                        }
                    }
                    if (!sinkFound) return bad(n.name + ": node '" + d.node + "' has no sink " + std::to_string(d.sink));
                }
            }
        }
        for (const auto& r : n.receive) {
            if (!ids.insert(r.inputId).second) return bad(n.name + ": duplicate input id " + std::to_string(r.inputId));
            if (!sinks.insert(r.sink).second) return bad(n.name + ": duplicate sink " + std::to_string(r.sink));
            if (r.channels < 1 || r.channels > 2) return bad(n.name + ": receive channels must be 1 or 2");
        }
        if (n.local.size() + n.receive.size() > 32) return bad(n.name + ": too many inputs");
    }

    auto knownNode = [&](const std::string& name) { return byName.count(name) != 0; };
    for (const auto& l : spec.links) {
        if (!knownNode(l.from) || !knownNode(l.to)) return bad("link references an unknown node");
    }
    for (const auto& e : spec.networkEvents) {
        if (!knownNode(e.from) || !knownNode(e.to)) return bad("network event references an unknown node");
        if (e.atSeconds < 0 || e.atSeconds > spec.durationSeconds) return bad("network event outside the run");
    }
    for (const auto& c : spec.commands) {
        if (!knownNode(c.node)) return bad("command references unknown node '" + c.node + "'");
        if (c.atSeconds < 0 || c.atSeconds > spec.durationSeconds) return bad("command outside the run");
    }
    for (const auto& e : spec.shieldEvents) {
        if (!knownNode(e.node)) return bad("shield event references unknown node '" + e.node + "'");
        if (!byName[e.node]->hasShield) return bad("shield event for node '" + e.node + "' which has no shield");
        if (e.atSeconds < 0 || e.atSeconds > spec.durationSeconds) return bad("shield event outside the run");
    }
    return true;
}

}  // namespace jamzero::sim
