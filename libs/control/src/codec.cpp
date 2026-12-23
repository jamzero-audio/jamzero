#include "jamzero/control/codec.hpp"

#include <type_traits>
#include <limits>
#include <cmath>

namespace jamzero::control {

using json = jamzero::control::Json;

static json paramJson(const ParamDescription& p) {
    json j{{"key", p.key}, {"name", p.name}, {"unit", p.unit}, {"min", p.min}, {"max", p.max}, {"step", p.step}};
    if (p.hasDefault) j["default"] = p.def;
    if (!p.description.empty()) j["description"] = p.description;
    if (!p.labels.empty()) j["labels"] = p.labels;
    return j;
}

json describeJson(const Description& d) {
    json fixed = json::array(), types = json::array();
    for (const auto& e : d.fixed) {
        json params = json::array();
        for (const auto& p : e.params) params.push_back(paramJson(p));
        fixed.push_back({{"id", e.id}, {"name", e.name}, {"description", e.description}, {"inspired_by", e.inspiredBy}, {"params", params}});
    }
    for (const auto& e : d.types) {
        json params = json::array();
        for (const auto& p : e.params) params.push_back(paramJson(p));
        types.push_back({{"id", e.id}, {"name", e.name}, {"category", e.category}, {"category_name", e.categoryName}, {"model", e.model},
                         {"description", e.description}, {"inspired_by", e.inspiredBy}, {"params", params}});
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

static const char* zoneName(domain::EffectZone z) {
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
    const auto& r = s.recorder;
    return {{"state", domain::playbackStateName(p.state)}, {"track", track}, {"position_ms", p.positionMs},
            {"duration_ms", p.durationMs}, {"duration_exact", p.durationExact}, {"underruns", p.underruns}, {"error", p.error},
            {"loop", p.loop},
            {"recorder", {{"available", r.available}, {"recording", r.recording}, {"path", r.path}, {"elapsed_ms", r.elapsedMs},
                          {"dropped_ms", r.droppedMs}, {"error", r.error}, {"card_missing", r.cardMissing}}}};
}

json libraryJson(const domain::DeviceState& s) {
    auto items = [](const std::vector<domain::LibraryItem>& list) {
        json a = json::array();
        for (const auto& i : list) a.push_back({{"path", i.path}, {"name", i.name}, {"folder", i.folder}});
        return a;
    };
    json tracks = json::array();
    for (const auto& t : s.tracks) tracks.push_back({{"id", t.id}, {"name", t.name}, {"folder", t.folder}, {"recording", t.recording}});
    return {{"models", items(s.models)}, {"cabinets", items(s.cabinets)}, {"tracks", tracks}};
}

// The state without the tuner, the player and the library lists, which have their own notifications or change rarely
json coreJson(const domain::DeviceState& s) {
    json presets = json::array(), rooms = json::array(), streams = json::array(), effects = json::array();
    for (const auto& p : s.presets) presets.push_back({{"id", p.id}, {"name", p.name}, {"folder", p.folder}, {"factory", p.factory}});
    for (const auto& r : s.rooms) rooms.push_back({{"id", r.id}, {"name", r.name}, {"code", r.code}, {"local_name", r.localName}});
    for (const auto& st : s.streams) {
        streams.push_back({{"id", st.id}, {"name", st.name}, {"gain_db", st.gainDb}, {"muted", st.muted}, {"remote", st.remote},
                           {"present", st.present}});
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
    return {{"player_name", s.playerName},
            {"rooms_editable", s.roomsEditable},
            {"screen_turnable", s.screenTurnable},
            {"screen_turned", s.screenTurned},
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

json stateJson(const domain::DeviceState& s) {
    json j = coreJson(s);
    j["library"] = libraryJson(s);
    j["tuner"] = tunerJson(s.tuner);
    j["player"] = playerJson(s);
    return j;
}

json healthJson(const Health& h) {
    return {{"available", h.available}, {"deadline_misses", h.deadlineMisses}, {"blocks_dropped", h.blocksDropped},
            {"packet_loss_percent", h.packetLossPercent}, {"peers", h.activePeers}, {"streams", h.activeStreams}};
}

namespace {

// Typed reads that fall back to the current value when a member is missing or of another type
const json* at(const json& j, const char* key) {
    if (!j.is_object()) return nullptr;
    const auto it = j.find(key);
    return it == j.end() ? nullptr : &*it;
}
void read(const json& j, const char* key, std::string& v) {
    if (const json* m = at(j, key); m && m->is_string()) v = m->get<std::string>();
}
void read(const json& j, const char* key, bool& v) {
    if (const json* m = at(j, key); m && m->is_boolean()) v = m->get<bool>();
}
template <typename T>
void readNumber(const json& j, const char* key, T& v) {
    const json* m = at(j, key);
    if (!m || !m->is_number()) return;
    const double d = m->get<double>();
    if (!std::isfinite(d)) return;
    if constexpr (std::is_integral_v<T>) {
        // A number the type cannot hold is left out, like one of the wrong kind
        if (d < static_cast<double>(std::numeric_limits<T>::min()) || d >= std::ldexp(1.0, std::numeric_limits<T>::digits)) return;
    }
    v = static_cast<T>(d);
}
void read(const json& j, const char* key, float& v) { readNumber(j, key, v); }
void read(const json& j, const char* key, double& v) { readNumber(j, key, v); }
void read(const json& j, const char* key, int& v) { readNumber(j, key, v); }
void read(const json& j, const char* key, uint32_t& v) { readNumber(j, key, v); }
void read(const json& j, const char* key, uint64_t& v) { readNumber(j, key, v); }
void readStrings(const json& j, const char* key, std::vector<std::string>& v) {
    const json* m = at(j, key);
    if (!m || !m->is_array()) return;
    v.clear();
    for (const auto& e : *m) {
        if (e.is_string()) v.push_back(e.get<std::string>());
    }
}
const json& array(const json& j, const char* key) {
    static const json empty = json::array();
    const json* m = at(j, key);
    return m && m->is_array() ? *m : empty;
}

// Index of the entry whose id is the member `key` of `j`; -1 for null or an unknown id
template <typename List>
int32_t indexOf(const json& j, const char* key, const List& list) {
    std::string id;
    read(j, key, id);
    if (id.empty()) return -1;
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].id == id) return static_cast<int32_t>(i);
    }
    return -1;
}

std::vector<domain::LibraryItem> items(const json& j, const char* key) {
    std::vector<domain::LibraryItem> out;
    for (const auto& e : array(j, key)) {
        domain::LibraryItem item;
        read(e, "path", item.path);
        read(e, "name", item.name);
        read(e, "folder", item.folder);
        out.push_back(std::move(item));
    }
    return out;
}

domain::EffectState decodeEffect(const json& e) {
    domain::EffectState out;
    std::string address, zone;
    read(e, "address", address);
    read(e, "id", out.id);
    read(e, "name", out.name);
    read(e, "type", out.type);
    read(e, "zone", zone);
    read(e, "toggleable", out.toggleable);
    read(e, "enabled", out.enabled);
    read(e, "main_params", out.mainParams);
    out.zone = zone == "pre" ? domain::EffectZone::BeforeAmp : zone == "post" ? domain::EffectZone::AfterAmp : domain::EffectZone::Fixed;
    out.slot = out.zone != domain::EffectZone::Fixed;
    if (out.slot) {
        const size_t dot = address.find('.');
        const std::string place = dot == std::string::npos ? "" : address.substr(dot + 1);
        out.position = place.empty() || place.size() > 3 || place.find_first_not_of("0123456789") != std::string::npos ? 0 : std::stoi(place) - 1;
    }
    for (const auto& p : array(e, "params")) {
        domain::EffectParamState param;
        read(p, "key", param.key);
        read(p, "name", param.name);
        read(p, "unit", param.unit);
        read(p, "min", param.min);
        read(p, "max", param.max);
        read(p, "step", param.step);
        read(p, "value", param.value);
        readStrings(p, "labels", param.labels);
        out.params.push_back(std::move(param));
    }
    if (const json* steps = at(e, "steps")) {
        std::string count, first;
        read(*steps, "count", count);
        read(*steps, "first", first);
        for (size_t i = 0; i < out.params.size(); ++i) {
            if (!count.empty() && out.params[i].key == count) out.stepCountParam = static_cast<int>(i);
            if (!first.empty() && out.params[i].key == first) out.firstStepParam = static_cast<int>(i);
        }
    }
    return out;
}

}  // namespace

void decodeTuner(const json& j, domain::TunerState& t) {
    read(j, "available", t.available);
    read(j, "active", t.active);
    read(j, "voiced", t.voiced);
    read(j, "note", t.note);
    read(j, "octave", t.octave);
    read(j, "cents", t.cents);
    read(j, "hz", t.frequencyHz);
    read(j, "reference_hz", t.referenceHz);
}

void decodePlayer(const json& j, domain::DeviceState& s) {
    auto& p = s.player;
    std::string state;
    read(j, "state", state);
    p.state = state == "playing" ? domain::PlaybackState::Playing : state == "finished" ? domain::PlaybackState::Finished
                                                                                         : domain::PlaybackState::Stopped;
    p.trackIndex = indexOf(j, "track", s.tracks);
    read(j, "position_ms", p.positionMs);
    read(j, "duration_ms", p.durationMs);
    read(j, "duration_exact", p.durationExact);
    read(j, "underruns", p.underruns);
    read(j, "error", p.error);
    read(j, "loop", p.loop);
    if (const json* r = at(j, "recorder")) {
        auto& rec = s.recorder;
        read(*r, "available", rec.available);
        read(*r, "recording", rec.recording);
        read(*r, "path", rec.path);
        read(*r, "elapsed_ms", rec.elapsedMs);
        read(*r, "dropped_ms", rec.droppedMs);
        read(*r, "error", rec.error);
        read(*r, "card_missing", rec.cardMissing);
    }
}

bool decodeState(const json& j, domain::DeviceState& s) {
    if (!j.is_object()) return false;
    if (const json* library = at(j, "library")) {
        s.models = items(*library, "models");
        s.cabinets = items(*library, "cabinets");
        s.tracks.clear();
        for (const auto& t : array(*library, "tracks")) {
            domain::TrackInfo track;
            read(t, "id", track.id);
            read(t, "name", track.name);
            read(t, "folder", track.folder);
            read(t, "recording", track.recording);
            s.tracks.push_back(std::move(track));
        }
    }
    if (at(j, "mode")) {
        read(j, "player_name", s.playerName);
        read(j, "rooms_editable", s.roomsEditable);
        read(j, "screen_turnable", s.screenTurnable);
        read(j, "screen_turned", s.screenTurned);
        std::string text;
        read(j, "mode", text);
        domain::parseDeviceMode(text.c_str(), s.mode);
        s.presets.clear();
        for (const auto& p : array(j, "presets")) {
            domain::PresetInfo preset;
            read(p, "id", preset.id);
            read(p, "name", preset.name);
            read(p, "folder", preset.folder);
            read(p, "factory", preset.factory);
            s.presets.push_back(std::move(preset));
        }
        s.presetIndex = indexOf(j, "preset", s.presets);
        read(j, "modified", s.presetModified);
        read(j, "writable", s.presetsWritable);
        s.rooms.clear();
        for (const auto& r : array(j, "rooms")) {
            domain::RoomInfo room;
            read(r, "id", room.id);
            read(r, "name", room.name);
            read(r, "code", room.code);
            read(r, "local_name", room.localName);
            s.rooms.push_back(std::move(room));
        }
        s.roomIndex = indexOf(j, "room", s.rooms);
        std::string connection;
        read(j, "connection", connection);
        for (auto c : {domain::ConnectionState::Disconnected, domain::ConnectionState::Connecting, domain::ConnectionState::Connected,
                       domain::ConnectionState::Failed, domain::ConnectionState::NoLink}) {
            if (connection == domain::connectionStateName(c)) s.connection = c;
        }
        read(j, "volume_db", s.volumeDb);
        read(j, "muted", s.muted);
        read(j, "gain_db", s.inputGainDb);
        s.streams.clear();
        for (const auto& st : array(j, "streams")) {
            domain::StreamState stream;
            read(st, "id", stream.id);
            read(st, "name", stream.name);
            read(st, "gain_db", stream.gainDb);
            read(st, "muted", stream.muted);
            read(st, "remote", stream.remote);
            read(st, "present", stream.present);
            s.streams.push_back(std::move(stream));
        }
        s.effects.clear();
        for (const auto& e : array(j, "effects")) s.effects.push_back(decodeEffect(e));
        read(j, "model", s.modelPath);
        read(j, "cabinet", s.cabinetPath);
    }
    if (const json* tuner = at(j, "tuner")) decodeTuner(*tuner, s.tuner);
    if (const json* player = at(j, "player")) decodePlayer(*player, s);
    return true;
}

bool decodeHealth(const json& j, Health& h) {
    if (!j.is_object()) return false;
    read(j, "available", h.available);
    read(j, "deadline_misses", h.deadlineMisses);
    read(j, "blocks_dropped", h.blocksDropped);
    read(j, "packet_loss_percent", h.packetLossPercent);
    read(j, "peers", h.activePeers);
    read(j, "streams", h.activeStreams);
    return true;
}

bool decodeDescription(const json& j, Description& d) {
    if (!j.is_object()) return false;
    read(j, "protocol", d.protocol);
    readStrings(j, "modes", d.modes);
    d.capabilities.supportedModes = 0;
    for (const auto& m : d.modes) {
        domain::DeviceMode mode{};
        if (domain::parseDeviceMode(m.c_str(), mode)) d.capabilities.supportedModes |= 1u << static_cast<unsigned>(mode);
    }
    if (const json* limits = at(j, "limits")) {
        read(*limits, "presets", d.capabilities.maxPresets);
        read(*limits, "rooms", d.capabilities.maxRooms);
        read(*limits, "streams", d.capabilities.maxStreams);
        const json& volume = array(*limits, "volume_db");
        if (volume.size() == 2 && volume[0].is_number() && volume[1].is_number()) {
            d.capabilities.minVolumeDb = volume[0].get<float>();
            d.capabilities.maxVolumeDb = volume[1].get<float>();
        }
        const json& gain = array(*limits, "gain_db");
        if (gain.size() == 2 && gain[0].is_number() && gain[1].is_number()) {
            d.capabilities.minGainDb = gain[0].get<float>();
            d.capabilities.maxGainDb = gain[1].get<float>();
        }
    }
    const auto effects = [](const json& list) {
        std::vector<EffectDescription> out;
        for (const auto& e : list) {
            EffectDescription effect;
            read(e, "id", effect.id);
            read(e, "name", effect.name);
            read(e, "category", effect.category);
            read(e, "category_name", effect.categoryName);
            read(e, "model", effect.model);
            read(e, "description", effect.description);
            read(e, "inspired_by", effect.inspiredBy);
            for (const auto& p : array(e, "params")) {
                ParamDescription param;
                read(p, "key", param.key);
                read(p, "name", param.name);
                read(p, "unit", param.unit);
                read(p, "min", param.min);
                read(p, "max", param.max);
                read(p, "step", param.step);
                read(p, "default", param.def);
                param.hasDefault = at(p, "default") != nullptr;
                read(p, "description", param.description);
                readStrings(p, "labels", param.labels);
                effect.params.push_back(std::move(param));
            }
            out.push_back(std::move(effect));
        }
        return out;
    };
    d.fixed = effects(array(j, "fixed"));
    d.types = effects(array(j, "types"));
    return true;
}

std::vector<domain::EffectTypeInfo> effectTypes(const Description& d) {
    std::vector<domain::EffectTypeInfo> out;
    for (const auto& t : d.types) out.push_back({t.id, t.name, t.category, t.categoryName, t.model});
    return out;
}

bool encodeCommand(const domain::DeviceState& s, const domain::Command& c, std::string& method, json& params) {
    using T = domain::CommandType;
    params = json::object();
    const auto id = [](const auto& list, int32_t index, json& out) {
        if (index < 0 || index >= static_cast<int32_t>(list.size())) return false;
        out = list[static_cast<size_t>(index)].id;
        return true;
    };
    const auto effect = [&](json& out) {
        const std::string address = effectAddress(s, c.index);
        if (address.empty()) return false;
        out = address;
        return true;
    };
    const auto path = [](const std::string& p) { return p.empty() ? json(nullptr) : json(p); };
    switch (c.type) {
        case T::ChangeMode: method = "mode.set"; params["mode"] = domain::deviceModeName(c.mode); return true;
        case T::SelectPreset: method = "preset.select"; return id(s.presets, c.index, params["id"]);
        case T::SelectRoom: method = "room.select"; return id(s.rooms, c.index, params["id"]);
        case T::SetVolume: method = "volume.set"; params["db"] = c.value; return true;
        case T::SetGain: method = "gain.set"; params["db"] = c.value; return true;
        case T::SetMute: method = "mute.set"; params["muted"] = c.flag; return true;
        case T::SetStreamGain: method = "stream.set"; params = {{"id", c.streamId}, {"gain_db", c.value}}; return true;
        case T::SetStreamMute: method = "stream.set"; params = {{"id", c.streamId}, {"muted", c.flag}}; return true;
        case T::SetEffectEnabled: method = "effect.enable"; params["enabled"] = c.flag; return effect(params["effect"]);
        case T::SetEffectParam: {
            method = "param.set";
            json address;
            if (!effect(address)) return false;
            const auto& ps = s.effects[static_cast<size_t>(c.index)].params;
            if (c.param < 0 || c.param >= static_cast<int32_t>(ps.size()) || ps[static_cast<size_t>(c.param)].key.empty()) return false;
            params = {{"param", address.get<std::string>() + "." + ps[static_cast<size_t>(c.param)].key}, {"value", c.value}};
            return true;
        }
        case T::SetEffectType: method = "effect.set_type"; params["type"] = path(c.text); return effect(params["effect"]);
        case T::MoveEffect: method = "effect.move"; params["delta"] = c.param; return effect(params["effect"]);
        case T::SavePreset: method = "preset.save"; return true;
        case T::ClonePreset: method = "preset.clone"; params["name"] = c.text; return true;
        case T::ImportPreset:
            method = "preset.import";
            params["preset"] = json::parse(c.text, nullptr, false);
            return params["preset"].is_object();
        case T::PlayTrack: method = "track.play"; return id(s.tracks, c.index, params["id"]);
        case T::StopTrack: method = "track.stop"; return true;
        case T::SeekTrack: method = "track.seek"; params["ms"] = c.index; return true;
        case T::SetTuner: method = "tuner.set"; params["active"] = c.flag; return true;
        case T::SetModel: method = "model.set"; params["path"] = path(c.text); return true;
        case T::SetCabinet: method = "cabinet.set"; params["path"] = path(c.text); return true;
        case T::RescanLibrary: method = "library.rescan"; return true;
        case T::SetTrackLoop: method = "track.loop"; params["loop"] = c.flag; return true;
        case T::Record: method = c.flag ? "record.start" : "record.stop"; return true;
        case T::RenameTrack: method = "track.rename"; params["name"] = c.text; return id(s.tracks, c.index, params["id"]);
        case T::DeleteTrack: method = "track.delete"; return id(s.tracks, c.index, params["id"]);
        case T::CreateRoom: method = "room.create"; params["name"] = c.text; return true;
        case T::JoinRoom: method = "room.join"; params["code"] = c.text; return true;
        case T::RenameRoom: method = "room.rename"; params["name"] = c.text; return id(s.rooms, c.index, params["id"]);
        case T::ForgetRoom: method = "room.forget"; return id(s.rooms, c.index, params["id"]);
        case T::LeaveRoom: method = "room.leave"; return true;
        case T::SetPlayerName: method = "player.set_name"; params["name"] = c.text; return true;
        case T::SetScreenTurned: method = "screen.turn"; params["turned"] = c.flag; return true;
    }
    return false;
}

domain::CommandStatus decodeStatus(const json& r) {
    using S = domain::CommandStatus;
    if (const json* result = at(r, "result")) {
        std::string status;
        read(*result, "status", status);
        return status == "clamped" ? S::Clamped : S::Ok;
    }
    std::string name;
    if (const json* error = at(r, "error")) {
        if (const json* data = at(*error, "data")) read(*data, "name", name);
    }
    if (name == "unknown_id" || name == "invalid_argument" || name == "invalid_params") return S::InvalidArgument;
    if (name == "unknown_stream") return S::UnknownStream;
    if (name == "unsupported") return S::Unsupported;
    if (name == "overloaded") return S::Overloaded;
    return S::Failed;
}

}  // namespace jamzero::control
