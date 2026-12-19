#include <doctest.h>

#include <string>

#include "jamzero/config/authoring.hpp"
#include "jamzero/config/sequence.hpp"
#include "jamzero/config/package.hpp"
#include "jamzero/config/paths.hpp"
#include "jamzero/domain/preset_name.hpp"
#include "jamzero/guitar/effect_table.hpp"
#include "package_fixtures.hpp"

using namespace jamzero;
using namespace jamzero::config;
using jamzero::testing::PackageBuilder;
using jamzero::testing::makeStandardPackage;

namespace {

// Source that accepts a limited number of writes, then fails like a card pulled out mid-save
class FlakySource final : public IFileSource {
public:
    explicit FlakySource(MemoryFileSource& inner, int writesAllowed) : inner_(inner), left_(writesAllowed) {}
    bool fileSize(const std::string& path, uint64_t& size) override { return inner_.fileSize(path, size); }
    bool read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) override {
        return inner_.read(path, maxBytes, out, error);
    }
    bool write(const std::string& path, const std::vector<uint8_t>& data, std::string* error) override {
        if (left_-- <= 0) {
            if (error) *error = path + ": write failed";
            return false;
        }
        return inner_.write(path, data, error);
    }
    bool writable() const override { return true; }

private:
    MemoryFileSource& inner_;
    int left_;
};

// Read-only view of a memory package
class ReadOnlySource final : public IFileSource {
public:
    explicit ReadOnlySource(MemoryFileSource& inner) : inner_(inner) {}
    bool fileSize(const std::string& path, uint64_t& size) override { return inner_.fileSize(path, size); }
    bool read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) override {
        return inner_.read(path, maxBytes, out, error);
    }

private:
    MemoryFileSource& inner_;
};

bool loadOk(IFileSource& source, LoadedPackage& pkg) {
    PackageReport report;
    const bool ok = loadPackage(source, PackageLimits{}, pkg, report);
    INFO(report.message());
    return ok;
}

std::string readText(MemoryFileSource& source, const std::string& path) {
    const auto* bytes = source.find(path);
    REQUIRE(bytes != nullptr);
    return std::string(bytes->begin(), bytes->end());
}

}  // namespace

TEST_CASE("serializePreset round-trips through the strict parser") {
    PresetDoc doc;
    doc.schemaVersion = kSchemaVersion;
    doc.id = "lead";
    doc.name = "Lead 1";
    doc.modelPath = "models/amp.nam";
    doc.impulsePath = "impulses/cab.wav";
    doc.impulseNormalize = true;
    doc.settings.inputTrimDb = -2.5f;
    doc.settings.outputGainDb = -7.0f;
    doc.settings.gate.thresholdDb = -61.0f;
    doc.settings.gate.releaseMs = 120.0f;
    doc.settings.gateEnabled = true;
    doc.settings.ampEnabled = true;
    doc.settings.cabEnabled = false;
    doc.settings.eqEnabled = true;
    doc.settings.eq[0].gainDb = 3.5f;
    doc.settings.eq[2].gainDb = -4.0f;

    PresetDoc back;
    std::string error;
    REQUIRE_MESSAGE(parsePreset(serializePreset(doc), PackageLimits{}, back, &error), error);
    CHECK(back.id == doc.id);
    CHECK(back.name == doc.name);
    CHECK(back.modelPath == doc.modelPath);
    CHECK(serializePreset(doc).find("activation") == std::string::npos);  // a setting of the LSTM models, no longer written
    CHECK(back.impulsePath == doc.impulsePath);
    CHECK(back.impulseNormalize);
    CHECK(back.settings.inputTrimDb == doc.settings.inputTrimDb);
    CHECK(back.settings.outputGainDb == doc.settings.outputGainDb);
    CHECK(back.settings.gate.thresholdDb == doc.settings.gate.thresholdDb);
    CHECK(back.settings.gate.releaseMs == doc.settings.gate.releaseMs);
    CHECK(back.settings.gateEnabled);
    CHECK(back.settings.ampEnabled);
    CHECK_FALSE(back.settings.cabEnabled);
    CHECK(back.settings.eqEnabled);
    CHECK(back.settings.eq[0].gainDb == 3.5f);
    CHECK(back.settings.eq[2].gainDb == -4.0f);
    CHECK(back.settings.eq[1].freqHz == doc.settings.eq[1].freqHz);
}

TEST_CASE("serializePreset keeps the stages before and after the amp") {
    PresetDoc doc;
    doc.schemaVersion = kSchemaVersion;
    doc.id = "stages";
    doc.name = "Stages";
    doc.settings.ampEnabled = false;
    doc.settings.cabEnabled = false;
    guitar::StageSettings pitch = guitar::defaultStage(dsp::StageType::Pitch);
    pitch.params[0] = 7.0f;
    pitch.params[2] = -12.0f;
    pitch.params[3] = 40.0f;
    REQUIRE(guitar::appendStage(doc.settings.pre, pitch));
    guitar::StageSettings echo = guitar::defaultStage(dsp::StageType::DelayRhythm);
    echo.enabled = false;
    echo.params[2] = 555.0f;
    REQUIRE(guitar::appendStage(doc.settings.post, echo));
    REQUIRE(guitar::appendStage(doc.settings.post, guitar::defaultStage(dsp::StageType::DelaySerial)));

    PresetDoc back;
    std::string error;
    REQUIRE_MESSAGE(parsePreset(serializePreset(doc), PackageLimits{}, back, &error), error);
    REQUIRE(back.settings.pre.count == 1);
    CHECK(back.settings.pre.items[0].type == dsp::StageType::Pitch);
    CHECK(back.settings.pre.items[0].enabled);
    CHECK(back.settings.pre.items[0].params[0] == 7.0f);
    CHECK(back.settings.pre.items[0].params[2] == -12.0f);
    CHECK(back.settings.pre.items[0].params[3] == 40.0f);
    REQUIRE(back.settings.post.count == 2);
    CHECK(back.settings.post.items[0].type == dsp::StageType::DelayRhythm);
    CHECK_FALSE(back.settings.post.items[0].enabled);
    CHECK(back.settings.post.items[0].params[2] == 555.0f);
    CHECK(back.settings.post.items[1].type == dsp::StageType::DelaySerial);
}

TEST_CASE("serializePreset omits the amp and cabinet blocks of a bare preset") {
    PresetDoc doc;
    doc.schemaVersion = kSchemaVersion;
    doc.id = "bare";
    doc.name = "Bare";
    doc.settings.ampEnabled = false;
    doc.settings.cabEnabled = false;
    PresetDoc back;
    std::string error;
    REQUIRE_MESSAGE(parsePreset(serializePreset(doc), PackageLimits{}, back, &error), error);
    CHECK(back.modelPath.empty());
    CHECK(back.impulsePath.empty());
}

TEST_CASE("normalizePresetName trims and rejects bad names") {
    std::string out;
    CHECK(domain::normalizePresetName("  Big Crunch ", out));
    CHECK(out == "Big Crunch");
    CHECK_FALSE(domain::normalizePresetName("", out));
    CHECK_FALSE(domain::normalizePresetName("    ", out));
    CHECK_FALSE(domain::normalizePresetName(std::string(65, 'a'), out));
    CHECK(domain::normalizePresetName(std::string(64, 'a'), out));
    CHECK_FALSE(domain::normalizePresetName("caf\xc3\xa9", out));
    CHECK_FALSE(domain::normalizePresetName("tab\there", out));
}

TEST_CASE("makePresetId derives a unique identifier") {
    PackageBuilder builder;
    makeStandardPackage(builder);
    LoadedPackage pkg;
    REQUIRE(loadOk(builder.source, pkg));

    CHECK(makePresetId("Big Crunch!", pkg, builder.source) == "big-crunch");
    CHECK(makePresetId("  --Hello__World--  ", pkg, builder.source) == "hello-world");
    CHECK(makePresetId("???", pkg, builder.source) == "preset");
    CHECK(makePresetId("Crunch", pkg, builder.source) == "crunch-2");
    // A file already on the card also blocks an id
    builder.add("presets/crunch-2.json", "{}");
    CHECK(makePresetId("Crunch", pkg, builder.source) == "crunch-3");
    const std::string longId = makePresetId(std::string(64, 'z'), pkg, builder.source);
    CHECK(longId.size() <= 56);
    CHECK(validateIdentifier(longId));
}

TEST_CASE("addPresetToConfig keeps the other settings and the preset order") {
    std::string out;
    std::string error;
    REQUIRE(addPresetToConfig(testing::kStandardConfig, {"lead", "presets/lead.json", "", false}, out, &error));
    DeviceConfig cfg;
    REQUIRE_MESSAGE(parseDeviceConfig(out, PackageLimits{}, cfg, &error), error);
    REQUIRE(cfg.presets.size() == 3);
    CHECK(cfg.presets[0].id == "clean");
    CHECK(cfg.presets[2].id == "lead");
    CHECK(cfg.activePresetId == "clean");
    CHECK(cfg.name == "Guitar Node A");
    CHECK(cfg.rooms.size() == 1);

    // A config with only the active preset gets a list that starts with it
    const std::string minimal = R"({"schema_version":1,"preset":{"id":"clean","path":"presets/clean.json"}})";
    REQUIRE(addPresetToConfig(minimal, {"lead", "presets/lead.json", "", false}, out, &error));
    REQUIRE_MESSAGE(parseDeviceConfig(out, PackageLimits{}, cfg, &error), error);
    REQUIRE(cfg.presets.size() == 2);
    CHECK(cfg.presets[0].id == "clean");
    CHECK(cfg.presets[1].id == "lead");

    CHECK_FALSE(addPresetToConfig("[1,2]", {"lead", "presets/lead.json", "", false}, out, &error));
    CHECK_FALSE(addPresetToConfig(R"({"presets": 3})", {"lead", "presets/lead.json", "", false}, out, &error));
}

TEST_CASE("savePresetAsNew adds a preset that loads back") {
    PackageBuilder builder;
    makeStandardPackage(builder);
    LoadedPackage pkg;
    REQUIRE(loadOk(builder.source, pkg));

    PresetDoc edited = pkg.presets[1];
    edited.settings.outputGainDb = -9.0f;
    edited.settings.eqEnabled = true;
    edited.settings.eq[1].gainDb = 4.0f;

    size_t index = 0;
    std::string error;
    REQUIRE_MESSAGE(savePresetAsNew(builder.source, pkg, edited, "Crunch Plus", index, &error), error);
    CHECK(index == 2);
    CHECK(pkg.config.presets[2].id == "crunch-plus");
    CHECK(pkg.presets[2].name == "Crunch Plus");

    LoadedPackage reloaded;
    REQUIRE(loadOk(builder.source, reloaded));
    REQUIRE(reloaded.presets.size() == 3);
    CHECK(reloaded.presets[2].id == "crunch-plus");
    CHECK(reloaded.presets[2].settings.outputGainDb == -9.0f);
    CHECK(reloaded.presets[2].settings.eqEnabled);
    CHECK(reloaded.presets[2].settings.eq[1].gainDb == 4.0f);
    CHECK(reloaded.presets[2].modelPath == edited.modelPath);
    // The original is untouched
    CHECK(reloaded.presets[1].settings.outputGainDb == 0.0f);
    CHECK(reloaded.config.activePresetId == "clean");
}

TEST_CASE("savePresetAsNew refuses a bad name and a full list") {
    PackageBuilder builder;
    makeStandardPackage(builder);
    LoadedPackage pkg;
    REQUIRE(loadOk(builder.source, pkg));
    size_t index = 0;
    std::string error;
    CHECK_FALSE(savePresetAsNew(builder.source, pkg, pkg.presets[0], "   ", index, &error));
    CHECK(pkg.presets.size() == 2);
    pkg.limits.maxPresets = 2;
    CHECK_FALSE(savePresetAsNew(builder.source, pkg, pkg.presets[0], "Another", index, &error));
    CHECK(error.find("too many") != std::string::npos);
}

TEST_CASE("savePresetOver rewrites the preset file in place") {
    PackageBuilder builder;
    makeStandardPackage(builder);
    LoadedPackage pkg;
    REQUIRE(loadOk(builder.source, pkg));

    PresetDoc edited = pkg.presets[0];
    edited.settings.inputTrimDb = 5.0f;
    edited.settings.gateEnabled = true;
    std::string error;
    REQUIRE_MESSAGE(savePresetOver(builder.source, pkg, 0, edited, &error), error);
    CHECK(pkg.presets[0].settings.inputTrimDb == 5.0f);

    LoadedPackage reloaded;
    REQUIRE(loadOk(builder.source, reloaded));
    CHECK(reloaded.presets[0].id == "clean");
    CHECK(reloaded.presets[0].settings.inputTrimDb == 5.0f);
    CHECK(reloaded.presets[0].settings.gateEnabled);
    CHECK(reloaded.config.presets.size() == 2);
    CHECK_FALSE(savePresetOver(builder.source, pkg, 9, edited, &error));
}

TEST_CASE("a failed write leaves the package and its files unchanged") {
    PackageBuilder builder;
    makeStandardPackage(builder);
    LoadedPackage pkg;
    REQUIRE(loadOk(builder.source, pkg));
    const std::string configBefore = readText(builder.source, "config.json");
    const std::string presetBefore = readText(builder.source, "presets/clean.json");

    builder.source.failWrites(true);
    PresetDoc edited = pkg.presets[0];
    edited.settings.inputTrimDb = 5.0f;
    size_t index = 0;
    std::string error;
    CHECK_FALSE(savePresetOver(builder.source, pkg, 0, edited, &error));
    CHECK_FALSE(savePresetAsNew(builder.source, pkg, edited, "New one", index, &error));
    CHECK(pkg.presets.size() == 2);
    CHECK(pkg.presets[0].settings.inputTrimDb == -2.0f);
    CHECK(readText(builder.source, "config.json") == configBefore);
    CHECK(readText(builder.source, "presets/clean.json") == presetBefore);
}

TEST_CASE("a save interrupted between the two files leaves a loadable package") {
    PackageBuilder builder;
    makeStandardPackage(builder);
    LoadedPackage pkg;
    REQUIRE(loadOk(builder.source, pkg));

    FlakySource flaky(builder.source, 1);  // the preset file is written, config.json is not
    size_t index = 0;
    std::string error;
    CHECK_FALSE(savePresetAsNew(flaky, pkg, pkg.presets[0], "Half saved", index, &error));
    CHECK(pkg.presets.size() == 2);
    CHECK(pkg.config.presets.size() == 2);

    // The file config.json does not list is found in the presets folder on the next load
    LoadedPackage reloaded;
    REQUIRE(loadOk(builder.source, reloaded));
    REQUIRE(reloaded.presets.size() == 3);
    CHECK(reloaded.config.presets[2].path == "presets/half-saved.json");
    CHECK(reloaded.config.presets[2].discovered);
    CHECK(reloaded.presets[2].name == "Half saved");

    // Saving again works and does not collide with the orphan
    REQUIRE_MESSAGE(savePresetAsNew(builder.source, pkg, pkg.presets[0], "Half saved", index, &error), error);
    CHECK(pkg.config.presets[2].id == "half-saved-2");
}

TEST_CASE("a read-only source refuses every save") {
    PackageBuilder builder;
    makeStandardPackage(builder);
    ReadOnlySource readOnly(builder.source);
    LoadedPackage pkg;
    REQUIRE(loadOk(readOnly, pkg));
    CHECK_FALSE(readOnly.writable());
    size_t index = 0;
    std::string error;
    CHECK_FALSE(savePresetOver(readOnly, pkg, 0, pkg.presets[0], &error));
    CHECK(error.find("read-only") != std::string::npos);
    CHECK_FALSE(savePresetAsNew(readOnly, pkg, pkg.presets[0], "New", index, &error));
    CHECK(pkg.presets.size() == 2);
}

TEST_CASE("a preset keeps the sequence it names") {
    PresetDoc doc, back;
    std::string error;
    REQUIRE_MESSAGE(parsePreset(R"({"schema_version": 1, "id": "song", "sequence": {"path": "sequences/a b.seq", "autoplay": false}})", PackageLimits{}, doc, &error), error);
    REQUIRE_MESSAGE(parsePreset(serializePreset(doc), PackageLimits{}, back, &error), error);
    CHECK(back.sequencePath == "sequences/a b.seq");
    CHECK_FALSE(back.sequenceAutoplay);
    CHECK_FALSE(parsePreset(R"({"schema_version": 1, "id": "song", "sequence": {"path": "../a.seq"}})", PackageLimits{}, doc, &error));
    CHECK_FALSE(parsePreset(R"({"schema_version": 1, "id": "song", "sequence": {"path": "sequences/a.txt"}})", PackageLimits{}, doc, &error));
}

TEST_CASE("a sequence file: patterns, groups, repeats and times") {
    const std::string text =
        "# comment\r\nfile tracks/a song.mp3\ntempo 125.02\nbar 1 at 1.25\nbar 3 at 5.5\noffset -12.5\nlevel -6\nsteps 4\n\n"
        "cell = down dry up*2   # words\nB = (cell -12)*2 7 -\nplay cell*2 (B cell)*2\nplay -*4";
    Sequence q;
    std::string error;
    REQUIRE_MESSAGE(parseSequence(text, q, &error), error);
    CHECK(q.file == "tracks/a song.mp3");
    CHECK(q.tempo == doctest::Approx(125.02));
    CHECK(q.offsetMs == -12.5);
    CHECK(q.levelDb == -6.0);
    CHECK(q.stepsPerBar == 4);
    REQUIRE(q.times.size() == 2);
    CHECK(q.times[1].bar == 3);
    CHECK(q.times[1].atS == 5.5);
    constexpr float own = jamzero::dsp::SongMap::kOwnStep;
    const std::vector<float> cell = {-12, 0, 12, 12}, b = {-12, 0, 12, 12, -12, -12, 0, 12, 12, -12, 7, own};
    std::vector<float> expected;
    for (const auto* part : {&cell, &cell, &b, &cell, &b, &cell}) expected.insert(expected.end(), part->begin(), part->end());
    expected.insert(expected.end(), 4, own);
    CHECK(q.steps == expected);
    const auto map = makeSongMap(q, 48000);
    CHECK(map->highest == 12.0f);
    double speed = 0.0;
    CHECK(map->stepAt((5.5 - 0.0125) * 48000, speed) == doctest::Approx(8.0));

    const std::string head = "file a.mp3\nbar 1 at 0\n";
    const std::pair<const char*, const char*> broken[] = {
        {"", "no 'play'"}, {"play D", "line 3: no pattern 'D'"}, {"play (up", "line 3: a ( is not"}, {"play up)", "line 3: a )"}, {"play 25", "line 3: step"},
        {"play up*0", "repeat"}, {"play up*1.5", "whole"}, {"play up*", "repeat"}, {"play nan", "no pattern"}, {"play 0x1", "number"}, {"A =", "nothing"},
        {"up = 1", "is a step"}, {"1A = 1", "name"}, {"tempo 1", "tempo"}, {"tempo 120 5", "unexpected"}, {"level 20", "level"}, {"bar 1 at 3", "increase"}, {"bar 2 3", "expected: bar"},
        {"file ../x.mp3", "file"}, {"file x.txt", "file"}, {"hello", "unknown word"}, {"play ((((((((((up))))))))))", "too many ("},
        {"A = up*16384\nB = (A*16384)*16384", "more than"}, {"play up*16000\nplay up*16000", "more than"}};
    for (const auto& bad : broken) {
        const std::string line = bad.first;
        CAPTURE(line);
        CHECK_FALSE(parseSequence(head + line, q, &error));
        CHECK_MESSAGE(error.find(bad.second) != std::string::npos, error);
    }
    CHECK_FALSE(parseSequence("bar 1 at 0\nplay up", q, &error));
    CHECK_FALSE(parseSequence("file a.mp3\nplay up", q, &error));
    CHECK_FALSE(parseSequence(std::string(kMaxSequenceBytes + 1, ' '), q, &error));
}
