#include "jamzero/control/session.hpp"

#include <map>
#include <nlohmann/json.hpp>

namespace jamzero::control {

using json = nlohmann::json;

namespace {

// JSON-RPC codes for malformed requests, and the protocol's own for refused ones
constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;
constexpr int kInvalidParams = -32602;
constexpr int kUnauthorized = 1010;

int errorCode(Error e) noexcept {
    switch (e) {
        case Error::UnknownId: return 1000;
        case Error::InvalidArgument: return 1001;
        case Error::UnknownStream: return 1002;
        case Error::Unsupported: return 1003;
        case Error::Failed: return 1004;
        case Error::None: break;
    }
    return 1004;
}

std::string response(const json& id, json result) {
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}.dump();
}

std::string failure(const json& id, int code, const std::string& name, const std::string& message) {
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}, {"data", {{"name", name}}}}}}.dump();
}

std::string notification(const char* method, json params) {
    return json{{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}}.dump();
}

// Compares two passwords without stopping at the first difference
bool sameSecret(std::string_view given, std::string_view secret) noexcept {
    unsigned diff = given.size() == secret.size() ? 0u : 1u;
    for (size_t i = 0; i < secret.size(); ++i) {
        const unsigned char g = i < given.size() ? static_cast<unsigned char>(given[i]) : 0u;
        diff |= g ^ static_cast<unsigned char>(secret[i]);
    }
    return diff == 0;
}

json paramJson(const ParamDescription& p) {
    json j{{"key", p.key}, {"name", p.name}, {"unit", p.unit}, {"min", p.min}, {"max", p.max}, {"step", p.step}, {"default", p.def}};
    if (!p.labels.empty()) j["labels"] = p.labels;
    return j;
}

json describeJson(const Description& d) {
    json fixed = json::array(), types = json::array();
    for (const auto& e : d.fixed) {
        json params = json::array();
        for (const auto& p : e.params) params.push_back(paramJson(p));
        fixed.push_back({{"id", e.id}, {"name", e.name}, {"params", params}});
    }
    for (const auto& e : d.types) {
        json params = json::array();
        for (const auto& p : e.params) params.push_back(paramJson(p));
        types.push_back({{"id", e.id}, {"name", e.name}, {"category", e.category}, {"model", e.model}, {"params", params}});
    }
    const auto& c = d.capabilities;
    return {{"protocol", d.protocol},
            {"modes", d.modes},
            {"limits",
             {{"presets", c.maxPresets}, {"rooms", c.maxRooms}, {"streams", c.maxStreams},
              {"volume_db", {c.minVolumeDb, c.maxVolumeDb}}, {"gain_db", {c.minGainDb, c.maxGainDb}}}},
            {"fixed", fixed},
            {"types", types}};
}

const char* zoneName(domain::EffectZone z) {
    return z == domain::EffectZone::BeforeAmp ? "pre" : z == domain::EffectZone::AfterAmp ? "post" : "fixed";
}

json tunerJson(const domain::TunerState& t) {
    return {{"available", t.available}, {"active", t.active}, {"voiced", t.voiced}, {"note", t.note}, {"octave", t.octave},
            {"cents", t.cents}, {"hz", t.frequencyHz}, {"reference_hz", t.referenceHz}};
}

json playerJson(const domain::DeviceState& s) {
    const auto& p = s.player;
    json track = nullptr;
    if (p.trackIndex >= 0 && p.trackIndex < static_cast<int>(s.tracks.size())) track = s.tracks[static_cast<size_t>(p.trackIndex)].id;
    return {{"state", domain::playbackStateName(p.state)}, {"track", track}, {"position_ms", p.positionMs},
            {"duration_ms", p.durationMs}, {"duration_exact", p.durationExact}, {"underruns", p.underruns}, {"error", p.error}};
}

json libraryJson(const domain::DeviceState& s) {
    auto items = [](const std::vector<domain::LibraryItem>& list) {
        json a = json::array();
        for (const auto& i : list) a.push_back({{"path", i.path}, {"name", i.name}, {"folder", i.folder}});
        return a;
    };
    json tracks = json::array();
    for (const auto& t : s.tracks) tracks.push_back({{"id", t.id}, {"name", t.name}});
    return {{"models", items(s.models)}, {"cabinets", items(s.cabinets)}, {"tracks", tracks}};
}

// The state without the tuner, the player and the library lists, which have their own notifications or change rarely
json coreJson(const domain::DeviceState& s) {
    json presets = json::array(), rooms = json::array(), streams = json::array(), effects = json::array();
    for (const auto& p : s.presets) presets.push_back({{"id", p.id}, {"name", p.name}, {"folder", p.folder}});
    for (const auto& r : s.rooms) rooms.push_back({{"id", r.id}, {"name", r.name}});
    for (const auto& st : s.streams) {
        streams.push_back({{"id", st.id}, {"name", st.name}, {"gain_db", st.gainDb}, {"muted", st.muted}, {"remote", st.remote}});
    }
    for (size_t row = 0; row < s.effects.size(); ++row) {
        const auto& e = s.effects[row];
        json params = json::array();
        for (const auto& p : e.params) {
            json j{{"key", p.key}, {"name", p.name}, {"unit", p.unit}, {"min", p.min}, {"max", p.max}, {"step", p.step}, {"value", p.value}};
            if (!p.labels.empty()) j["labels"] = p.labels;
            params.push_back(std::move(j));
        }
        json effect{{"address", effectAddress(s, static_cast<int>(row))}, {"id", e.id}, {"name", e.name}, {"type", e.type},
                    {"zone", zoneName(e.zone)}, {"toggleable", e.toggleable}, {"enabled", e.enabled}, {"main_params", e.mainParams},
                    {"params", params}};
        if (e.stepCountParam >= 0 && e.firstStepParam >= 0) {
            effect["steps"] = {{"count", e.params[static_cast<size_t>(e.stepCountParam)].key},
                               {"first", e.params[static_cast<size_t>(e.firstStepParam)].key}};
        }
        effects.push_back(std::move(effect));
    }
    const auto id = [](const auto& list, int32_t index) -> json {
        if (index < 0 || index >= static_cast<int32_t>(list.size())) return nullptr;
        return list[static_cast<size_t>(index)].id;
    };
    return {{"name", s.name},
            {"mode", domain::deviceModeName(s.mode)},
            {"presets", presets},
            {"preset", id(s.presets, s.presetIndex)},
            {"modified", s.presetModified},
            {"writable", s.presetsWritable},
            {"rooms", rooms},
            {"room", id(s.rooms, s.roomIndex)},
            {"connection", domain::connectionStateName(s.connection)},
            {"volume_db", s.volumeDb},
            {"muted", s.muted},
            {"gain_db", s.inputGainDb},
            {"streams", streams},
            {"effects", effects},
            {"model", s.modelPath},
            {"cabinet", s.cabinetPath}};
}

json fullState(const domain::DeviceState& s) {
    json j = coreJson(s);
    j["library"] = libraryJson(s);
    j["tuner"] = tunerJson(s.tuner);
    j["player"] = playerJson(s);
    return j;
}

// A string member of an object, or "" (never throws, whatever the client sent)
std::string member(const json& m, const char* key) {
    if (!m.is_object()) return {};
    const auto it = m.find(key);
    return it != m.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// The parameter a param.set request names, or "" when it is not one
std::string paramSetTarget(const json& m) {
    if (member(m, "method") != "param.set") return {};
    const auto p = m.find("params");
    return p != m.end() ? member(*p, "param") : std::string();
}

json resultJson(const Result& r) { return {{"status", r.status == domain::CommandStatus::Clamped ? "clamped" : "ok"}}; }

}  // namespace

bool LineReader::feed(const char* data, size_t size, std::vector<std::string>& lines) {
    for (size_t i = 0; i < size; ++i) {
        const char c = data[i];
        if (c == '\n') {
            if (!partial_.empty() && partial_.back() == '\r') partial_.pop_back();
            if (!partial_.empty()) lines.push_back(std::move(partial_));
            partial_.clear();
            continue;
        }
        if (partial_.size() >= max_) return false;
        partial_.push_back(c);
    }
    return true;
}

bool isLocalAddress(uint32_t ip) noexcept {
    const uint32_t a = ip >> 24, b = (ip >> 16) & 0xFF;
    return a == 10 || a == 127 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 169 && b == 254);
}

bool AuthGuard::locked(uint32_t ip, double now) const {
    const auto it = entries_.find(ip);
    return it != entries_.end() && now < it->second.lockedUntil;
}

bool AuthGuard::failed(uint32_t ip, double now) {
    if (entries_.size() >= kMaxEntries && entries_.find(ip) == entries_.end()) {
        // Forget the address heard from longest ago (the table stays bounded)
        auto oldest = entries_.begin();
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->second.last < oldest->second.last) oldest = it;
        }
        entries_.erase(oldest);
    }
    Entry& e = entries_[ip];
    e.last = now;
    if (++e.failures >= kMaxFailures) {
        e.failures = 0;
        e.lockedUntil = now + kLockSeconds;
        return true;
    }
    return false;
}

Session::Session(Api& api, const SessionConfig& config, AuthGuard& guard, uint32_t peerIpv4)
    : api_(api), config_(config), guard_(guard), peer_(peerIpv4), authorized_(config.password.empty()) {}

bool Session::admitted(double now) const {
    if (guard_.locked(peer_, now)) return false;
    return !config_.password.empty() || isLocalAddress(peer_);
}

bool Session::handle(const std::vector<std::string>& lines, std::vector<std::string>& out, double now) {
    // Several values for one parameter in one read: only the last one is applied, the others are answered as merged
    std::map<std::string, size_t> lastSet;
    std::vector<json> parsed(lines.size());
    for (size_t i = 0; i < lines.size(); ++i) {
        parsed[i] = json::parse(lines[i], nullptr, false);
        const std::string target = paramSetTarget(parsed[i]);
        if (!target.empty()) lastSet[target] = i;
    }
    for (size_t i = 0; i < lines.size() && !closing_; ++i) {
        const std::string target = paramSetTarget(parsed[i]);
        const bool skip = !target.empty() && lastSet[target] != i;
        std::string reply = dispatch(parsed[i], skip, now);
        if (!reply.empty()) out.push_back(std::move(reply));
    }
    return !closing_;
}

std::string Session::dispatch(const json& m, bool skip, double now) {
    if (m.is_discarded()) return failure(nullptr, kParseError, "parse_error", "not JSON");
    if (member(m, "jsonrpc") != "2.0" || member(m, "method").empty()) {
        return failure(m.is_object() && m.contains("id") ? m["id"] : json(nullptr), kInvalidRequest, "invalid_request", "not a JSON-RPC 2.0 request");
    }
    const bool hasId = m.contains("id");
    const json id = hasId ? m["id"] : json(nullptr);
    const std::string method = member(m, "method");
    const json p = m.contains("params") ? m["params"] : json::object();
    const auto answer = [&](std::string text) { return hasId ? text : std::string(); };  // a notification gets no answer
    if (!p.is_object()) return answer(failure(id, kInvalidParams, "invalid_params", "params must be an object"));

    // Reads a typed parameter; false when absent or of another type
    const auto str = [&](const char* key, std::string& v) {
        if (!p.contains(key) || !p[key].is_string()) return false;
        v = p[key].get<std::string>();
        return true;
    };
    const auto num = [&](const char* key, double& v) {
        if (!p.contains(key) || !p[key].is_number()) return false;
        v = p[key].get<double>();
        return true;
    };
    const auto flag = [&](const char* key, bool& v) {
        if (!p.contains(key) || !p[key].is_boolean()) return false;
        v = p[key].get<bool>();
        return true;
    };
    const auto bad = [&](const char* what) { return answer(failure(id, kInvalidParams, "invalid_params", what)); };
    const auto done = [&](const Result& r) {
        if (r.ok()) return answer(response(id, resultJson(r)));
        return answer(failure(id, errorCode(r.error), errorName(r.error), errorName(r.error)));
    };

    if (method == "hello") {
        return answer(response(id, {{"protocol", 1}, {"device", config_.device}, {"firmware", config_.firmware},
                                    {"password", !config_.password.empty()}, {"authorized", authorized_}}));
    }
    if (method == "auth") {
        std::string given;
        if (!str("password", given)) return bad("password: a string");
        if (config_.password.empty() || sameSecret(given, config_.password)) {
            authorized_ = true;
            guard_.succeeded(peer_);
            return answer(response(id, {{"authorized", true}}));
        }
        if (guard_.failed(peer_, now)) closing_ = true;
        return answer(failure(id, kUnauthorized, "unauthorized", "wrong password"));
    }
    if (!authorized_) return answer(failure(id, kUnauthorized, "unauthorized", "send auth first"));

    if (method == "describe") return answer(response(id, describeJson(api_.describe())));
    if (method == "state.get") {
        const auto s = api_.state();
        return answer(response(id, {{"revision", s->revision}, {"state", fullState(*s)}}));
    }
    if (method == "subscribe") {
        if (!p.contains("topics") || !p["topics"].is_array()) return bad("topics: an array");
        json accepted = json::array();
        for (const auto& t : p["topics"]) {
            const std::string topic = t.is_string() ? t.get<std::string>() : "";
            bool* flagPtr = topic == "state" ? &subState_ : topic == "health" ? &subHealth_ : topic == "tuner" ? &subTuner_
                            : topic == "player" ? &subPlayer_ : nullptr;
            if (!flagPtr) return bad("topics: state, health, tuner or player");
            *flagPtr = true;
            accepted.push_back(topic);
        }
        return answer(response(id, {{"topics", accepted}}));
    }

    std::string s;
    double v = 0.0;
    bool b = false;
    if (method == "mode.set") return str("mode", s) ? done(api_.setMode(s)) : bad("mode: a string");
    if (method == "preset.select") return str("id", s) ? done(api_.selectPreset(s)) : bad("id: a string");
    if (method == "room.select") return str("id", s) ? done(api_.selectRoom(s)) : bad("id: a string");
    if (method == "volume.set") return num("db", v) ? done(api_.setVolume(static_cast<float>(v))) : bad("db: a number");
    if (method == "mute.set") return flag("muted", b) ? done(api_.setMute(b)) : bad("muted: true or false");
    if (method == "gain.set") return num("db", v) ? done(api_.setGain(static_cast<float>(v))) : bad("db: a number");
    if (method == "stream.set") {
        double stream = 0.0;
        if (!num("id", stream) || stream < 0) return bad("id: a stream number");
        const auto sid = static_cast<domain::StreamId>(stream);
        const bool hasGain = num("gain_db", v), hasMute = flag("muted", b);
        if (!hasGain && !hasMute) return bad("gain_db or muted");
        Result r;
        if (hasGain) r = api_.setStreamGain(sid, static_cast<float>(v));
        if (r.ok() && hasMute) r = api_.setStreamMute(sid, b);
        return done(r);
    }
    if (method == "effect.enable") {
        return str("effect", s) && flag("enabled", b) ? done(api_.enableEffect(s, b)) : bad("effect: a string, enabled: true or false");
    }
    if (method == "param.set") {
        if (!str("param", s) || !num("value", v)) return bad("param: a string, value: a number");
        if (skip) return answer(response(id, {{"status", "ok"}, {"merged", true}}));
        return done(api_.setParam(s, static_cast<float>(v)));
    }
    if (method == "effect.set_type") {
        std::string type;
        if (!str("effect", s)) return bad("effect: a string");
        if (p.contains("type") && p["type"].is_null()) return done(api_.setEffectType(s, ""));
        return str("type", type) ? done(api_.setEffectType(s, type)) : bad("type: a string or null");
    }
    if (method == "effect.move") {
        if (!str("effect", s) || !num("delta", v) || (v != -1.0 && v != 1.0)) return bad("effect: a string, delta: -1 or 1");
        return done(api_.moveEffect(s, static_cast<int>(v)));
    }
    if (method == "preset.save") return done(api_.savePreset());
    if (method == "preset.clone") {
        std::string name;
        if (p.contains("name") && !str("name", name)) return bad("name: a string");
        return done(api_.clonePreset(name));
    }
    if (method == "model.set" || method == "cabinet.set") {
        if (p.contains("path") && p["path"].is_null()) s.clear();
        else if (!str("path", s)) return bad("path: a string or null");
        return done(method == "model.set" ? api_.setModel(s) : api_.setCabinet(s));
    }
    if (method == "library.rescan") return done(api_.rescanLibrary());
    if (method == "track.play") return str("id", s) ? done(api_.playTrack(s)) : bad("id: a string");
    if (method == "track.stop") return done(api_.stopTrack());
    if (method == "track.seek") return num("ms", v) && v >= 0 ? done(api_.seekTrack(static_cast<int>(v))) : bad("ms: a position");
    if (method == "tuner.set") return flag("active", b) ? done(api_.setTuner(b)) : bad("active: true or false");
    return answer(failure(id, kMethodNotFound, "method_not_found", "unknown method " + method));
}

void Session::poll(std::vector<std::string>& out, double now) {
    if (!authorized_ || (!subState_ && !subTuner_ && !subPlayer_ && !subHealth_)) return;
    const auto s = api_.state();
    if (subState_ && s->revision != sentRevision_ && now - lastState_ >= config_.stateInterval) {
        // A new revision may change only the tuner or the player: the state goes out when anything else changed
        const std::string core = coreJson(*s).dump();
        const std::string library = libraryJson(*s).dump();
        if (core != sentCore_ || library != sentLibrary_) {
            json params{{"revision", s->revision}, {"state", json::parse(core)}};
            if (library != sentLibrary_) params["state"]["library"] = json::parse(library);
            out.push_back(notification("state", std::move(params)));
            sentCore_ = core;
            sentLibrary_ = library;
            lastState_ = now;
        }
        sentRevision_ = s->revision;
    }
    if (subTuner_ && (!tunerSent_ || !(s->tuner == sentTuner_)) && now - lastTuner_ >= config_.tunerInterval) {
        out.push_back(notification("tuner", tunerJson(s->tuner)));
        sentTuner_ = s->tuner;
        tunerSent_ = true;
        lastTuner_ = now;
    }
    if (subPlayer_ && (!playerSent_ || !(s->player == sentPlayer_)) && now - lastPlayer_ >= config_.playerInterval) {
        out.push_back(notification("player", playerJson(*s)));
        sentPlayer_ = s->player;
        playerSent_ = true;
        lastPlayer_ = now;
    }
    if (subHealth_ && now - lastHealth_ >= config_.healthInterval) {
        const Health h = api_.health();
        out.push_back(notification("health", {{"available", h.available}, {"deadline_misses", h.deadlineMisses},
                                              {"blocks_dropped", h.blocksDropped}, {"packet_loss_percent", h.packetLossPercent},
                                              {"peers", h.activePeers}, {"streams", h.activeStreams}}));
        lastHealth_ = now;
    }
}

}  // namespace jamzero::control
