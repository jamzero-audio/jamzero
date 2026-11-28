#include <doctest.h>

#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <string>

#include <nlohmann/json.hpp>

#include "jamzero/dsp/stage_effect.hpp"
#include "jamzero/config/documents.hpp"

using namespace jamzero::config;
using json = nlohmann::json;

namespace {

json loadJson(const std::string& path) {
    std::ifstream in(path);
    REQUIRE_MESSAGE(in.good(), path);
    std::stringstream ss;
    ss << in.rdbuf();
    const json doc = json::parse(ss.str(), nullptr, false);
    REQUIRE_MESSAGE(!doc.is_discarded(), path);
    return doc;
}

// Resolves local "#/$defs/x" references
const json& resolve(const json& root, const json& node) {
    if (!node.contains("$ref")) return node;
    const std::string ref = node["$ref"].get<std::string>();
    REQUIRE(ref.rfind("#/$defs/", 0) == 0);
    return root["$defs"][ref.substr(8)];
}

// Every property path the schema declares; array items are written as "/*"
void schemaKeys(const json& root, const json& node, const std::string& path, std::set<std::string>& out) {
    const json& n = resolve(root, node);
    if (n.contains("properties")) {
        for (auto it = n["properties"].begin(); it != n["properties"].end(); ++it) {
            out.insert(path + "/" + it.key());
            schemaKeys(root, it.value(), path + "/" + it.key(), out);
        }
    }
    if (n.contains("items")) schemaKeys(root, n["items"], path + "/*", out);
}

// Every key path used by an example document
void exampleKeys(const json& value, const std::string& path, std::set<std::string>& out) {
    if (value.is_object()) {
        for (auto it = value.begin(); it != value.end(); ++it) {
            out.insert(path + "/" + it.key());
            exampleKeys(it.value(), path + "/" + it.key(), out);
        }
    } else if (value.is_array()) {
        for (const json& item : value) exampleKeys(item, path + "/*", out);
    }
}

// Adds an unknown key to every object of the document, one at a time, and expects the parser to refuse each one
template <typename Parse>
void checkUnknownKeysRejected(const json& doc, Parse parse) {
    std::vector<std::string> pointers;
    std::function<void(const json&, const std::string&)> walk = [&](const json& v, const std::string& p) {
        if (v.is_object()) {
            pointers.push_back(p);
            for (auto it = v.begin(); it != v.end(); ++it) walk(it.value(), p + "/" + it.key());
        } else if (v.is_array()) {
            for (size_t i = 0; i < v.size(); ++i) walk(v[i], p + "/" + std::to_string(i));
        }
    };
    walk(doc, "");
    for (const std::string& p : pointers) {
        json copy = doc;
        json& target = p.empty() ? copy : copy[json::json_pointer(p)];
        target["unexpected_key"] = 1;
        CAPTURE(p);
        CHECK_FALSE(parse(copy.dump()));
    }
}

}  // namespace

TEST_CASE("Schemas and parsers accept exactly the same keys") {
    struct Case {
        const char* file;
        bool (*parse)(const std::string&);
    };
    const Case cases[] = {
        {"schemas/config.schema.json",
         [](const std::string& t) { DeviceConfig c; return parseDeviceConfig(t, PackageLimits{}, c, nullptr); }},
        {"schemas/preset.schema.json",
         [](const std::string& t) { PresetDoc p; return parsePreset(t, PackageLimits{}, p, nullptr); }},
    };

    for (const Case& c : cases) {
        CAPTURE(c.file);
        const json schema = loadJson(c.file);
        REQUIRE(schema.contains("examples"));
        REQUIRE(schema["examples"].size() == 1);
        const json& example = schema["examples"][0];
        // The preset example uses every stage type, the Fuzz Factory included
        if (!jamzero::dsp::stageTypeBuilt(jamzero::dsp::StageType::FuzzFactory) && std::string(c.file).find("preset") != std::string::npos) continue;

        // The documented example is a real, valid document
        CHECK(c.parse(example.dump()));

        // Same keys on both sides (the example uses every property of its schema)
        // (stage keys are checked over both zones together: each effect type has keys of its own and a zone holds only four stages)
        std::set<std::string> declared, used;
        schemaKeys(schema, schema, "", declared);
        exampleKeys(example, "", used);
        const auto zoneless = [](const std::set<std::string>& in) {
            std::set<std::string> out;
            for (std::string k : in) {
                for (const char* zone : {"/stages/pre/", "/stages/post/"}) {
                    const size_t at = k.find(zone);
                    if (at == 0) k.replace(0, std::string(zone).size(), "/stages/zone/");
                }
                out.insert(k);
            }
            return out;
        };
        CHECK(zoneless(declared) == zoneless(used));

        // And the parser refuses anything beyond them
        checkUnknownKeysRejected(example, c.parse);
    }
}

TEST_CASE("Schemas declare the same limits as the parser") {
    const json config = loadJson("schemas/config.schema.json");
    const PackageLimits limits;
    CHECK(config["properties"]["presets"]["maxItems"] == limits.maxPresets);
    CHECK(config["properties"]["rooms"]["maxItems"] == limits.maxRooms);
    CHECK(config["properties"]["rooms"]["items"]["properties"]["peers"]["maxItems"] == limits.maxPeersPerRoom);
}
