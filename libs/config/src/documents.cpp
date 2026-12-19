#include "jamzero/config/documents.hpp"

#include "jamzero/guitar/effect_table.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <set>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "jamzero/config/paths.hpp"

namespace jamzero::config {

using json = nlohmann::json;

namespace {

struct ParseError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(const std::string& path, const std::string& msg) {
    throw ParseError((path.empty() ? std::string("/") : path) + ": " + msg);
}

// A JSON value plus its location, with typed accessors that reject anything unexpected
class Node {
public:
    Node(const json& value, std::string path) : j_(&value), path_(std::move(path)) {}

    const std::string& path() const { return path_; }

    // Requires an object whose keys are all in `allowed`, so typos never go unnoticed
    void expectObject(std::initializer_list<const char*> allowed) const {
        if (!j_->is_object()) fail(path_, "expected an object");
        for (auto it = j_->begin(); it != j_->end(); ++it) {
            bool known = false;
            for (const char* key : allowed) known = known || it.key() == key;
            if (!known) fail(path_ + "/" + it.key(), "unknown key");
        }
    }

    // Same, with the allowed keys known only at run time
    void expectObject(const std::vector<const char*>& allowed) const {
        if (!j_->is_object()) fail(path_, "expected an object");
        for (auto it = j_->begin(); it != j_->end(); ++it) {
            bool known = false;
            for (const char* key : allowed) known = known || it.key() == key;
            if (!known) fail(path_ + "/" + it.key(), "unknown key");
        }
    }

    bool has(const char* key) const { return j_->contains(key); }

    Node child(const char* key) const {
        const auto it = j_->find(key);
        if (it == j_->end()) fail(path_, std::string("missing required key '") + key + "'");
        return Node(*it, path_ + "/" + key);
    }

    std::vector<Node> array(const char* key, size_t maxItems) const {
        const Node c = child(key);
        if (!c.j_->is_array()) fail(c.path_, "expected an array");
        if (c.j_->size() > maxItems) fail(c.path_, "too many entries (maximum " + std::to_string(maxItems) + ")");
        std::vector<Node> items;
        size_t index = 0;
        for (const json& item : *c.j_) items.emplace_back(item, c.path_ + "/" + std::to_string(index++));
        return items;
    }

    std::string str(const char* key, const std::string& def, size_t maxLen, bool required = false) const {
        const auto it = j_->find(key);
        if (it == j_->end()) {
            if (required) fail(path_, std::string("missing required key '") + key + "'");
            return def;
        }
        const std::string where = path_ + "/" + key;
        if (!it->is_string()) fail(where, "expected a string");
        const std::string value = it->get<std::string>();
        if (value.size() > maxLen) fail(where, "string longer than " + std::to_string(maxLen) + " bytes");
        for (const char c : value) {
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) fail(where, "control character in string");
        }
        return value;
    }

    uint32_t u32(const char* key, uint32_t def, uint32_t min, uint32_t max, bool required = false) const {
        const auto it = j_->find(key);
        if (it == j_->end()) {
            if (required) fail(path_, std::string("missing required key '") + key + "'");
            return def;
        }
        const std::string where = path_ + "/" + key;
        if (!it->is_number_integer()) fail(where, "expected an integer");
        const int64_t v = it->is_number_unsigned() ? static_cast<int64_t>(std::min<uint64_t>(it->get<uint64_t>(), INT64_MAX))
                                                   : it->get<int64_t>();
        if (v < static_cast<int64_t>(min) || v > static_cast<int64_t>(max)) {
            fail(where, "must be between " + std::to_string(min) + " and " + std::to_string(max));
        }
        return static_cast<uint32_t>(v);
    }

    double f64(const char* key, double def, double min, double max) const {
        const auto it = j_->find(key);
        if (it == j_->end()) return def;
        const std::string where = path_ + "/" + key;
        if (!it->is_number()) fail(where, "expected a number");
        const double v = it->get<double>();
        if (!std::isfinite(v) || v < min || v > max) {
            fail(where, "must be between " + std::to_string(min) + " and " + std::to_string(max));
        }
        return v;
    }

    float f32(const char* key, float def, double min, double max) const {
        return static_cast<float>(f64(key, static_cast<double>(def), min, max));
    }

    bool boolean(const char* key, bool def) const {
        const auto it = j_->find(key);
        if (it == j_->end()) return def;
        if (!it->is_boolean()) fail(path_ + "/" + key, "expected true or false");
        return it->get<bool>();
    }

private:
    const json* j_;
    std::string path_;
};

std::string checkedPath(const Node& node, const char* key, const PackageLimits& limits, const char* extension) {
    const std::string value = node.str(key, "", limits.maxPathLength, true);
    std::string why;
    if (!validatePackagePath(value, limits.maxPathLength, &why)) fail(node.path() + "/" + key, why);
    if (!hasExtension(value, extension)) fail(node.path() + "/" + key, std::string("expected a ") + extension + " file");
    return value;
}

// Model files are Neural Amp Modeler (.nam) documents or FIR amp profiles (.json)
std::string checkedModelPath(const Node& node, const char* key, const PackageLimits& limits) {
    const std::string value = node.str(key, "", limits.maxPathLength, true);
    std::string why;
    if (!validatePackagePath(value, limits.maxPathLength, &why)) fail(node.path() + "/" + key, why);
    if (!hasExtension(value, ".json") && !hasExtension(value, ".nam")) fail(node.path() + "/" + key, "expected a .json or .nam file");
    return value;
}

std::string checkedId(const Node& node, const char* key) {
    const std::string value = node.str(key, "", 64, true);
    if (!validateIdentifier(value)) fail(node.path() + "/" + key, "identifier must match [a-z0-9][a-z0-9_-]{0,63}");
    return value;
}

void checkSchemaVersion(const Node& root) {
    const uint32_t version = root.u32("schema_version", 0, 0, 1u << 30, true);
    if (version != kSchemaVersion) {
        fail(root.path() + "/schema_version",
             "incompatible schema version " + std::to_string(version) + " (supported: " + std::to_string(kSchemaVersion) + ")");
    }
}

// Parses "a.b.c.d:port" strictly
void parseAddress(const Node& node, const std::string& text, PeerConfig& peer) {
    unsigned parts[4] = {0, 0, 0, 0};
    size_t pos = 0;
    // "auto:port": the peer is found on the local network (room announces broadcast to that port)
    const bool discover = text.compare(0, 5, "auto:") == 0;
    if (discover) pos = 5;
    for (int i = 0; i < 4 && !discover; ++i) {
        size_t digits = 0;
        unsigned v = 0;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9' && digits < 4) {
            v = v * 10 + static_cast<unsigned>(text[pos] - '0');
            ++pos;
            ++digits;
        }
        if (digits == 0 || v > 255) fail(node.path() + "/address", "expected an IPv4 address like 192.168.1.20:9000");
        parts[i] = v;
        if (i < 3) {
            if (pos >= text.size() || text[pos] != '.') fail(node.path() + "/address", "expected an IPv4 address like 192.168.1.20:9000");
            ++pos;
        }
    }
    if (!discover) {
        if (pos >= text.size() || text[pos] != ':') fail(node.path() + "/address", "missing port");
        ++pos;
    }
    size_t digits = 0;
    uint32_t port = 0;
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9' && digits < 6) {
        port = port * 10 + static_cast<uint32_t>(text[pos] - '0');
        ++pos;
        ++digits;
    }
    if (pos != text.size() || digits == 0 || port == 0 || port > 65535) fail(node.path() + "/address", "invalid port");
    peer.ipv4 = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    peer.port = static_cast<uint16_t>(port);
    peer.address = text;
    peer.discover = discover;
}

// Runs a document parser with size, depth and JSON validity checks; converts failures into a message
template <typename Fn>
bool parseDocument(std::string_view text, const PackageLimits& limits, std::string* error, Fn&& fn) {
    auto report = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };
    if (text.size() > limits.maxJsonBytes) return report("document larger than " + std::to_string(limits.maxJsonBytes) + " bytes");
    if (jsonNestingDepth(text) > limits.maxJsonDepth) return report("document nested deeper than " + std::to_string(limits.maxJsonDepth) + " levels");
    const json root = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded()) return report("invalid JSON");
    try {
        fn(Node(root, ""));
    } catch (const ParseError& e) {
        return report(e.what());
    } catch (const std::exception& e) {
        return report(std::string("unreadable document: ") + e.what());
    }
    return true;
}

}  // namespace

int32_t DeviceConfig::presetIndex(const std::string& id) const {
    for (size_t i = 0; i < presets.size(); ++i) {
        if (presets[i].id == id) return static_cast<int32_t>(i);
    }
    return -1;
}

const RoomConfig* DeviceConfig::findRoom(const std::string& id) const {
    for (const auto& r : rooms) {
        if (r.id == id) return &r;
    }
    return nullptr;
}

bool parseDeviceConfig(std::string_view text, const PackageLimits& limits, DeviceConfig& out, std::string* error) {
    return parseDocument(text, limits, error, [&](const Node& root) {
        root.expectObject({"schema_version", "device", "audio", "preset", "presets", "aoo", "monitor", "rooms", "ui", "control"});
        checkSchemaVersion(root);
        DeviceConfig cfg;
        cfg.schemaVersion = kSchemaVersion;

        if (root.has("device")) {
            const Node device = root.child("device");
            device.expectObject({"name", "mode"});
            cfg.name = device.str("name", cfg.name, 64);
            if (device.has("mode")) {
                const std::string mode = device.str("mode", "", 16);
                if (!domain::parseDeviceMode(mode.c_str(), cfg.mode)) {
                    fail(device.path() + "/mode", "expected guitar, audio, monitor or jam");
                }
            }
        }

        if (root.has("audio")) {
            const Node audio = root.child("audio");
            audio.expectObject({"sample_rate", "bit_depth", "block_frames", "output_gain_db", "limiter"});
            cfg.audio.sampleRate = audio.u32("sample_rate", 48000, 48000, 48000);
            cfg.audio.bitDepth = audio.u32("bit_depth", 24, 16, 32);
            if (cfg.audio.bitDepth != 16 && cfg.audio.bitDepth != 24 && cfg.audio.bitDepth != 32) {
                fail(audio.path() + "/bit_depth", "must be 16, 24 or 32");
            }
            cfg.audio.blockFrames = audio.u32("block_frames", 64, 16, 512);
            const uint32_t b = cfg.audio.blockFrames;
            if ((b & (b - 1)) != 0) fail(audio.path() + "/block_frames", "must be a power of two");
            cfg.audio.outputGainDb = audio.f32("output_gain_db", 0.0f, -60.0, 12.0);
            if (audio.has("limiter")) {
                const Node lim = audio.child("limiter");
                lim.expectObject({"enabled", "ceiling_db"});
                cfg.audio.limiterEnabled = lim.boolean("enabled", true);
                cfg.audio.limiterCeilingDb = lim.f32("ceiling_db", -0.5f, -24.0, 0.0);
            }
        }

        // The active preset and the selectable list; the active one is always part of the list
        auto addPreset = [&](const Node& p) {
            p.expectObject({"id", "path"});
            PresetRef ref;
            ref.id = checkedId(p, "id");
            ref.path = checkedPath(p, "path", limits, ".json");
            const int32_t existing = cfg.presetIndex(ref.id);
            if (existing >= 0) {
                if (cfg.presets[static_cast<size_t>(existing)].path != ref.path) fail(p.path() + "/id", "preset id used with two different paths");
                return;
            }
            for (const auto& other : cfg.presets) {
                if (other.path == ref.path && other.id != ref.id) fail(p.path() + "/path", "file used by two presets");
            }
            if (cfg.presets.size() >= limits.maxPresets) fail(p.path(), "too many presets");
            cfg.presets.push_back(std::move(ref));
        };
        if (root.has("presets")) {
            for (const Node& p : root.array("presets", limits.maxPresets)) {
                const size_t before = cfg.presets.size();
                addPreset(p);
                if (cfg.presets.size() == before) fail(p.path() + "/id", "duplicate preset id");
            }
        }
        if (root.has("preset")) {
            const Node active = root.child("preset");
            addPreset(active);
            cfg.activePresetId = checkedId(active, "id");
        } else if (!cfg.presets.empty()) {
            cfg.activePresetId = cfg.presets.front().id;
        }

        if (root.has("rooms")) {
            std::set<std::string> roomIds;
            for (const Node& r : root.array("rooms", limits.maxRooms)) {
                r.expectObject({"id", "name", "peers"});
                RoomConfig room;
                room.id = checkedId(r, "id");
                if (!roomIds.insert(room.id).second) fail(r.path() + "/id", "duplicate room id");
                room.name = r.str("name", room.id, 64);
                std::set<uint32_t> receiveSinks;
                for (const Node& p : r.array("peers", limits.maxPeersPerRoom)) {
                    p.expectObject({"name", "address", "send_sink", "receive_sink", "channels", "gain_db", "muted", "pan"});
                    PeerConfig peer;
                    peer.name = p.str("name", "", 64);
                    parseAddress(p, p.str("address", "", 32, true), peer);
                    peer.hasSend = p.has("send_sink");
                    peer.sendSink = p.u32("send_sink", 0, 1, 65535);
                    peer.hasReceive = p.has("receive_sink");
                    peer.receiveSink = p.u32("receive_sink", 0, 1, 65535);
                    if (!peer.hasSend && !peer.hasReceive) fail(p.path(), "a peer needs send_sink, receive_sink or both");
                    // An "auto" peer is a receive slot of a local-network room: each member tells which of its sinks is ours
                    if (peer.discover && peer.hasSend) fail(p.path() + "/send_sink", "learned from the room for an auto address");
                    if (peer.discover && !peer.hasReceive) fail(p.path() + "/receive_sink", "required for an auto address (its receive slot)");
                    if (peer.hasReceive && !receiveSinks.insert(peer.receiveSink).second) {
                        fail(p.path() + "/receive_sink", "receive sink used by two peers");
                    }
                    peer.channels = p.u32("channels", 1, 1, 2);
                    peer.gainDb = p.f32("gain_db", 0.0f, -60.0, 12.0);
                    peer.muted = p.boolean("muted", false);
                    peer.pan = p.f32("pan", 0.0f, -1.0, 1.0);
                    room.peers.push_back(std::move(peer));
                }
                cfg.rooms.push_back(std::move(room));
            }
        }

        if (root.has("aoo")) {
            const Node aoo = root.child("aoo");
            aoo.expectObject({"room", "auto_join", "latency_ms", "resend", "server"});
            cfg.aoo.room = aoo.str("room", "", 64);
            if (!cfg.aoo.room.empty() && !validateIdentifier(cfg.aoo.room)) {
                fail(aoo.path() + "/room", "identifier must match [a-z0-9][a-z0-9_-]{0,63}");
            }
            if (!cfg.aoo.room.empty() && !cfg.rooms.empty() && cfg.findRoom(cfg.aoo.room) == nullptr) {
                fail(aoo.path() + "/room", "unknown room '" + cfg.aoo.room + "'");
            }
            cfg.aoo.autoJoin = aoo.boolean("auto_join", true);
            cfg.aoo.latencyMs = aoo.f64("latency_ms", 10.0, 1.0, 200.0);
            cfg.aoo.resend = aoo.boolean("resend", true);
            if (aoo.has("server")) {
                cfg.aoo.serverSet = true;
                cfg.aoo.server = aoo.str("server", "", 259);
                for (const char c : cfg.aoo.server) {
                    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':';
                    if (!ok) {
                        fail(aoo.path() + "/server", "expected host or host:port");
                        break;
                    }
                }
            }
        }

        if (root.has("monitor")) {
            const Node mon = root.child("monitor");
            mon.expectObject({"local", "remote"});
            cfg.monitor.local = mon.boolean("local", true);
            cfg.monitor.remote = mon.boolean("remote", true);
        }

        if (root.has("ui")) {
            const Node ui = root.child("ui");
            ui.expectObject({"brightness_percent", "screen_timeout_s", "theme"});
            cfg.ui.brightnessPercent = ui.u32("brightness_percent", 80, 1, 100);
            cfg.ui.screenTimeoutSeconds = ui.u32("screen_timeout_s", 60, 0, 86400);
            cfg.ui.theme = ui.str("theme", "dark", 16);
            if (cfg.ui.theme != "dark" && cfg.ui.theme != "light") fail(ui.path() + "/theme", "expected dark or light");
        }

        if (root.has("control")) {
            const Node control = root.child("control");
            control.expectObject({"port", "password"});
            cfg.control.port = static_cast<uint16_t>(control.u32("port", 9001, 0, 65535));
            cfg.control.password = control.str("password", "", 128);
        }

        out = std::move(cfg);
    });
}

namespace {

// The effect stages of one zone of the chain
void parseStages(const Node& parent, const char* key, guitar::StageList& out) {
    out = guitar::StageList{};
    for (const Node& item : parent.array(key, guitar::kMaxStagesPerZone)) {
        item.expectObject({"type", "enabled", "params"});
        const dsp::StageType type = guitar::stageTypeFromId(item.str("type", "", 32, true));
        if (type == dsp::StageType::None) fail(item.path() + "/type", "unknown effect type");
        guitar::StageSettings stage = guitar::defaultStage(type);
        stage.enabled = item.boolean("enabled", true);
        if (item.has("params")) {
            const Node params = item.child("params");
            const guitar::EffectInfo& info = guitar::stageTypeInfo(type);
            std::vector<const char*> keys;
            for (int i = 0; i < info.paramCount; ++i) keys.push_back(info.params[i].key);
            params.expectObject(keys);
            for (int i = 0; i < info.paramCount; ++i) {
                const guitar::EffectParamInfo& p = info.params[i];
                stage.params[static_cast<size_t>(i)] = params.f32(p.key, p.def, p.min, p.max);
            }
        }
        guitar::appendStage(out, stage);
    }
}

}  // namespace

bool parsePreset(std::string_view text, const PackageLimits& limits, PresetDoc& out, std::string* error) {
    return parseDocument(text, limits, error, [&](const Node& root) {
        root.expectObject({"schema_version", "id", "name", "model", "input_trim_db", "output_gain_db", "noise", "gate", "cabinet",
                           "processors", "eq", "stages", "sequence"});
        checkSchemaVersion(root);
        PresetDoc p;
        p.schemaVersion = kSchemaVersion;
        p.id = checkedId(root, "id");
        p.name = root.str("name", p.id, 64);

        if (root.has("model")) {
            const Node model = root.child("model");
            model.expectObject({"path", "activation", "knobs"});
            p.modelPath = checkedModelPath(model, "path", limits);
            if (model.has("knobs")) {
                // Knob values of a model that has knobs; whether this model has them is checked when it is loaded
                const Node knobs = model.child("knobs");
                const guitar::EffectInfo& info = guitar::ampKnobsInfo();
                std::vector<const char*> keys;
                for (int i = 0; i < info.paramCount; ++i) keys.push_back(info.params[i].key);
                knobs.expectObject(keys);
                for (int i = 0; i < info.paramCount; ++i) {
                    const guitar::EffectParamInfo& k = info.params[i];
                    if (!knobs.has(k.key)) continue;
                    p.settings.amp.values[static_cast<size_t>(i)] = knobs.f32(k.key, 0.0f, k.min, k.max);
                    p.settings.amp.fromPreset |= 1u << i;
                }
            }
            // "activation" was a setting of the LSTM models (dropped): still accepted in saved presets, ignored
            const std::string act = model.str("activation", "fast", 16);
            if (act != "fast" && act != "accurate") fail(model.path() + "/activation", "expected fast or accurate");
        }
        if (root.has("cabinet")) {
            const Node cab = root.child("cabinet");
            cab.expectObject({"path", "normalize"});
            p.impulsePath = checkedPath(cab, "path", limits, ".wav");
            p.impulseNormalize = cab.boolean("normalize", false);
        }

        if (root.has("sequence")) {
            const Node sequence = root.child("sequence");
            sequence.expectObject({"path", "autoplay"});
            p.sequencePath = checkedPath(sequence, "path", limits, ".seq");
            p.sequenceAutoplay = sequence.boolean("autoplay", true);
        }

        guitar::GuitarPreset& s = p.settings;
        s.inputTrimDb = root.f32("input_trim_db", 0.0f, -24.0, 24.0);
        s.outputGainDb = root.f32("output_gain_db", 0.0f, -60.0, 12.0);

        if (root.has("noise")) {
            const Node noise = root.child("noise");
            noise.expectObject({"reduction", "mains_hz"});
            s.noise.reduction = noise.f32("reduction", s.noise.reduction, 0.0, 10.0);
            const float mains = noise.f32("mains_hz", s.noise.mainsHz, 50.0, 60.0);
            if (mains != 50.0f && mains != 60.0f) fail(noise.path() + "/mains_hz", "expected 50 or 60");
            s.noise.mainsHz = mains;
        }
        if (root.has("gate")) {
            const Node gate = root.child("gate");
            gate.expectObject({"threshold_db", "hysteresis_db", "attack_ms", "hold_ms", "release_ms", "floor_db"});
            s.gate.thresholdDb = gate.f32("threshold_db", s.gate.thresholdDb, -100.0, 0.0);
            s.gate.hysteresisDb = gate.f32("hysteresis_db", s.gate.hysteresisDb, 0.0, 24.0);
            s.gate.attackMs = gate.f32("attack_ms", s.gate.attackMs, 0.1, 100.0);
            s.gate.holdMs = gate.f32("hold_ms", s.gate.holdMs, 0.0, 1000.0);
            s.gate.releaseMs = gate.f32("release_ms", s.gate.releaseMs, 1.0, 2000.0);
            s.gate.floorDb = gate.f32("floor_db", s.gate.floorDb, -120.0, 0.0);
        }
        if (root.has("stages")) {
            const Node stages = root.child("stages");
            stages.expectObject({"pre", "post"});
            if (stages.has("pre")) parseStages(stages, "pre", s.pre);
            if (stages.has("post")) parseStages(stages, "post", s.post);
        }
        if (root.has("eq")) {
            const Node eq = root.child("eq");
            eq.expectObject({"bands"});
            const auto bands = eq.array("bands", s.eq.size());
            if (bands.size() != s.eq.size()) fail(eq.path() + "/bands", "expected exactly 3 bands (low shelf, mid, high shelf)");
            for (size_t i = 0; i < bands.size(); ++i) {
                bands[i].expectObject({"freq_hz", "gain_db", "q"});
                s.eq[i].freqHz = bands[i].f32("freq_hz", s.eq[i].freqHz, 20.0, 20000.0);
                s.eq[i].gainDb = bands[i].f32("gain_db", s.eq[i].gainDb, -18.0, 18.0);
                s.eq[i].q = bands[i].f32("q", s.eq[i].q, 0.1, 10.0);
            }
        }

        // Enabled processors default to "on when configured"; the noise reduction is on unless a preset turns it off, the
        // hard gate off unless it turns it on
        s.noiseEnabled = true;
        s.gateEnabled = false;
        s.ampEnabled = !p.modelPath.empty();
        s.cabEnabled = !p.impulsePath.empty();
        s.eqEnabled = false;
        if (root.has("processors")) {
            const Node proc = root.child("processors");
            proc.expectObject({"noise", "gate", "amp", "cabinet", "eq"});
            s.noiseEnabled = proc.boolean("noise", s.noiseEnabled);
            s.gateEnabled = proc.boolean("gate", s.gateEnabled);
            s.ampEnabled = proc.boolean("amp", s.ampEnabled);
            s.cabEnabled = proc.boolean("cabinet", s.cabEnabled);
            s.eqEnabled = proc.boolean("eq", s.eqEnabled);
            if (s.ampEnabled && p.modelPath.empty()) fail(proc.path() + "/amp", "enabled without a model");
            if (s.cabEnabled && p.impulsePath.empty()) fail(proc.path() + "/cabinet", "enabled without a cabinet impulse response");
        }
        out = std::move(p);
    });
}

}  // namespace jamzero::config
