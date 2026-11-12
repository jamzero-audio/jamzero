#include <doctest.h>

#include <cstring>
#include <string>

#include "audionode/config/documents.hpp"
#include "audionode/config/package.hpp"
#include "audionode/config/paths.hpp"
#include "audionode/config/prepared_preset.hpp"
#include "audionode/config/sha256.hpp"
#include "audionode/config/wav_ir.hpp"
#include "audionode/guitar/offline.hpp"
#include "audionode/testkit/analysis.hpp"
#include "audionode/testkit/reference_models.hpp"
#include "audionode/testkit/wav.hpp"
#include "package_fixtures.hpp"

using namespace audionode;
using namespace audionode::config;
using audionode::testing::PackageBuilder;
using audionode::testing::loadFixtureBytes;
using audionode::testing::loadFixtureText;
using audionode::testing::loadFixtureWav;
using audionode::testing::makeStandardPackage;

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

std::string manifestText(PackageBuilder& b) {
    const auto* bytes = b.source.find("manifest.json");
    return std::string(bytes->begin(), bytes->end());
}

bool errorMentions(const PackageReport& r, const std::string& text) { return r.message().find(text) != std::string::npos; }

// Standard package with one file replaced and the manifest refreshed
PackageBuilder packageWith(const std::string& path, const std::string& content) {
    PackageBuilder b;
    makeStandardPackage(b);
    b.source.add(path, content);
    b.writeManifest();
    return b;
}

PackageBuilder packageWithConfig(const std::string& from, const std::string& to) {
    return packageWith("config.json", replaceOnce(testing::kStandardConfig, from, to));
}

PackageBuilder packageWithPreset(const std::string& from, const std::string& to) {
    return packageWith("presets/clean.json", replaceOnce(testing::kCleanPreset, from, to));
}

}  // namespace

TEST_CASE("SHA-256 matches the standard test vectors") {
    const auto hex = [](const std::string& s) { return sha256Hex(reinterpret_cast<const uint8_t*>(s.data()), s.size()); };
    CHECK(hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    // Chunked updates equal a single update, including across the 64 byte block boundary
    const std::string million(1000000, 'a');
    Sha256 h;
    for (size_t i = 0; i < million.size(); i += 777) {
        h.update(reinterpret_cast<const uint8_t*>(million.data()) + i, std::min<size_t>(777, million.size() - i));
    }
    const auto digest = h.finish();
    std::string out;
    for (uint8_t b : digest) {
        char buf[3];
        std::snprintf(buf, sizeof(buf), "%02x", b);
        out += buf;
    }
    CHECK(out == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("Package paths must be plain relative paths") {
    for (const char* ok : {"config.json", "presets/clean.json", "impulses/a b-c_d.wav", "a/b/c/d.json"}) {
        CAPTURE(ok);
        CHECK(validatePackagePath(ok, 128));
    }
    for (const char* bad : {"", "/etc/passwd", "../x.json", "a/../b.json", "a/./b.json", "a//b.json", "a\\b.json",
                            "C:/x.json", "dir/", "a/b/..", " lead.json", "trail.json.", "ctl\x01.json", "uni\xC3\xA9.json",
                            "semi;colon.json", "stream:name.json"}) {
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

TEST_CASE("Manifest problems are rejected") {
    PackageReport report;
    {
        PackageBuilder b;
        makeStandardPackage(b);
        b.source.remove("manifest.json");
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "manifest.json"));
    }
    {
        PackageBuilder b;
        makeStandardPackage(b);
        b.source.add("manifest.json", "{not json");
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "invalid JSON"));
    }
    {
        PackageBuilder b;
        makeStandardPackage(b);
        b.source.add("manifest.json", replaceOnce(manifestText(b), "\"schema_version\":1", "\"schema_version\":2"));
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "incompatible schema version 2"));
    }
    {
        PackageBuilder b;
        makeStandardPackage(b);
        b.source.add("manifest.json", replaceOnce(manifestText(b), "\"version\"", "\"color\":\"x\",\"version\""));
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "unknown key"));
    }
    {
        // Corrupted content: the manifest hash no longer matches
        PackageBuilder b;
        makeStandardPackage(b);
        (*b.source.find("models/clean-amp.json"))[100] ^= 0x01;
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "SHA-256"));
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
        // Listed file that does not exist
        PackageBuilder b;
        makeStandardPackage(b);
        b.source.remove("presets/crunch.json");
        CHECK_FALSE(load(b, report));
        CHECK(errorMentions(report, "presets/crunch.json"));
    }
    {
        // Files outside the manifest can never be used
        PackageBuilder fixed;
        makeStandardPackage(fixed);
        fixed.source.add("models/rogue.json", loadFixtureText("amp_lstm8.json"));
        fixed.source.add("presets/clean.json", replaceOnce(testing::kCleanPreset, "models/clean-amp.json", "models/rogue.json"));
        fixed.writeManifest();
        CHECK_FALSE(load(fixed, report));
        CHECK(errorMentions(report, "not listed in the manifest"));
    }
}

TEST_CASE("Manifest entries are validated") {
    PackageReport report;
    const auto withEntry = [&](const std::string& entry) {
        PackageBuilder b;
        makeStandardPackage(b);
        b.source.add("manifest.json", replaceOnce(manifestText(b), "\"files\":[", "\"files\":[" + entry + ","));
        return b;
    };
    const std::string hash(64, 'a');
    struct Case {
        const char* entry;
        const char* expect;
    };
    const std::string traversal = "{\"path\":\"../evil.json\",\"size\":1,\"sha256\":\"" + hash + "\"}";
    const std::string absolute = "{\"path\":\"/evil.json\",\"size\":1,\"sha256\":\"" + hash + "\"}";
    const std::string exe = "{\"path\":\"run.exe\",\"size\":1,\"sha256\":\"" + hash + "\"}";
    const std::string self = "{\"path\":\"manifest.json\",\"size\":1,\"sha256\":\"" + hash + "\"}";
    const std::string upper = "{\"path\":\"x.json\",\"size\":1,\"sha256\":\"" + std::string(64, 'A') + "\"}";
    const std::string shortHash = "{\"path\":\"x.json\",\"size\":1,\"sha256\":\"abcd\"}";
    const std::string dup = "{\"path\":\"config.json\",\"size\":1,\"sha256\":\"" + hash + "\"}";
    const std::string huge = "{\"path\":\"x.wav\",\"size\":4000000000,\"sha256\":\"" + hash + "\"}";
    for (const auto& item : std::initializer_list<std::pair<std::string, const char*>>{
             {traversal, "path traversal"}, {absolute, "absolute path"}, {exe, "only .json, .nam and .wav"},
             {self, "cannot list itself"}, {upper, "64 lowercase hex"}, {shortHash, "64 lowercase hex"},
             {dup, "duplicate file entry"}, {huge, "larger than"}}) {
        const std::string& entry = item.first;
        const char* expect = item.second;
        CAPTURE(entry);
        PackageBuilder b = withEntry(entry);
        CHECK_FALSE(load(b, report));
        CHECK_MESSAGE(errorMentions(report, expect), report.message());
    }

    // Oversized declared size is refused before the file is read
    PackageBuilder big;
    makeStandardPackage(big);
    PackageLimits tight;
    tight.maxImpulseBytes = 100;
    CHECK_FALSE(load(big, report, nullptr, tight));
    CHECK(errorMentions(report, "exceeds the limit"));

    PackageLimits few;
    few.maxFiles = 3;
    CHECK_FALSE(load(big, report, nullptr, few));
    CHECK(errorMentions(report, "too many entries"));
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
        {"\"cabinet\": {\"path\": \"impulses/clean-cab.wav\", \"normalize\": true}", "\"cabinet\": {\"path\": \"impulses/missing.wav\"}",
         "not listed in the manifest"},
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
    CHECK(errorMentions(report, "never referenced") == false);
    CHECK_FALSE(report.warnings.empty());  // models/clean-amp.json and the cabinet are now unused
}

TEST_CASE("Models and impulse responses are validated against the device") {
    PackageReport report;

    // Model trained at another sample rate
    testkit::LstmReferenceWeights w;
    std::string err;
    REQUIRE(testkit::lstmWeightsFromJson(loadFixtureText("amp_lstm8.json"), w, &err));
    w.sampleRate = 44100;
    PackageBuilder wrongRate = packageWith("models/clean-amp.json", testkit::lstmWeightsToJson(w));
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
    CHECK(errorMentions(report, "exceeds the limit"));

    // Impulse responses
    testkit::WavData ir;
    ir.sampleRate = 44100;
    ir.channels = {std::vector<float>(200, 0.1f)};
    PackageBuilder wrongIrRate;
    makeStandardPackage(wrongIrRate);
    wrongIrRate.source.add("impulses/clean-cab.wav", testkit::serializeWav(ir, testkit::WavFormat::Pcm16));
    wrongIrRate.writeManifest();
    CHECK_FALSE(load(wrongIrRate, report));
    CHECK(errorMentions(report, "44100 Hz"));

    ir.sampleRate = 48000;
    ir.channels = {std::vector<float>(9000, 0.1f)};
    PackageBuilder tooLong;
    makeStandardPackage(tooLong);
    tooLong.source.add("impulses/clean-cab.wav", testkit::serializeWav(ir, testkit::WavFormat::Pcm16));
    tooLong.writeManifest();
    CHECK_FALSE(load(tooLong, report));
    CHECK(errorMentions(report, "too long"));

    ir.channels = {std::vector<float>(200, 0.0f)};
    PackageBuilder silent;
    makeStandardPackage(silent);
    silent.source.add("impulses/clean-cab.wav", testkit::serializeWav(ir, testkit::WavFormat::Pcm16));
    silent.writeManifest();
    CHECK_FALSE(load(silent, report));
    CHECK(errorMentions(report, "silent"));

    PackageBuilder notWav;
    makeStandardPackage(notWav);
    notWav.source.add("impulses/clean-cab.wav", "this is not a wav file at all");
    notWav.writeManifest();
    CHECK_FALSE(load(notWav, report));
    CHECK(errorMentions(report, "RIFF"));
}

TEST_CASE("Mode and memory requirements are enforced") {
    PackageReport report;
    PackageBuilder noPreset;
    noPreset.add("config.json", R"({"schema_version":1,"device":{"mode":"guitar"}})");
    noPreset.writeManifest();
    CHECK_FALSE(load(noPreset, report));
    CHECK(errorMentions(report, "needs at least one preset"));

    // The same package is fine in audio mode, which needs no neural processing
    PackageBuilder audioOnly;
    audioOnly.add("config.json", R"({"schema_version":1,"device":{"mode":"audio"}})");
    audioOnly.writeManifest();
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
            b.writeManifest();  // valid hashes, so the document parsers and decoders see the damage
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
    const auto golden = loadFixtureWav("golden_chain_lstm16_cab_long.wav");

    guitar::GuitarChain chain;
    chain.prepare(rate, 64);
    PreparedPreset crunch;
    std::string err;
    REQUIRE_MESSAGE(preparePreset(b.source, pkg, 1, crunch, &err), err);
    CHECK(crunch.id == "crunch");
    REQUIRE(crunch.model != nullptr);
    CHECK(crunch.hasImpulse);
    crunch.settings.gateEnabled = false;  // the golden render has no gate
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

    // Hashes are checked again when files are read later: damage after the import is caught
    (*b.source.find("models/crunch-amp.json"))[200] ^= 0x10;
    PreparedPreset damaged;
    CHECK_FALSE(preparePreset(b.source, pkg, 1, damaged, &err));
    CHECK(err.find("SHA-256") != std::string::npos);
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
