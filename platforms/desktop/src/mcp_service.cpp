#include <algorithm>
#include <cmath>
#include <initializer_list>

#include "jamzero/desktop/mcp.hpp"

namespace jamzero::desktop {

using json = control::Json;

namespace {

constexpr const char* kModern = "2026-07-28";
constexpr const char* kLegacy[] = {"2025-11-25", "2025-06-18", "2025-03-26"};  // the ones with an initialize handshake

constexpr int kParseError = -32700, kInvalidRequest = -32600, kMethodNotFound = -32601, kInvalidParams = -32602;
constexpr int kHeaderMismatch = -32020, kUnsupportedVersion = -32022;

constexpr const char* kInstructions =
    "JamZero is a guitar multi-effects processor that is playing right now: every change is heard at once. "
    "A preset is a chain: trim, gate, up to 4 effects before the amp (pre.1 to pre.4), amp, cab, eq, up to 4 effects after it (post.1 to post.4), output. "
    "Start with get_state. list_effects says what each effect does and which real pedal inspired it; describe_effect gives its parameters. "
    "Addresses such as pre.1 move when effects are added, moved or removed: use the chain that each tool returns. "
    "Raise levels in small steps, the user may be wearing headphones. "
    "Changes are kept only when saved with save_preset_as, which makes a new preset and never overwrites one.";

std::string text(const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }

std::string member(const json& j, const char* key) {
    if (!j.is_object()) return {};
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

HttpReply rpcResult(const json& id, json result) { return {200, text({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}})}; }

HttpReply rpcError(int status, const json& id, int code, const std::string& message, json data = nullptr) {
    json error{{"code", code}, {"message", message}};
    if (!data.is_null()) error["data"] = std::move(data);
    json reply{{"jsonrpc", "2.0"}, {"error", std::move(error)}};
    if (!id.is_null()) reply["id"] = id;
    return {status, text(reply)};
}

// A web page may only talk to this server when it is served by this computer too
bool localHost(std::string host) {
    const size_t colon = host.rfind(':');
    if (colon != std::string::npos && host.find(']') == std::string::npos) host.resize(colon);
    std::transform(host.begin(), host.end(), host.begin(), [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); });
    return host == "127.0.0.1" || host == "localhost";
}

bool localOrigin(const std::string& origin) {
    for (const char* scheme : {"http://", "https://"}) {
        const std::string s = scheme;
        if (origin.compare(0, s.size(), s) == 0) return localHost(origin.substr(s.size()));
    }
    return false;
}

// Mcp-Name carries what is not plain ASCII as =?base64?...?=
std::string decodeHeader(const std::string& v) {
    const std::string head = "=?base64?", tail = "?=";
    if (v.size() < head.size() + tail.size() || v.compare(0, head.size(), head) != 0 || v.compare(v.size() - tail.size(), tail.size(), tail) != 0) return v;
    std::string out;
    uint32_t bits = 0;
    int count = 0;
    for (size_t i = head.size(); i < v.size() - tail.size(); ++i) {
        const char c = v[i];
        int d = -1;
        if (c >= 'A' && c <= 'Z') d = c - 'A';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52;
        else if (c == '+') d = 62;
        else if (c == '/') d = 63;
        else if (c == '=') break;
        if (d < 0) return v;
        bits = (bits << 6) | static_cast<uint32_t>(d);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out.push_back(static_cast<char>((bits >> count) & 0xFF));
        }
    }
    return out;
}

// --- Tools ---

json property(const char* type, const char* description) { return {{"type", type}, {"description", description}}; }

json tool(const char* name, const char* title, const char* description, json properties, std::initializer_list<const char*> required, bool readOnly) {
    json schema{{"type", "object"}, {"additionalProperties", false}};
    if (!properties.empty()) schema["properties"] = std::move(properties);
    json names = json::array();
    for (const char* r : required) names.push_back(r);
    if (!names.empty()) schema["required"] = std::move(names);
    return {{"name", name}, {"title", title}, {"description", description}, {"inputSchema", std::move(schema)},
            {"annotations", {{"readOnlyHint", readOnly}, {"destructiveHint", false}, {"openWorldHint", false}}}};
}

json toolList() {
    const json none = json::object();
    const json effect = property("string", "Address in the chain: pre.1, post.2, trim, gate, amp, cab, eq, output");
    json params{{"type", "object"},
                {"description", "Parameter keys and their new values, as describe_effect lists them; a choice also takes its label (\"1/8 dotted\")"},
                {"additionalProperties", {{"type", json::array({"number", "string"})}}}};
    json place{{"type", "string"}, {"enum", json::array({"before_amp", "after_amp"})}, {"description", "Drives and pitch usually go before the amp, delays and reverbs after it"}};
    json way{{"type", "string"}, {"enum", json::array({"earlier", "later"})}, {"description", "One place towards the guitar, or towards the output"}};
    json kind{{"type", "string"}, {"enum", json::array({"amp_models", "cabinets"})}, {"description", "What to list"}};
    json path{{"type", json::array({"string", "null"})}, {"description", "A path given by list_library; null = none"}};
    return json::array({
        tool("get_state", "Current sound", "The active preset, whether it has unsaved changes, and its whole chain with every setting.", none, {}, true),
        tool("list_effects", "Available effects", "Every effect that can be added, by category, with what it does and the real pedal it is inspired by.",
             {{"category", property("string", "Only this category: drive, delay, pitch, reverb, mod, dynamics or eq")}}, {}, true),
        tool("describe_effect", "Parameters of an effect", "The parameters of an effect: what each does, its range, unit, default and choices.",
             {{"type", property("string", "Effect id from list_effects, or a fixed stage: trim, gate, amp, cab, eq, output")}}, {"type"}, true),
        tool("list_presets", "Presets", "The presets, with their ids and folders; the factory ones come with JamZero and never change.", none, {}, true),
        tool("list_library", "Amp models and cabinets", "The amp model or cabinet files that set_amp_model and set_cabinet take.", {{"kind", kind}}, {"kind"}, true),
        tool("select_preset", "Choose a preset", "Makes a preset active. Refused while there are unsaved changes, unless discard_changes is true; ask the user first. "
             "Selecting the active preset again reverts its changes.",
             {{"id", property("string", "Preset id")}, {"discard_changes", property("boolean", "Lose the unsaved changes")}}, {"id"}, false),
        tool("add_effect", "Add an effect", "Adds an effect as the last one before or after the amp (4 places each), with its default settings but for `params`.",
             {{"type", property("string", "Effect id from list_effects")}, {"place", place}, {"params", params}}, {"type", "place"}, false),
        tool("remove_effect", "Remove an effect", "Takes an effect out of the chain.", {{"effect", property("string", "Its address: pre.N or post.N")}}, {"effect"}, false),
        tool("move_effect", "Move an effect", "Moves an effect one place; at the end of its zone it crosses the amp when there is room.",
             {{"effect", property("string", "Its address: pre.N or post.N")}, {"direction", way}}, {"effect", "direction"}, false),
        tool("set_effect_enabled", "Switch an effect", "Switches an effect or a stage of the chain on or off, keeping its settings.",
             {{"effect", effect}, {"enabled", property("boolean", "On or off")}}, {"effect", "enabled"}, false),
        tool("set_params", "Set parameters", "Sets parameters of one effect or stage. Nothing changes if one of them is wrong; values out of range are limited.",
             {{"effect", effect}, {"params", params}}, {"effect", "params"}, false),
        tool("set_amp_model", "Choose the amp", "Puts an amp model file in the chain; the amp's knobs take the values of the file.", {{"path", path}}, {"path"}, false),
        tool("set_cabinet", "Choose the cabinet", "Puts a cabinet file in the chain.", {{"path", path}}, {"path"}, false),
        tool("save_preset_as", "Save as a new preset", "Saves the current sound as a new preset and makes it active. Never overwrites one.",
             {{"name", property("string", "Name of the new preset, at most 64 characters")}}, {"name"}, false),
    });
}

struct ToolError {
    std::string message;
};

// The shortest decimal a float setting stands for (0.1, not 0.10000000149)
json number(float v) { return std::round(static_cast<double>(v) * 1000.0) / 1000.0; }

json paramValue(const domain::EffectParamState& p) {
    if (!p.labels.empty() && p.step > 0.0f) {
        const long i = std::lround((p.value - p.min) / p.step);
        if (i >= 0 && i < static_cast<long>(p.labels.size())) return p.labels[static_cast<size_t>(i)];
    }
    return number(p.value);
}

json effectJson(const domain::DeviceState& s, size_t row) {
    const domain::EffectState& e = s.effects[row];
    json params = json::object();
    for (const auto& p : e.params) params[p.key] = paramValue(p);
    json j{{"effect", control::effectAddress(s, static_cast<int>(row))}, {"type", e.slot ? e.type : e.id}, {"name", e.name}, {"enabled", e.enabled}, {"params", params}};
    if (!e.slot && e.id == "amp") j["model"] = s.modelPath.empty() ? json(nullptr) : json(s.modelPath);
    if (!e.slot && e.id == "cab") j["cabinet"] = s.cabinetPath.empty() ? json(nullptr) : json(s.cabinetPath);
    return j;
}

json stateJson(const domain::DeviceState& s) {
    json chain = json::array();
    for (size_t i = 0; i < s.effects.size(); ++i) {
        if (s.effects[i].slot && s.effects[i].type.empty()) continue;  // an empty place
        chain.push_back(effectJson(s, i));
    }
    json preset = nullptr;
    if (s.presetIndex >= 0 && s.presetIndex < static_cast<int>(s.presets.size())) {
        const auto& p = s.presets[static_cast<size_t>(s.presetIndex)];
        preset = {{"id", p.id}, {"name", p.name}};
    }
    return {{"mode", domain::deviceModeName(s.mode)}, {"preset", preset}, {"unsaved_changes", s.presetModified}, {"can_save", s.presetsWritable},
            {"volume_db", number(s.volumeDb)}, {"muted", s.muted}, {"chain", chain}};
}

json effectSummary(const control::EffectDescription& e) {
    json j{{"type", e.id}, {"name", e.name}, {"description", e.description}};
    if (!e.category.empty()) j["category"] = e.category;
    if (!e.inspiredBy.empty()) j["inspired_by"] = e.inspiredBy;
    return j;
}

void expect(const control::Result& r, const std::string& what) {
    if (r.ok()) return;
    std::string why = control::errorName(r.error);
    if (r.error == control::Error::Overloaded) why = "not enough processing power on this device: remove or switch off another effect first";
    if (r.error == control::Error::Unsupported) why = "not possible in this mode or on this device";
    if (r.error == control::Error::UnknownId) why = "nothing has that name; see get_state";
    if (r.error == control::Error::Failed) why = "the device could not do it; the sound did not change";
    throw ToolError{what + ": " + why};
}

std::string needString(const json& a, const char* key) {
    const auto it = a.find(key);
    if (it == a.end() || !it->is_string()) throw ToolError{std::string(key) + ": a string is needed"};
    return it->get<std::string>();
}

bool needBool(const json& a, const char* key) {
    const auto it = a.find(key);
    if (it == a.end() || !it->is_boolean()) throw ToolError{std::string(key) + ": true or false is needed"};
    return it->get<bool>();
}

// One parameter to set, checked against its description before anything changes
struct Setting {
    std::string key;
    float value;
};

// `P`: a parameter as the state or the description of an effect lists it
template <typename P>
std::vector<Setting> readSettings(const json& a, const std::vector<P>& known, const std::string& effect) {
    const auto it = a.find("params");
    if (it == a.end()) return {};
    if (!it->is_object()) throw ToolError{"params: an object of keys and values is needed"};
    std::vector<Setting> out;
    for (auto p = it->begin(); p != it->end(); ++p) {
        const auto found = std::find_if(known.begin(), known.end(), [&](const P& k) { return k.key == p.key(); });
        if (found == known.end()) {
            std::string keys;
            for (const P& k : known) keys += (keys.empty() ? "" : ", ") + k.key;
            throw ToolError{effect + " has no parameter " + std::string(p.key()) + (keys.empty() ? "; it has none" : "; it has: " + keys)};
        }
        if (p->is_number() && std::isfinite(p->template get<double>())) {
            const double v = p->template get<double>();
            out.push_back({found->key, static_cast<float>(std::clamp(v, static_cast<double>(found->min), static_cast<double>(found->max)))});
            continue;
        }
        const std::string label = p->is_string() ? p->template get<std::string>() : std::string();
        const auto choice = std::find(found->labels.begin(), found->labels.end(), label);
        if (choice == found->labels.end()) {
            std::string choices;
            for (const auto& l : found->labels) choices += (choices.empty() ? "" : ", ") + l;
            throw ToolError{found->key + ": " + (choices.empty() ? std::string("a number is needed") : "a number or one of: " + choices)};
        }
        out.push_back({found->key, found->min + found->step * static_cast<float>(choice - found->labels.begin())});
    }
    return out;
}

}  // namespace

const std::string& HttpRequest::header(const char* name) const {
    static const std::string none;
    const auto it = headers.find(name);
    return it == headers.end() ? none : it->second;
}

json McpService::callTool(const std::string& name, const json& a) {
    const auto state = api_.state();
    const auto known = [&](const std::string& type) {  // the effects of the device being driven, which may not be this computer's
        return std::any_of(state->effectTypes.begin(), state->effectTypes.end(), [&](const auto& t) { return t.id == type; });
    };
    const auto needChain = [&] {
        if (state->effects.empty()) throw ToolError{"there is no effect chain: the device is not in Guitar mode"};
    };
    const auto applyAll = [&](const std::string& effect, const std::vector<Setting>& settings) {
        for (const Setting& s : settings) expect(api_.setParam(effect + "." + s.key, s.value), effect + "." + s.key);
    };

    if (name == "get_state") return stateJson(*state);
    if (name == "list_effects") {
        const std::string category = member(a, "category");
        json effects = json::array(), fixed = json::array();
        const control::Description d = api_.describe();
        for (const auto& e : d.types) {
            if (known(e.id) && (category.empty() || e.category == category)) effects.push_back(effectSummary(e));
        }
        if (!category.empty()) {
            if (effects.empty()) throw ToolError{"no effect in the category " + category};
            return {{"effects", effects}};
        }
        for (const auto& e : d.fixed) fixed.push_back(effectSummary(e));
        return {{"effects", effects}, {"always_in_the_chain", fixed}};
    }
    if (name == "describe_effect") {
        const std::string type = needString(a, "type");
        const control::Description d = api_.describe();
        for (const auto* list : {&d.types, &d.fixed}) {
            for (const auto& e : *list) {
                if (e.id != type || (list == &d.types && !known(type))) continue;
                json j = effectSummary(e);
                j["params"] = json::array();
                for (const auto& p : e.params) {
                    json q{{"key", p.key}, {"name", p.name}, {"description", p.description}, {"min", number(p.min)}, {"max", number(p.max)}, {"step", number(p.step)}};
                    if (!p.unit.empty()) q["unit"] = p.unit;
                    if (!p.labels.empty()) q["choices"] = p.labels;
                    if (p.hasDefault) q["default"] = number(p.def);
                    j["params"].push_back(std::move(q));
                }
                return j;
            }
        }
        throw ToolError{"no effect " + type + "; see list_effects"};
    }
    if (name == "list_presets") {
        json presets = json::array();
        for (size_t i = 0; i < state->presets.size(); ++i) {
            const auto& p = state->presets[i];
            json j{{"id", p.id}, {"name", p.name}};
            if (!p.folder.empty()) j["folder"] = p.folder;
            if (p.factory) j["factory"] = true;
            if (static_cast<int32_t>(i) == state->presetIndex) j["active"] = true;
            presets.push_back(std::move(j));
        }
        return {{"presets", presets}};
    }
    if (name == "list_library") {
        const std::string kind = needString(a, "kind");
        if (kind != "amp_models" && kind != "cabinets") throw ToolError{"kind: amp_models or cabinets"};
        json files = json::array();
        for (const auto& f : kind == "cabinets" ? state->cabinets : state->models) files.push_back({{"path", f.path}, {"name", f.name}});
        return {{kind, files}};
    }
    if (name == "select_preset") {
        const std::string id = needString(a, "id");
        const bool discard = a.contains("discard_changes") && needBool(a, "discard_changes");
        if (control::findPreset(*state, id) < 0) throw ToolError{"no preset " + id + "; see list_presets"};
        if (state->presetModified && !discard) {
            throw ToolError{"the current preset has unsaved changes: save them with save_preset_as, or ask the user and pass discard_changes: true"};
        }
        expect(api_.selectPreset(id), "select_preset");
        return stateJson(*api_.state());
    }

    needChain();
    if (name == "add_effect") {
        const std::string type = needString(a, "type"), place = needString(a, "place");
        if (place != "before_amp" && place != "after_amp") throw ToolError{"place: before_amp or after_amp"};
        if (!known(type)) throw ToolError{"no effect " + type + "; see list_effects"};
        std::vector<Setting> settings;
        for (const auto& e : api_.describe().types) {
            if (e.id == type) settings = readSettings(a, e.params, type);
        }
        const auto zone = place == "before_amp" ? domain::EffectZone::BeforeAmp : domain::EffectZone::AfterAmp;
        for (size_t i = 0; i < state->effects.size(); ++i) {
            const auto& e = state->effects[i];
            if (!e.slot || !e.type.empty() || e.zone != zone) continue;
            const std::string address = control::effectAddress(*state, static_cast<int>(i));
            expect(api_.setEffectType(address, type), "add_effect");
            applyAll(address, settings);
            json j = stateJson(*api_.state());
            j["added"] = address;
            return j;
        }
        throw ToolError{"no room left there: 4 effects at most before and after the amp"};
    }
    if (name == "remove_effect" || name == "move_effect") {
        const std::string address = needString(a, "effect");
        const int row = control::findEffect(*state, address);
        if (row < 0 || !state->effects[static_cast<size_t>(row)].slot || state->effects[static_cast<size_t>(row)].type.empty()) {
            throw ToolError{address + " is not an added effect (pre.N or post.N); see get_state"};
        }
        if (name == "remove_effect") {
            expect(api_.setEffectType(address, ""), "remove_effect");
        } else {
            const std::string way = needString(a, "direction");
            if (way != "earlier" && way != "later") throw ToolError{"direction: earlier or later"};
            expect(api_.moveEffect(address, way == "earlier" ? -1 : 1), "move_effect");
        }
        return stateJson(*api_.state());
    }
    if (name == "set_effect_enabled" || name == "set_params") {
        const std::string address = needString(a, "effect");
        const int row = control::findEffect(*state, address);
        if (row < 0 || (state->effects[static_cast<size_t>(row)].slot && state->effects[static_cast<size_t>(row)].type.empty())) {
            throw ToolError{"nothing at " + address + "; see get_state"};
        }
        if (name == "set_params") {
            const auto settings = readSettings(a, state->effects[static_cast<size_t>(row)].params, address);
            if (settings.empty()) throw ToolError{"params: at least one is needed"};
            applyAll(address, settings);
        } else {
            expect(api_.enableEffect(address, needBool(a, "enabled")), "set_effect_enabled");
        }
        const auto after = api_.state();
        const int now = control::findEffect(*after, address);
        return now < 0 ? stateJson(*after) : effectJson(*after, static_cast<size_t>(now));
    }
    if (name == "set_amp_model" || name == "set_cabinet") {
        const auto it = a.find("path");
        const std::string path = it != a.end() && it->is_null() ? std::string() : needString(a, "path");
        const bool amp = name == "set_amp_model";
        const auto& files = amp ? state->models : state->cabinets;
        if (!path.empty() && std::none_of(files.begin(), files.end(), [&](const auto& f) { return f.path == path; })) {
            throw ToolError{"no file " + path + "; see list_library"};
        }
        expect(amp ? api_.setModel(path) : api_.setCabinet(path), name);
        return stateJson(*api_.state());
    }
    // save_preset_as, the last of the list
    const std::string preset = needString(a, "name");
    if (preset.empty() || preset.size() > 64) throw ToolError{"name: 1 to 64 characters"};
    if (!state->presetsWritable) throw ToolError{"presets cannot be saved on this device"};
    expect(api_.clonePreset(preset), "save_preset_as");
    return stateJson(*api_.state());
}

HttpReply McpService::handle(const HttpRequest& request, double now) {
    constexpr uint32_t kThisComputer = 0x7F000001;
    const std::string& origin = request.header("origin");
    if (!localHost(request.header("host")) || (!origin.empty() && !localOrigin(origin))) return rpcError(403, nullptr, kInvalidRequest, "only from this computer");
    if (request.path != "/mcp") return {404, ""};
    if (request.method != "POST") return {405, ""};
    if (!config_.password.empty()) {
        if (guard_.locked(kThisComputer, now)) return {429, ""};
        const std::string& given = request.header("authorization");
        if (!control::sameSecret(given, "Bearer " + config_.password)) {
            if (!given.empty()) guard_.failed(kThisComputer, now);
            return {401, ""};
        }
        guard_.succeeded(kThisComputer);
    }

    const json m = json::parse(request.body, nullptr, false);
    if (m.is_discarded()) return rpcError(400, nullptr, kParseError, "not JSON");
    const std::string method = member(m, "method");
    if (member(m, "jsonrpc") != "2.0" || method.empty()) return rpcError(400, nullptr, kInvalidRequest, "one JSON-RPC 2.0 request is needed");
    if (!m.contains("id")) return {202, ""};  // a notification
    const json id = m["id"];
    if (!id.is_string() && !id.is_number_integer()) return rpcError(400, nullptr, kInvalidRequest, "id: a string or an integer");
    const json params = m.contains("params") ? m["params"] : json::object();
    if (!params.is_object()) return rpcError(400, id, kInvalidParams, "params: an object");

    const json server{{"name", "jamzero"}, {"title", "JamZero"}, {"version", config_.version}};
    const json capabilities{{"tools", json::object()}};
    if (method == "initialize") {
        const std::string asked = member(params, "protocolVersion");
        std::string version = kLegacy[0];
        for (const char* v : kLegacy) {
            if (asked == v) version = v;
        }
        return rpcResult(id, {{"protocolVersion", version}, {"capabilities", capabilities}, {"serverInfo", server}, {"instructions", kInstructions}});
    }

    // The version of this request: in its _meta (and mirrored in a header) since 2026-07-28, in the header alone before
    const json meta = params.contains("_meta") ? params["_meta"] : json::object();
    const std::string inBody = member(meta, "io.modelcontextprotocol/protocolVersion");
    const std::string& inHeader = request.header("mcp-protocol-version");
    const std::string version = inBody.empty() ? inHeader : inBody;
    const bool legacy = version.empty() || std::any_of(std::begin(kLegacy), std::end(kLegacy), [&](const char* v) { return version == v; });
    if (!inBody.empty() && inBody != inHeader) return rpcError(400, id, kHeaderMismatch, "Header mismatch: MCP-Protocol-Version is not the version of the body");
    if (!legacy && version != kModern) {
        json supported = json::array({kModern});
        for (const char* v : kLegacy) supported.push_back(v);
        return rpcError(400, id, kUnsupportedVersion, "Unsupported protocol version", {{"supported", supported}, {"requested", version}});
    }
    const std::string name = member(params, "name");
    if (!legacy) {
        const auto client = meta.is_object() ? meta.find("io.modelcontextprotocol/clientCapabilities") : meta.end();
        if (inBody.empty() || client == meta.end() || !client->is_object()) {
            return rpcError(400, id, kInvalidParams, "_meta: protocolVersion and clientCapabilities are needed");
        }
        if (request.header("mcp-method") != method) return rpcError(400, id, kHeaderMismatch, "Header mismatch: Mcp-Method is not the method of the body");
        if (method == "tools/call" && (request.headers.count("mcp-name") == 0 || decodeHeader(request.header("mcp-name")) != name)) {
            return rpcError(400, id, kHeaderMismatch, "Header mismatch: Mcp-Name is not the name in the body");
        }
    }
    const auto complete = [&](json result, bool cacheable) {
        if (!legacy) {
            result["resultType"] = "complete";
            result["_meta"] = {{"io.modelcontextprotocol/serverInfo", server}};
            if (cacheable) result["ttlMs"] = 300000, result["cacheScope"] = "public";
        }
        return rpcResult(id, std::move(result));
    };

    if (method == "server/discover" && !legacy) {
        return complete({{"supportedVersions", json::array({kModern})}, {"capabilities", capabilities}, {"instructions", kInstructions}}, true);
    }
    if (method == "ping" && legacy) return rpcResult(id, json::object());
    if (method == "tools/list") return complete({{"tools", toolList()}}, true);
    if (method == "tools/call") {
        const json tools = toolList();
        const auto found = std::find_if(tools.begin(), tools.end(), [&](const json& t) { return t["name"] == name; });
        if (found == tools.end()) return rpcError(legacy ? 200 : 400, id, kInvalidParams, "Unknown tool: " + name);
        const json arguments = params.contains("arguments") ? params["arguments"] : json::object();
        json content;
        bool failed = false;
        try {
            if (!arguments.is_object()) throw ToolError{"arguments: an object is needed"};
            const json& schema = (*found)["inputSchema"];
            for (auto it = arguments.begin(); it != arguments.end(); ++it) {
                if (!schema.contains("properties") || !schema["properties"].contains(it.key())) throw ToolError{"unknown argument " + std::string(it.key())};
            }
            content = text(callTool(name, arguments));
        } catch (const ToolError& e) {
            content = e.message;
            failed = true;
        }
        return complete({{"content", json::array({{{"type", "text"}, {"text", content}}})}, {"isError", failed}}, false);
    }
    return rpcError(legacy ? 200 : 404, id, kMethodNotFound, "Method not found: " + method);
}

}  // namespace jamzero::desktop
