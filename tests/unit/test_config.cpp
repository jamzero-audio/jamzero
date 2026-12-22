#include <doctest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "jamzero/config/authoring.hpp"
#include "jamzero/config/documents.hpp"
#include "jamzero/config/package.hpp"
#include "jamzero/config/paths.hpp"
#include "jamzero/config/prepared_preset.hpp"
#include "jamzero/config/wav_ir.hpp"
#include "jamzero/guitar/effect_table.hpp"
#include "jamzero/guitar/neural_model.hpp"
#include "jamzero/guitar/offline.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/reference_models.hpp"
#include "jamzero/testkit/wav.hpp"
#include "package_fixtures.hpp"

using namespace jamzero;
using namespace jamzero::config;
using jamzero::testing::PackageBuilder;
using jamzero::testing::loadFixtureBytes;
using jamzero::testing::loadFixtureText;
using jamzero::testing::loadFixtureWav;
using jamzero::testing::makeStandardPackage;

namespace {

std::string replaceOnce(std::string text, const std::string& from, const std::string& to) {
    const size_t pos = text.find(from);
    REQUIRE_MESSAGE(pos != std::string::npos, "test bug: '" << from << "' not found");
    text.replace(pos, from.size(), to);
    return text;
}

// Loads a package and returns the report; `pkg` is filled on success
bool load(PackageBuilder& builder, PackageReport& report, LoadedPackage* pkg = nullptr, PackageLimits limits = {}) {
    LoadedPackage local;
    return loadPackage(builder.source, limits, pkg ? *pkg : local, report);
}

bool errorMentions(const PackageReport& r, const std::string& text) { return r.message().find(text) != std::string::npos; }

// Standard package with one file replaced
PackageBuilder packageWith(const std::string& path, const std::string& content) {
    PackageBuilder b;
    makeStandardPackage(b);
    b.source.add(path, content);
    return b;
}

PackageBuilder packageWithConfig(const std::string& from, const std::string& to) {
    return packageWith("config.json", replaceOnce(testing::kStandardConfig, from, to));
}

PackageBuilder packageWithPreset(const std::string& from, const std::string& to) {
    return packageWith("presets/clean.json", replaceOnce(testing::kCleanPreset, from, to));
}

}  // namespace

TEST_CASE("Package paths must be plain relative paths") {
    for (const char* ok : {"config.json", "presets/clean.json", "impulses/a b-c_d.wav", "a/b/c/d.json",
                           "models/Blues/JCM800 (crunch) [v2] +6dB, Tom's #1 & co!.nam"}) {
        CAPTURE(ok);
        CHECK(validatePackagePath(ok, 128));
    }
    for (const char* bad : {"", "/etc/passwd", "../x.json", "a/../b.json", "a/./b.json", "a//b.json", "a\\b.json",
                            "C:/x.json", "dir/", "a/b/..", " lead.json", "trail.json.", "ctl\x01.json", "uni\xC3\xA9.json",
                            "semi;colon.json", "stream:name.json", "star*.json", "q?.json", "pct%20.json", "pipe|.json", "quote\".json"}) {
        CAPTURE(bad);
        CHECK_FALSE(validatePackagePath(bad, 128));
    }
    CHECK_FALSE(validatePackagePath(std::string(129, 'a'), 128));
    CHECK(hasExtension("a/B.WAV", ".wav"));
    CHECK_FALSE(hasExtension("a.wav.exe", ".wav"));
    CHECK(validateIdentifier("british-crunch"));
    CHECK_FALSE(validateIdentifier("-lead"));
    CHECK_FALSE(validateIdentifier("Upper"));
    CHECK_FALSE(validateIdentifier(""));
    CHECK(jsonNestingDepth(R"({"a":[{"b":"}]]]"}]})") == 3);
}

TEST_CASE("A valid package loads and reports estimates") {
    PackageBuilder b;
    makeStandardPackage(b);
    PackageReport report;
    LoadedPackage pkg;
    REQUIRE_MESSAGE(load(b, report, &pkg), report.message());
    CHECK(report.warnings.empty());

    CHECK(pkg.config.name == "Guitar Node A");
    CHECK(pkg.config.mode == domain::DeviceMode::Guitar);
    CHECK(pkg.config.audio.blockFrames == 64);
    CHECK(pkg.config.audio.outputGainDb == doctest::Approx(-6.0f));
    REQUIRE(pkg.config.presets.size() == 2);
    CHECK(pkg.config.activePresetId == "clean");
    REQUIRE(pkg.presets.size() == 2);
    CHECK(pkg.presets[0].settings.inputTrimDb == doctest::Approx(-2.0f));
    CHECK(pkg.presets[0].impulseNormalize);
    CHECK(pkg.presets[1].settings.gateEnabled);
    CHECK(pkg.presets[1].settings.gate.thresholdDb == doctest::Approx(-55.0f));
    CHECK_FALSE(pkg.presets[0].settings.gateEnabled);

    REQUIRE(pkg.config.rooms.size() == 1);
    const auto& peers = pkg.config.rooms[0].peers;
    REQUIRE(peers.size() == 2);
    CHECK(peers[0].ipv4 == ((10u << 24) | 2u));
    CHECK(peers[0].port == 9000);
    CHECK(peers[0].hasSend);
    CHECK(peers[0].receiveSink == 11);
    CHECK_FALSE(peers[1].hasSend);
    CHECK(peers[1].channels == 2);

    REQUIRE(report.presets.size() == 2);
    CHECK(report.presets[0].cost.macsPerSample > 0.0);
    CHECK(report.presets[1].cost.macsPerSample > report.presets[0].cost.macsPerSample);
    CHECK(report.presets[0].cost.totalBytes() > 0);
    CHECK(report.peakBytes == report.presets[0].cost.totalBytes() + report.presets[1].cost.totalBytes());
}

TEST_CASE("Missing, damaged and oversized files are rejected") {
    PackageReport report;
    {
        PackageBuilder b;
        makeStandardPackage(b);
        b.source.remove("config.json");
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "config.json"));
    }
    {
        PackageBuilder b = packageWith("config.json", "{not json");
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "invalid JSON"));
    }
    {
        // A model that no longer parses
        PackageBuilder b;
        makeStandardPackage(b);
        b.source.find("models/clean-amp.json")->resize(100);
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "models/clean-amp.json"));
    }
    {
        // Truncated file
        PackageBuilder b;
        makeStandardPackage(b);
        b.source.find("impulses/clean-cab.wav")->resize(40);
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "impulses/clean-cab.wav"));
    }
    {
        // Referenced file that does not exist
        PackageBuilder b;
        makeStandardPackage(b);
        b.source.remove("presets/crunch.json");
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "presets/crunch.json"));
    }
    {
        // A file larger than its limit is refused
        PackageBuilder big;
        makeStandardPackage(big);
        PackageLimits tight;
        tight.maxImpulseBytes = 100;
        CHECK_FALSE(load(big, report, nullptr, tight));
        CHECK_MESSAGE(errorMentions(report, "impulses/clean-cab.wav"), report.message());
    }
}

TEST_CASE("Referenced paths cannot leave the package or name other file types") {
    PackageReport report;
    const char* paths[] = {"../evil.json", "/evil.json", "presets/../../evil.json", "presets/run.exe"};
    for (const char* path : paths) {
        CAPTURE(path);
        PackageBuilder b = packageWithConfig("\"path\": \"presets/crunch.json\"", std::string("\"path\": \"") + path + "\"");
        CHECK_FALSE(load(b, report));
    }
}

TEST_CASE("Configuration values are validated") {
    PackageReport report;
    struct Case {
        const char* from;
        const char* to;
        const char* expect;
    };
    const Case cases[] = {
        {"\"schema_version\": 1", "\"schema_version\": 9", "incompatible schema version 9"},
        {"\"mode\": \"guitar\"", "\"mode\": \"karaoke\"", "/device/mode"},
        {"\"mode\": \"guitar\"", "\"mode\": 3", "/device/mode"},
        {"\"sample_rate\": 48000", "\"sample_rate\": 44100", "/audio/sample_rate"},
        {"\"bit_depth\": 24", "\"bit_depth\": 20", "/audio/bit_depth"},
        {"\"block_frames\": 64", "\"block_frames\": 100", "power of two"},
        {"\"block_frames\": 64", "\"block_frames\": 4096", "/audio/block_frames"},
        {"\"output_gain_db\": -6", "\"output_gain_db\": 40", "/audio/output_gain_db"},
        {"\"output_gain_db\": -6", "\"output_gain_db\": \"loud\"", "expected a number"},
        {"\"latency_ms\": 10", "\"latency_ms\": 0", "/aoo/latency_ms"},
        {"\"room\": \"studio\", \"auto", "\"room\": \"nowhere\", \"auto", "unknown room"},
        {"\"room\": \"studio\", \"auto", "\"room\": \"Bad Room\", \"auto", "identifier"},
        {"\"address\": \"10.0.0.2:9000\"", "\"address\": \"10.0.0.256:9000\"", "IPv4"},
        {"\"address\": \"10.0.0.2:9000\"", "\"address\": \"10.0.0.2\"", "missing port"},
        {"\"address\": \"10.0.0.2:9000\"", "\"address\": \"10.0.0.2:0\"", "invalid port"},
        {"\"address\": \"10.0.0.2:9000\"", "\"address\": \"host.example:9000\"", "IPv4"},
        {"\"address\": \"10.0.0.2:9000\"", "\"address\": \"auto\"", "IPv4"},
        {"\"address\": \"10.0.0.2:9000\"", "\"address\": \"auto:0\"", "invalid port"},
        {"\"address\": \"10.0.0.2:9000\"", "\"address\": \"auto:9000x\"", "invalid port"},
        {"\"address\": \"10.0.0.2:9000\"", "\"address\": \"auto:9000\"", "learned from the room"},
        {"\"receive_sink\": 11", "\"receive_sink\": 12", "used by two peers"},
        {"\"receive_sink\": 11", "\"receive_sink\": 70000", "/receive_sink"},
        {"\"channels\": 2", "\"channels\": 3", "/channels"},
        {"\"pan\": 0.2", "\"pan\": 2", "/pan"},
        {"\"brightness_percent\": 70", "\"brightness_percent\": 0", "/ui/brightness_percent"},
        {"\"theme\": \"dark\"", "\"theme\": \"neon\"", "expected dark or light"},
        {"\"monitor\": {\"local\": true", "\"monitor\": {\"loud\": true", "unknown key"},
        {"\"auto_join\": true", "\"auto_join\": \"yes\"", "expected true or false"},
        {"\"preset\": {\"id\": \"clean\", \"path\": \"presets/clean.json\"},", "\"preset\": {\"id\": \"clean\", \"path\": \"presets/crunch.json\"},",
         "two different paths"},
        {"\"path\": \"presets/crunch.json\"}\n  ]", "\"path\": \"presets/clean.json\"}\n  ]", "used by two presets"},
        {"presets/clean.json\"},\n    {", "presets/clean.json\"},\n    {\"id\": \"clean\", \"path\": \"presets/clean.json\"},\n    {", "duplicate preset id"},
        {"\"path\": \"presets/crunch.json\"", "\"path\": \"../crunch.json\"", "path traversal"},
        {"\"path\": \"presets/crunch.json\"", "\"path\": \"presets/crunch.txt\"", ".json"},
        {"\"id\": \"crunch\"", "\"id\": \"CRUNCH\"", "identifier"},
        {"\"device\"", "\"devise\"", "unknown key"},
    };
    for (const Case& c : cases) {
        CAPTURE(c.from);
        CAPTURE(c.to);
        PackageBuilder b = packageWithConfig(c.from, c.to);
        CHECK_FALSE(load(b, report));
        CHECK_MESSAGE(errorMentions(report, c.expect), report.message());
        CHECK(errorMentions(report, "config.json"));
    }
}

TEST_CASE("A room peer can be found on the local network") {
    PackageBuilder b = packageWithConfig("\"address\": \"10.0.0.2:9000\", \"send_sink\": 1,", "\"address\": \"auto:9100\",");
    PackageReport report;
    LoadedPackage pkg;
    REQUIRE_MESSAGE(load(b, report, &pkg), report.message());
    const auto& peer = pkg.config.rooms[0].peers[0];
    CHECK(peer.discover);
    CHECK(peer.ipv4 == 0);
    CHECK(peer.port == 9100);
    CHECK_FALSE(pkg.config.rooms[0].peers[1].discover);
}

TEST_CASE("Preset values are validated") {
    PackageReport report;
    struct Case {
        const char* from;
        const char* to;
        const char* expect;
    };
    const Case cases[] = {
        {"\"input_trim_db\": -2", "\"input_trim_db\": -90", "/input_trim_db"},
        {"\"output_gain_db\": -3", "\"output_gain_db\": 99", "/output_gain_db"},
        {"\"processors\": {\"gate\": false}", "\"processors\": {\"fuzz\": true}", "unknown key"},
        {"\"processors\": {\"gate\": false}", "\"processors\": {\"gate\": 1}", "expected true or false"},
        {"\"model\": {\"path\": \"models/clean-amp.json\"}", "\"model\": {\"path\": \"models/clean-amp.wav\"}", ".json"},
        {"\"model\": {\"path\": \"models/clean-amp.json\"}", "\"model\": {\"path\": \"models/clean-amp.json\", \"activation\": \"warp\"}", "fast or accurate"},
        {"\"id\": \"clean\"", "\"id\": \"other\"", "does not match"},
        {"\"normalize\": true", "\"normalize\": 1", "expected true or false"},
        {"\"schema_version\": 1", "\"schema_version\": 0", "incompatible"},
        {"\"processors\": {\"gate\": false}", "\"gate\": {\"threshold_db\": 12}", "/gate/threshold_db"},
        {"\"processors\": {\"gate\": false}", "\"eq\": {\"bands\": []}", "exactly 3 bands"},
        {"\"processors\": {\"gate\": false}", "\"eq\": {\"bands\": [{\"gain_db\": 40},{},{}]}", "gain_db"},
        {"\"processors\": {\"gate\": false}", "\"stages\": {\"pre\": [{\"type\": \"flanger\"}]}", "unknown effect type"},
        {"\"processors\": {\"gate\": false}", "\"stages\": {\"pre\": [{\"type\": \"pitch\", \"params\": {\"interval_1\": 40}}]}", "interval_1"},
        {"\"processors\": {\"gate\": false}", "\"stages\": {\"pre\": [{\"type\": \"pitch\", \"params\": {\"time_ms\": 40}}]}", "unknown key"},
        {"\"processors\": {\"gate\": false}", "\"stages\": {\"mid\": []}", "unknown key"},
        {"\"processors\": {\"gate\": false}",
         "\"stages\": {\"post\": [{\"type\": \"pitch\"},{\"type\": \"pitch\"},{\"type\": \"pitch\"},{\"type\": \"pitch\"},{\"type\": \"pitch\"}]}", "/stages/post"},
        {"\"cabinet\": {\"path\": \"impulses/clean-cab.wav\", \"normalize\": true}", "\"cabinet\": {\"path\": \"impulses/missing.wav\"}",
         "impulses/missing.wav"},
    };
    for (const Case& c : cases) {
        CAPTURE(c.from);
        CAPTURE(c.to);
        PackageBuilder b = packageWithPreset(c.from, c.to);
        CHECK_FALSE(load(b, report));
        CHECK_MESSAGE(errorMentions(report, c.expect), report.message());
    }

    // A processor cannot be enabled without its file
    PackageBuilder noModel = packageWith("presets/clean.json", R"({"schema_version":1,"id":"clean","processors":{"amp":true}})");
    CHECK_FALSE(load(noModel, report));
    CHECK(errorMentions(report, "enabled without a model"));
    PackageBuilder noCab = packageWith("presets/clean.json", R"({"schema_version":1,"id":"clean","processors":{"cabinet":true}})");
    CHECK_FALSE(load(noCab, report));
    CHECK(errorMentions(report, "without a cabinet"));

    // A preset without model or cabinet is valid: it only trims and attenuates
    PackageBuilder bare = packageWith("presets/clean.json", R"({"schema_version":1,"id":"clean","output_gain_db":-3})");
    CHECK_MESSAGE(load(bare, report), report.message());
}

TEST_CASE("A preset sets the knobs of a model that has knobs and takes the others from the model file") {
    PackageBuilder b;
    testing::makeKnobAmpPackage(b);
    PackageReport report;
    LoadedPackage pkg;
    REQUIRE_MESSAGE(load(b, report, &pkg), report.message());

    // The networks have no knobs: their amp row stays empty
    CHECK(pkg.presets[0].settings.amp.count == 0);
    const guitar::GuitarPreset& s = pkg.presets[1].settings;
    const guitar::EffectInfo& info = guitar::ampKnobsInfo();
    REQUIRE(s.amp.count == info.paramCount);
    CHECK(info.paramCount == 20);
    CHECK(info.mainParams == 6);
    auto knob = [&](const std::string& key) {
        for (int i = 0; i < info.paramCount; ++i) {
            if (key == info.params[i].key) return s.amp.values[static_cast<size_t>(i)];
        }
        FAIL("no knob " << key);
        return 0.0f;
    };
    CHECK(knob("gain") == 3.0f);                         // the preset
    CHECK(knob("volume") == -6.0f);
    CHECK(knob("bass") == doctest::Approx(0.0f));        // the profile: noon
    CHECK(knob("tube_shape") == doctest::Approx(3.28125f));

    // The amp row of the effect list is the knobs, in the order of the table
    const std::vector<guitar::EffectEntry> layout = guitar::effectLayout(s);
    int ampRow = -1;
    for (size_t i = 0; i < layout.size(); ++i) {
        if (layout[i].kind == guitar::EntryKind::Core && layout[i].index == static_cast<int>(guitar::CoreEffect::Amp)) ampRow = static_cast<int>(i);
    }
    REQUIRE(ampRow >= 0);
    CHECK(guitar::effectInfo(s, ampRow).paramCount == 20);
    CHECK(std::string(guitar::effectInfo(s, ampRow).params[0].name) == "Gain");
    CHECK(guitar::effectParam(s, ampRow, 0) == 3.0f);
    CHECK(guitar::effectInfo(pkg.presets[0].settings, ampRow).paramCount == 0);

    // Saved, every knob is in the file and reads back
    const std::string text = serializePreset(pkg.presets[1]);
    PresetDoc back;
    std::string error;
    REQUIRE_MESSAGE(parsePreset(text, PackageLimits{}, back, &error), error);
    CHECK(back.settings.amp.fromPreset == (1u << 20) - 1u);
    for (int i = 0; i < info.paramCount; ++i) CHECK(back.settings.amp.values[static_cast<size_t>(i)] == doctest::Approx(s.amp.values[static_cast<size_t>(i)]));
    CHECK(serializePreset(pkg.presets[0]).find("knobs") == std::string::npos);

    // Bad knobs are refused with their location
    struct Case {
        const char* knobs;
        const char* expect;
    };
    const Case cases[] = {
        {R"({"gain": 11})", "/model/knobs/gain"},
        {R"({"volume": -40})", "/model/knobs/volume"},
        {R"({"reverb": 1})", "unknown key"},
        {R"({"gain": "high"})", "/model/knobs/gain"},
        {R"([3])", "/model/knobs"},
    };
    for (const Case& c : cases) {
        CAPTURE(c.knobs);
        PackageBuilder bad;
        testing::makeKnobAmpPackage(bad);
        bad.add("presets/crunch.json", replaceOnce(testing::kKnobAmpPreset, R"({"gain": 3, "volume": -6})", c.knobs));
        CHECK_FALSE(load(bad, report));
        CHECK_MESSAGE(errorMentions(report, c.expect), report.message());
    }

    // Knobs on a model that has none
    PackageBuilder network = packageWithPreset("\"model\": {\"path\": \"models/clean-amp.json\"}", "\"model\": {\"path\": \"models/clean-amp.json\", \"knobs\": {\"gain\": 5}}");
    CHECK_FALSE(load(network, report));
    CHECK_MESSAGE(errorMentions(report, "this model has none"), report.message());
}

TEST_CASE("Models and impulse responses are validated against the device") {
    PackageReport report;

    // Model trained at another sample rate
    std::string nam = loadFixtureText("nam_a2_lite.nam");
    const size_t rateAt = nam.find("\"sample_rate\":48000");
    REQUIRE(rateAt != std::string::npos);
    nam.replace(rateAt, 19, "\"sample_rate\":44100");
    PackageBuilder wrongRate = packageWith("models/clean-amp.json", nam);
    CHECK_FALSE(load(wrongRate, report));
    CHECK(errorMentions(report, "trained at 44100"));

    // Corrupt model
    PackageBuilder badModel = packageWith("models/clean-amp.json", "{\"in_shape\":[null,null,1],\"layers\":[]}");
    CHECK_FALSE(load(badModel, report));
    CHECK(errorMentions(report, "models/clean-amp.json"));

    // Unsupported architecture size and oversized model
    PackageLimits small;
    small.maxModelBytes = 2000;
    PackageBuilder ok;
    makeStandardPackage(ok);
    CHECK_FALSE(load(ok, report, nullptr, small));
    CHECK_MESSAGE(errorMentions(report, "models/clean-amp.json"), report.message());

    // Impulse responses
    testkit::WavData ir;
    ir.sampleRate = 44100;
    ir.channels = {std::vector<float>(200, 0.1f)};
    PackageBuilder wrongIrRate;
    makeStandardPackage(wrongIrRate);
    wrongIrRate.source.add("impulses/clean-cab.wav", testkit::serializeWav(ir, testkit::WavFormat::Pcm16));
    CHECK_FALSE(load(wrongIrRate, report));
    CHECK(errorMentions(report, "44100 Hz"));

    ir.sampleRate = 48000;
    ir.channels = {std::vector<float>(9000, 0.1f)};
    PackageBuilder tooLong;
    makeStandardPackage(tooLong);
    tooLong.source.add("impulses/clean-cab.wav", testkit::serializeWav(ir, testkit::WavFormat::Pcm16));
    CHECK_FALSE(load(tooLong, report));
    CHECK(errorMentions(report, "too long"));

    ir.channels = {std::vector<float>(200, 0.0f)};
    PackageBuilder silent;
    makeStandardPackage(silent);
    silent.source.add("impulses/clean-cab.wav", testkit::serializeWav(ir, testkit::WavFormat::Pcm16));
    CHECK_FALSE(load(silent, report));
    CHECK(errorMentions(report, "silent"));

    PackageBuilder notWav;
    makeStandardPackage(notWav);
    notWav.source.add("impulses/clean-cab.wav", "this is not a wav file at all");
    CHECK_FALSE(load(notWav, report));
    CHECK(errorMentions(report, "RIFF"));
}

TEST_CASE("Mode and memory requirements are enforced") {
    PackageReport report;
    PackageBuilder noPreset;
    noPreset.add("config.json", R"({"schema_version":1,"device":{"mode":"guitar"}})");
    CHECK_FALSE(load(noPreset, report));
    CHECK(errorMentions(report, "needs at least one preset"));

    // The same package is fine in audio mode, which needs no neural processing
    PackageBuilder audioOnly;
    audioOnly.add("config.json", R"({"schema_version":1,"device":{"mode":"audio"}})");
    CHECK_MESSAGE(load(audioOnly, report), report.message());
    CHECK(report.presets.empty());

    PackageBuilder b;
    makeStandardPackage(b);
    PackageLimits tiny;
    tiny.memoryBudgetBytes = 1024;
    CHECK_FALSE(load(b, report, nullptr, tiny));
    CHECK(errorMentions(report, "budget is 1024"));
}

TEST_CASE("Invalid JSON documents are rejected without crashing") {
    PackageReport report;
    for (const char* text : {"", "{", "[]", "null", "{\"schema_version\":1,\"audio\":[]}", "{\"schema_version\":\"1\"}",
                             "{\"schema_version\":1,\"device\":{\"name\":5}}", "\xFF\xFE garbage"}) {
        CAPTURE(text);
        PackageBuilder b = packageWith("config.json", text);
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "config.json"));
    }

    // Excessive nesting is refused before parsing
    std::string deep = "{\"schema_version\":1,\"ui\":";
    for (int i = 0; i < 40; ++i) deep += "[";
    for (int i = 0; i < 40; ++i) deep += "]";
    deep += "}";
    PackageBuilder nested = packageWith("config.json", deep);
    CHECK_FALSE(load(nested, report));
    CHECK(errorMentions(report, "nested deeper"));

    // Oversized document
    PackageBuilder bloated = packageWith("config.json", "{\"schema_version\":1,\"device\":{\"name\":\"" + std::string(300000, 'x') + "\"}}");
    CHECK_FALSE(load(bloated, report));
    CHECK(errorMentions(report, "config.json"));
}

TEST_CASE("Random corruption never crashes the loader and is never accepted silently") {
    PackageBuilder base;
    makeStandardPackage(base);
    const std::vector<std::string> targets = {"config.json", "presets/clean.json", "models/clean-amp.json", "impulses/clean-cab.wav"};

    uint64_t seed = 12345;
    const auto next = [&seed] {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<uint32_t>(seed >> 33);
    };

    size_t accepted = 0, rejected = 0;
    for (const std::string& target : targets) {
        const std::vector<uint8_t> original = *base.source.find(target);
        for (int i = 0; i < 120; ++i) {
            std::vector<uint8_t> mutated = original;
            switch (i % 4) {
                case 0: mutated.resize(next() % (mutated.size() + 1)); break;          // truncate
                case 1: mutated[next() % mutated.size()] ^= static_cast<uint8_t>(1u << (next() % 8)); break;  // bit flip
                case 2: mutated[next() % mutated.size()] = static_cast<uint8_t>(next()); break;               // byte
                default:
                    for (int k = 0; k < 8; ++k) mutated[next() % mutated.size()] = static_cast<uint8_t>(next());
            }
            PackageBuilder b;
            makeStandardPackage(b);
            b.source.add(target, mutated);
            PackageReport report;
            LoadedPackage pkg;
            if (load(b, report, &pkg)) {
                ++accepted;
                // An accepted package must be fully usable
                for (size_t p = 0; p < pkg.presets.size(); ++p) {
                    PreparedPreset prepared;
                    std::string err;
                    CHECK_MESSAGE(preparePreset(b.source, pkg, p, prepared, &err), err);
                }
            } else {
                ++rejected;
                CHECK_FALSE(report.errors.empty());
            }
        }
    }
    CHECK(rejected > 50);
    CAPTURE(accepted);
}

TEST_CASE("A prepared preset reproduces the reference chain and installs atomically") {
    PackageBuilder b;
    makeStandardPackage(b);
    PackageReport report;
    LoadedPackage pkg;
    REQUIRE_MESSAGE(load(b, report, &pkg), report.message());

    const uint32_t rate = pkg.config.audio.sampleRate;
    const auto di = loadFixtureWav("di_pluck.wav");
    // The crunch preset: the NAM model, then a direct convolution with its cabinet
    auto model = guitar::loadNeuralModel(loadFixtureText("nam_a2_lite.nam"));
    REQUIRE(model != nullptr);
    testkit::Signal amp(di.size());
    for (size_t pos = 0; pos < di.size(); pos += 64) {
        model->process(di.data() + pos, amp.data() + pos, static_cast<uint32_t>(std::min<size_t>(64, di.size() - pos)));
    }
    const auto golden = testkit::referenceFir(amp, loadFixtureWav("cab_ir_long.wav"));

    guitar::GuitarChain chain;
    chain.prepare(rate, 64);
    PreparedPreset crunch;
    std::string err;
    REQUIRE_MESSAGE(preparePreset(b.source, pkg, 1, crunch, &err), err);
    CHECK(crunch.id == "crunch");
    REQUIRE(crunch.model != nullptr);
    CHECK(crunch.hasImpulse);
    crunch.settings.noiseEnabled = false;  // the golden render has no noise block
    REQUIRE_MESSAGE(installPreset(chain, std::move(crunch), rate, &err), err);
    const auto out = guitar::renderOffline(chain, rate, di, 64);
    REQUIRE(out.size() == golden.size());
    CHECK(testkit::snrDb(golden, out) > 70.0);

    // A preset that cannot be installed leaves the running sound untouched
    PreparedPreset bad;
    REQUIRE_MESSAGE(preparePreset(b.source, pkg, 0, bad, &err), err);
    bad.impulse.sampleRate = 44100;
    CHECK_FALSE(installPreset(chain, std::move(bad), rate, &err));
    CHECK(err.find("sample rate") != std::string::npos);
    chain.reset();
    const auto again = guitar::renderOffline(chain, rate, di, 64);
    CHECK(testkit::snrDb(golden, again) > 70.0);

    PreparedPreset longIr;
    REQUIRE_MESSAGE(preparePreset(b.source, pkg, 0, longIr, &err), err);
    longIr.impulse.samples.assign(20000, 0.1f);
    CHECK_FALSE(installPreset(chain, std::move(longIr), rate, &err));
    CHECK(err.find("length") != std::string::npos);

    // Files are read again when a preset is prepared: damage after the import is caught
    b.source.find("models/crunch-amp.json")->resize(200);
    PreparedPreset damaged;
    CHECK_FALSE(preparePreset(b.source, pkg, 1, damaged, &err));
    CHECK(err.find("models/crunch-amp.json") != std::string::npos);
    CHECK_FALSE(preparePreset(b.source, pkg, 7, damaged, &err));
}

TEST_CASE("Impulse WAV decoder handles every PCM format and rejects damage") {
    const std::vector<float> samples = {0.5f, -0.25f, 0.125f, 0.0f, -0.5f};
    for (const testkit::WavFormat format : {testkit::WavFormat::Pcm16, testkit::WavFormat::Pcm24, testkit::WavFormat::Float32}) {
        testkit::WavData wav;
        wav.sampleRate = 48000;
        wav.channels = {samples, samples};  // second channel is ignored
        const auto bytes = testkit::serializeWav(wav, format);
        ImpulseResponse ir;
        std::string err;
        REQUIRE_MESSAGE(decodeImpulseWav(bytes.data(), bytes.size(), 100, ir, &err), err);
        REQUIRE(ir.samples.size() == samples.size());
        for (size_t i = 0; i < samples.size(); ++i) CHECK(ir.samples[i] == doctest::Approx(samples[i]).epsilon(1e-3));
        CHECK(ir.sampleRate == 48000);

        // Every truncation either decodes or fails cleanly
        for (size_t cut = 0; cut < bytes.size(); ++cut) {
            ImpulseResponse partial;
            decodeImpulseWav(bytes.data(), cut, 100, partial, nullptr);
        }
    }

    testkit::WavData wav;
    wav.channels = {samples};
    auto bytes = testkit::serializeWav(wav, testkit::WavFormat::Float32);
    // NaN sample
    const uint32_t nan = 0x7FC00000;
    std::memcpy(bytes.data() + 44, &nan, 4);
    ImpulseResponse ir;
    std::string err;
    CHECK_FALSE(decodeImpulseWav(bytes.data(), bytes.size(), 100, ir, &err));
    CHECK(err.find("non-finite") != std::string::npos);
    CHECK_FALSE(decodeImpulseWav(bytes.data(), 6, 100, ir, &err));
}

TEST_CASE("the library lists files by folder, in subfolders up to a depth, with the wanted extensions only") {
    MemoryFileSource src;
    src.add("models/b.nam", "x");
    src.add("models/A.JSON", "x");
    src.add("models/notes.txt", "x");
    src.add("models/.nam", "x");  // nothing before the extension
    src.add("models/Marshall/Plexi.nam", "x");
    src.add("models/Marshall/Live/JCM.nam", "x");
    src.add("models/a/b/c/d/deep.nam", "x");
    src.add("models/a/b/c/d/e/too deep.nam", "x");
    src.add("impulses/x.nam", "x");
    const std::vector<LibraryFile> files = listLibrary(src, "models", {".nam", ".json"}, 100);
    std::vector<std::string> paths;
    for (const auto& f : files) paths.push_back(f.path);
    CHECK(paths == std::vector<std::string>{"models/A.JSON", "models/b.nam", "models/Marshall/Plexi.nam", "models/Marshall/Live/JCM.nam",
                                            "models/a/b/c/d/deep.nam"});
    CHECK(files[0].name == "A");
    CHECK(files[3].name == "JCM");
    CHECK(files[3].folder == "Marshall/Live");

    bool truncated = false;
    CHECK(listLibrary(src, "models", {".nam"}, 2, &truncated).size() == 2);
    CHECK(truncated);
    CHECK(listLibrary(src, "missing", {".nam"}, 10).empty());

    CHECK(libraryFolderOf("presets/Blues/Live/x.json", "presets") == "Blues/Live");
    CHECK(libraryFolderOf("presets/x.json", "presets") == "");
    CHECK(libraryFolderOf("models/x.json", "presets") == "");
}

TEST_CASE("presets found in the presets folder join the package; broken ones are skipped with a warning") {
    PackageBuilder b;
    makeStandardPackage(b);
    b.add("presets/Blues/slow.json", replaceOnce(testing::kCleanPreset, "\"id\": \"clean\", \"name\": \"Clean\"", "\"id\": \"slow\", \"name\": \"Slow\""));
    b.add("presets/Blues/broken.json", "{\"schema_version\": 1");
    b.add("presets/Blues/same id.json", testing::kCleanPreset);
    // A found preset is only parsed at load: a missing model shows when it is chosen, not before
    b.add("presets/Later/no model.json", replaceOnce(replaceOnce(testing::kCleanPreset, "models/clean-amp.json", "models/missing.json"),
                                                      "\"id\": \"clean\", \"name\": \"Clean\"", "\"id\": \"later\", \"name\": \"Later\""));
    PackageReport report;
    LoadedPackage pkg;
    REQUIRE_MESSAGE(load(b, report, &pkg), report.message());
    REQUIRE(pkg.config.presets.size() == 5);
    CHECK(pkg.config.presets[0].folder == "");
    CHECK_FALSE(pkg.config.presets[0].discovered);
    CHECK(pkg.config.presets[2].id == "clean-2");  // a copy of a file holds its id: both are kept
    CHECK(pkg.config.presets[3].id == "slow");
    CHECK(pkg.config.presets[3].folder == "Blues");
    CHECK(pkg.config.presets[3].discovered);
    CHECK(pkg.presets[3].name == "Slow");
    CHECK(pkg.config.presets[4].id == "later");
    CHECK(report.warnings.size() == 1);
    PreparedPreset prepared;
    std::string err;
    CHECK_FALSE(preparePreset(b.source, pkg, 4, prepared, &err));
    CHECK(err.find("models/missing.json") != std::string::npos);
    // The library of models and impulse responses
    REQUIRE(pkg.models.size() == 2);
    CHECK(pkg.models[0].path == "models/clean-amp.json");
    REQUIRE(pkg.cabinets.size() == 2);
}

TEST_CASE("refreshing the library adds new files and forgets found presets that are gone, except the active one") {
    PackageBuilder b;
    makeStandardPackage(b);
    b.add("presets/Live/a.json", replaceOnce(testing::kCleanPreset, "\"id\": \"clean\", \"name\": \"Clean\"", "\"id\": \"a\", \"name\": \"A\""));
    b.add("presets/Live/b.json", replaceOnce(testing::kCleanPreset, "\"id\": \"clean\", \"name\": \"Clean\"", "\"id\": \"b\", \"name\": \"B\""));
    PackageReport report;
    LoadedPackage pkg;
    REQUIRE_MESSAGE(load(b, report, &pkg), report.message());
    REQUIRE(pkg.presets.size() == 4);
    std::vector<std::string> warnings;
    CHECK_FALSE(refreshLibrary(b.source, pkg, "clean", warnings));  // nothing moved

    b.source.remove("presets/Live/a.json");
    b.source.remove("presets/Live/b.json");
    b.source.remove("presets/clean.json");  // listed in config.json: stays in the list (and fails when chosen)
    b.add("models/new.nam", "x");
    CHECK(refreshLibrary(b.source, pkg, "b", warnings));
    REQUIRE(pkg.presets.size() == 3);
    CHECK(pkg.config.presets[2].id == "b");
    CHECK(pkg.presets.size() == pkg.config.presets.size());
    CHECK(pkg.models.size() == 3);
}

TEST_CASE("a card over the firmware's package: its presets and models join the library, read when chosen, saves go to the card") {
    PackageBuilder b;
    makeStandardPackage(b);
    auto flash = std::make_shared<MemoryFileSource>(b.source);
    auto card = std::make_shared<MemoryFileSource>();
    card->add("models/Kemper/Marshall 1959.json", *flash->find("models/crunch-amp.json"));
    card->add("presets/Kemper/marshall.json",
              replaceOnce(replaceOnce(testing::kCleanPreset, "models/clean-amp.json", "models/Kemper/Marshall 1959.json"),
                          "\"id\": \"clean\", \"name\": \"Clean\"", "\"id\": \"marshall\", \"name\": \"Marshall\""));
    card->add("config.json", "not the configuration");  // never read: the device's configuration is the firmware's
    card->add("tracks/song.mp3", "x");
    OverlayFileSource overlay(flash, card);

    PackageReport report;
    LoadedPackage pkg;
    REQUIRE_MESSAGE(loadPackage(overlay, PackageLimits{}, pkg, report), report.message());
    REQUIRE(pkg.config.presets.size() == 3);
    CHECK(pkg.config.presets[2].id == "marshall");
    CHECK(pkg.config.presets[2].folder == "Kemper");
    CHECK(pkg.config.presets[2].discovered);
    CHECK(std::any_of(pkg.models.begin(), pkg.models.end(), [](const LibraryFile& f) { return f.folder == "Kemper"; }));
    CHECK(pkg.models.size() == 3);
    PreparedPreset prepared;
    std::string err;
    CHECK_MESSAGE(preparePreset(overlay, pkg, 2, prepared, &err), err);

    // Both sides listed once; a card file never hides the flash one of the same name
    std::vector<std::string> names;
    REQUIRE(overlay.list("presets", names, nullptr));
    CHECK(names == std::vector<std::string>{"clean.json", "crunch.json"});
    REQUIRE(overlay.listFolders("", names, nullptr));
    CHECK(std::find(names.begin(), names.end(), "tracks") != names.end());
    CHECK(std::find(names.begin(), names.end(), "impulses") != names.end());
    card->add("presets/clean.json", "{}");
    std::vector<uint8_t> bytes;
    REQUIRE(overlay.read("presets/clean.json", 1024, bytes, nullptr));
    CHECK(bytes == *flash->find("presets/clean.json"));
    card->remove("presets/clean.json");

    // Saves go to the card; config.json is left as the firmware has it, and the new preset is found again from the card
    CHECK(overlay.writable());
    size_t created = 0;
    REQUIRE_MESSAGE(savePresetAsNew(overlay, pkg, pkg.presets[2], "Marshall 2", created, &err, "Kemper"), err);
    CHECK(card->find(pkg.config.presets[created].path) != nullptr);
    CHECK(flash->find(pkg.config.presets[created].path) == nullptr);
    CHECK(std::string(card->find("config.json")->begin(), card->find("config.json")->end()) == "not the configuration");
    LoadedPackage again;
    REQUIRE_MESSAGE(loadPackage(overlay, PackageLimits{}, again, report), report.message());
    CHECK(again.config.presets.size() == 4);
    // The firmware's presets are never written over; those of the card are
    CHECK(pkg.config.presets[0].factory);
    CHECK_FALSE(pkg.config.presets[2].factory);
    CHECK_FALSE(savePresetOver(overlay, pkg, 0, pkg.presets[0], &err));
    CHECK_FALSE(overlay.write("presets/clean.json", {1}, &err));
    CHECK(card->find("presets/clean.json") == nullptr);
    CHECK(savePresetOver(overlay, pkg, 2, pkg.presets[2], &err));

    // A file of the firmware cannot be removed or renamed, nor taken as a new file's name
    CHECK_FALSE(overlay.remove("presets/crunch.json", &err));
    CHECK_FALSE(overlay.rename("presets/crunch.json", "presets/x.json", &err));
    CHECK_FALSE(overlay.rename("tracks/song.mp3", "presets/crunch.json", &err));
    CHECK(overlay.create("presets/crunch.json", &err) == nullptr);
    CHECK(overlay.rename("tracks/song.mp3", "tracks/tune.mp3", &err));
}

TEST_CASE("the factory presets are always there, whatever the user's folder holds") {
    PackageBuilder b;
    makeStandardPackage(b);
    auto factory = std::make_shared<MemoryFileSource>();
    factory->add("presets/Fan/Super Clean.json", replaceOnce(testing::kCleanPreset, "\"id\": \"clean\", \"name\": \"Clean\"", "\"id\": \"fan\", \"name\": \"Super Clean\""));
    factory->add("models/clean-amp.json", *b.source.find("models/clean-amp.json"));
    auto user = std::make_shared<MemoryFileSource>(b.source);
    // An edit saved over it by an older version, a file with its id, a broken model under its model's name, and too many presets
    const std::string edited = replaceOnce(testing::kCleanPreset, "\"id\": \"clean\", \"name\": \"Clean\"", "\"id\": \"fan\", \"name\": \"My Clean\"");
    user->add("presets/Fan/Super Clean.json", edited);
    user->add("presets/A/copy.json", edited);
    user->add("models/clean-amp.json", "{}");
    for (int i = 0; i < 300; ++i) {
        const std::string n = std::to_string(i);
        user->add("presets/A/many" + n + ".json", replaceOnce(testing::kCleanPreset, "\"id\": \"clean\"", "\"id\": \"many" + n + "\""));
        user->add("models/A/many" + n + ".json", "{}");
    }
    CHECK(keepEditedFactoryPresets(*factory, *user, PackageLimits{}) == 1);
    CHECK(keepEditedFactoryPresets(*factory, *user, PackageLimits{}) == 0);  // once
    CHECK(user->find("presets/Fan/Super Clean.json") == nullptr);
    REQUIRE(user->find("presets/Fan/Super Clean (mine).json") != nullptr);

    OverlayFileSource overlay(factory, user, {});
    PackageReport report;
    LoadedPackage pkg;
    REQUIRE_MESSAGE(loadPackage(overlay, PackageLimits{}, pkg, report), report.message());
    const int fan = pkg.config.presetIndex("fan");
    REQUIRE(fan >= 0);
    CHECK(pkg.config.presets[static_cast<size_t>(fan)].factory);
    CHECK(pkg.presets[static_cast<size_t>(fan)].name == "Super Clean");
    CHECK(std::any_of(pkg.models.begin(), pkg.models.end(), [](const LibraryFile& f) { return f.path == "models/clean-amp.json"; }));
    PreparedPreset prepared;
    std::string err;
    CHECK_MESSAGE(preparePreset(overlay, pkg, static_cast<size_t>(fan), prepared, &err), err);
    // The user's own of the same id is there too, under another one
    const int copy = pkg.config.presetIndex("fan-2");
    REQUIRE(copy >= 0);
    CHECK_FALSE(pkg.config.presets[static_cast<size_t>(copy)].factory);
    // config.json is the user's here: written, unlike on the pedal
    CHECK(overlay.write("config.json", {1}, &err));
    CHECK(user->find("config.json")->size() == 1);

    // The moved edit keeps its settings under a name of its own
    for (int i = 0; i < 300; ++i) user->remove("presets/A/many" + std::to_string(i) + ".json");
    user->add("config.json", *b.source.find("config.json"));
    REQUIRE_MESSAGE(loadPackage(overlay, PackageLimits{}, pkg, report), report.message());
    CHECK(std::any_of(pkg.presets.begin(), pkg.presets.end(), [](const PresetDoc& p) { return p.name == "My Clean (mine)"; }));
}

TEST_CASE("a preset holds a pitch sequencer with its tempo, division and pattern") {
    const std::string text = R"({"schema_version": 1, "id": "seq", "name": "Seq",
      "stages": {"pre": [{"type": "pitch_sequencer", "enabled": true,
        "params": {"tempo": 132, "division": 4, "steps": 6, "glide_ms": 20, "mix": 70, "step_1": -12, "step_2": 7, "step_6": 24}}]}})";
    PresetDoc doc;
    std::string err;
    REQUIRE_MESSAGE(parsePreset(text, PackageLimits{}, doc, &err), err);
    REQUIRE(doc.settings.pre.count == 1);
    const auto& stage = doc.settings.pre.items[0];
    CHECK(stage.type == dsp::StageType::PitchSequencer);
    CHECK(stage.params[0] == 132.0f);
    CHECK(stage.params[1] == 4.0f);
    CHECK(stage.params[2] == 6.0f);
    CHECK(stage.params[5] == -12.0f);
    CHECK(stage.params[6] == 7.0f);
    CHECK(stage.params[7] == 12.0f);  // step 3 keeps the default pattern
    CHECK(stage.params[10] == 24.0f);
    // A step outside -24..24 and a division past 1/32 are refused
    CHECK_FALSE(parsePreset(replaceOnce(text, "\"step_6\": 24", "\"step_6\": 25"), PackageLimits{}, doc, &err));
    CHECK_FALSE(parsePreset(replaceOnce(text, "\"division\": 4", "\"division\": 6"), PackageLimits{}, doc, &err));
    // The sequence survives a save
    PresetDoc again;
    REQUIRE(parsePreset(serializePreset(doc), PackageLimits{}, again, &err));
    CHECK(again.settings.pre.items[0].params == stage.params);
}

TEST_CASE("The control block sets the port and an optional password") {
    DeviceConfig c;
    std::string error;
    REQUIRE_MESSAGE(parseDeviceConfig(R"({"schema_version": 1})", PackageLimits{}, c, &error), error);
    CHECK(c.control.port == 9001);
    CHECK(c.control.password.empty());
    REQUIRE_MESSAGE(parseDeviceConfig(R"({"schema_version": 1, "control": {"port": 0, "password": "pedal"}})", PackageLimits{}, c, &error),
                    error);
    CHECK(c.control.port == 0);
    CHECK(c.control.password == "pedal");
    CHECK_FALSE(parseDeviceConfig(R"({"schema_version": 1, "control": {"port": 70000}})", PackageLimits{}, c, nullptr));
    CHECK_FALSE(parseDeviceConfig(R"({"schema_version": 1, "control": {"key": "x"}})", PackageLimits{}, c, nullptr));
    CHECK_FALSE(parseDeviceConfig(R"({"schema_version": 1, "control": {"password": 5}})", PackageLimits{}, c, nullptr));
}

TEST_CASE("the pedal's default package loads, every preset with its model") {
    PackageBuilder b;
    const std::filesystem::path root(JAMZERO_PEDAL_PACKAGE_DIR);
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
        if (!entry.is_regular_file() || entry.path().filename().string()[0] == '.') continue;
        std::ifstream file(entry.path(), std::ios::binary);
        b.add(entry.path().lexically_relative(root).generic_string(), std::string(std::istreambuf_iterator<char>(file), {}));
    }
    PackageReport report;
    LoadedPackage pkg;
    REQUIRE_MESSAGE(load(b, report, &pkg), report.message());
    CHECK(report.warnings.empty());
    REQUIRE(pkg.config.presets.size() == 17);
    for (size_t i = 0; i < pkg.config.presets.size(); ++i) {
        PreparedPreset prepared;
        std::string err;
        CHECK_MESSAGE(preparePreset(b.source, pkg, i, prepared, &err), err);
        CHECK_FALSE(pkg.config.presets[i].folder.empty());
    }
}
