#include <doctest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "jamzero/guitar/neural_model.hpp"
#include "jamzero/config/authoring.hpp"
#include "jamzero/config/package.hpp"
#include "jamzero/desktop/directory_file_source.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/node/mode_profile.hpp"
#include "jamzero/sim/scenario.hpp"
#include "jamzero/sim/simulator.hpp"
#include "jamzero/testkit/analysis.hpp"

using namespace jamzero;
using namespace jamzero::sim;
namespace fs = std::filesystem;
namespace tk = jamzero::testkit;

namespace {

ScenarioSpec loadPackageScenario() {
    ScenarioSpec spec;
    std::string err;
    REQUIRE_MESSAGE(loadScenarioFile("tests/scenarios/package-modes.json", spec, &err), err);
    return spec;
}

const CommandResult* findResult(const Simulator& sim, const std::string& node, const std::string& command, double at) {
    for (const auto& r : sim.commandResults()) {
        if (r.node == node && r.command == command && std::abs(r.atSeconds - at) < 1e-6) return &r;
    }
    return nullptr;
}

}  // namespace

TEST_CASE("Three nodes configured only by package directories run through mode changes") {
    network::initAooRuntime(64u << 20);
    Simulator sim(loadPackageScenario());
    std::string err;
    REQUIRE_MESSAGE(sim.build(&err), err);

    // The configuration decides the mode, no code does
    CHECK(sim.node("guitarist").config().mode == domain::DeviceMode::Guitar);
    CHECK(sim.node("bassist").config().mode == domain::DeviceMode::Audio);
    CHECK(sim.node("listener").config().mode == domain::DeviceMode::Monitor);

    CHECK(sim.node("guitarist").config().aoo.sinkLatencySeconds <= 0.005);  // Guitar plays in a room with a shallow jitter buffer
    sim.runFor(3.5);  // past the guitarist's switch to Monitor at 3.0 s
    {
        auto& guitarist = sim.node("guitarist");
        CHECK(guitarist.config().mode == domain::DeviceMode::Monitor);
        const auto state = guitarist.device().snapshot();
        CHECK(state->mode == domain::DeviceMode::Monitor);
        CHECK(state->presetIndex == 1);              // chosen at 1.5 s, kept across the mode change
        CHECK(state->volumeDb == doctest::Approx(-12.0f));  // set at 2.0 s, kept as well
    }

    sim.run();
    CHECK(sim.node("guitarist").config().mode == domain::DeviceMode::Audio);

    const auto* select = findResult(sim, "guitarist", "SelectPreset", 1.5);
    REQUIRE(select);
    CHECK(select->status == "ok");
    const auto* change = findResult(sim, "guitarist", "ChangeMode", 3.0);
    REQUIRE(change);
    CHECK(change->status == "ok");
    // The listener's package has no preset, so a guitar mode is impossible: refused, monitor keeps running
    const auto* refused = findResult(sim, "listener", "ChangeMode", 4.2);
    REQUIRE(refused);
    CHECK(refused->status == "failed");
    CHECK(sim.node("listener").config().mode == domain::DeviceMode::Monitor);
    const auto* streamGain = findResult(sim, "listener", "SetStreamGain", 4.0);
    REQUIRE(streamGain);
    CHECK(streamGain->status == "ok");
    const auto* listenerState = &*sim.node("listener").device().snapshot();
    REQUIRE(listenerState->findStream(node::kFirstPeerInputId));
    CHECK(listenerState->findStream(node::kFirstPeerInputId)->gainDb == doctest::Approx(-6.0f));

    // Nobody lost audio on the way, and the listener really heard both players until the end
    for (const char* name : {"guitarist", "bassist", "listener"}) {
        CAPTURE(name);
        CHECK(sim.output(name).droppedFrames() == 0);
    }
    const auto& heard = sim.output("listener").channel(0);
    CHECK(tk::rms(heard, heard.size() - 48000, heard.size()) > 0.005);
    CHECK(sim.summaryJson().find("\"preset_changes\"") != std::string::npos);
}

TEST_CASE("A packaged node plays an MP3 from its card on demand") {
    network::initAooRuntime(64u << 20);
    Simulator sim(loadPackageScenario());
    std::string err;
    REQUIRE_MESSAGE(sim.build(&err), err);
    sim.runFor(0.2);
    const auto idle = sim.node("guitarist").device().snapshot();
    REQUIRE(idle->tracks.size() == 1);
    CHECK(idle->tracks[0].name == "Backing - Am F C G");
    CHECK(idle->player.state == domain::PlaybackState::Stopped);
    // Other nodes have no tracks folder
    CHECK(sim.node("bassist").device().snapshot()->tracks.empty());

    const size_t before = sim.output("guitarist").frames();
    REQUIRE(sim.submit("guitarist", domain::Command::playTrack(0)) == domain::CommandStatus::Ok);
    sim.runFor(1.0);
    const auto playing = sim.node("guitarist").device().snapshot();
    CHECK(playing->player.state == domain::PlaybackState::Playing);
    CHECK(playing->player.positionMs > 500);
    CHECK(playing->player.durationMs > 7000);  // 8 s of music
    CHECK(playing->player.durationExact == false);  // no Xing frame: estimated from the bitrate
    CHECK(playing->player.underruns == 0);
    const auto& heard = sim.output("guitarist").channel(0);
    CHECK(tk::rms(heard, before + 24000, heard.size()) > 0.01);  // the track is audible, the guitar input is silent here

    REQUIRE(sim.submit("guitarist", domain::Command::stopTrack()) == domain::CommandStatus::Ok);
    sim.runFor(0.3);
    const auto& after = sim.output("guitarist").channel(0);
    CHECK(tk::rms(after, after.size() - 4800, after.size()) < 1e-4);
    CHECK(sim.node("guitarist").device().snapshot()->player.state == domain::PlaybackState::Stopped);
}

TEST_CASE("The packaged simulation is deterministic") {
    network::initAooRuntime(64u << 20);
    uint64_t hashes[2][3];
    for (auto& run : hashes) {
        Simulator sim(loadPackageScenario());
        std::string err;
        REQUIRE_MESSAGE(sim.build(&err), err);
        sim.run();
        run[0] = sim.outputHash("guitarist");
        run[1] = sim.outputHash("bassist");
        run[2] = sim.outputHash("listener");
    }
    for (int i = 0; i < 3; ++i) CHECK(hashes[0][i] == hashes[1][i]);
}

TEST_CASE("The shipped fixture packages validate from the filesystem") {
    for (const char* name : {"guitarist", "bassist", "listener"}) {
        CAPTURE(name);
        desktop::DirectoryFileSource source(std::string("tests/fixtures/packages/") + name);
        config::LoadedPackage package;
        config::PackageReport report;
        CHECK_MESSAGE(config::loadPackage(source, config::PackageLimits{}, package, report), report.message());
    }
}

TEST_CASE("Checking a package neither calibrates its NAM models nor designs its FIR amps") {
    desktop::DirectoryFileSource source("tests/fixtures/packages/p4bench");
    config::LoadedPackage package;
    config::PackageReport report;
    const guitar::ModelCacheStats before = guitar::modelCacheStats();
    REQUIRE_MESSAGE(config::loadPackage(source, config::PackageLimits{}, package, report), report.message());
    CHECK(guitar::modelCacheStats().misses == before.misses);
    CHECK(guitar::modelCacheStats().hits == before.hits);
    CHECK(report.presets.size() == package.presets.size());
}

TEST_CASE("DirectoryFileSource only reads regular files inside its root") {
    const fs::path base = fs::temp_directory_path() / "jamzero-dirsource-test";
    const fs::path root = base / "pkg";
    fs::remove_all(base);
    fs::create_directories(root / "sub");
    { std::ofstream(root / "a.json") << "{}"; }
    { std::ofstream(root / "sub" / "b.json") << "[1,2,3]"; }
    { std::ofstream(base / "secret.json") << "outside"; }
    std::error_code ec;
    fs::create_symlink(base / "secret.json", root / "link.json", ec);
    const bool haveSymlinks = !ec;
    fs::create_directory_symlink(base, root / "dirlink", ec);

    desktop::DirectoryFileSource source(root.string());
    std::vector<uint8_t> bytes;
    std::string err;
    uint64_t size = 0;

    CHECK(source.fileSize("a.json", size));
    CHECK(size == 2);
    CHECK(source.read("sub/b.json", 1024, bytes, &err));
    CHECK(bytes.size() == 7);

    CHECK_FALSE(source.read("missing.json", 1024, bytes, &err));
    CHECK_FALSE(source.read("sub", 1024, bytes, &err));         // a directory
    CHECK_FALSE(source.read("a.json", 1, bytes, &err));         // larger than the caller allows
    CHECK_FALSE(source.read("../secret.json", 1024, bytes, &err));
    CHECK_FALSE(source.read("/etc/hosts", 1024, bytes, &err));
    CHECK_FALSE(source.read("sub/../../secret.json", 1024, bytes, &err));
    if (haveSymlinks) {
        CHECK_FALSE(source.read("link.json", 1024, bytes, &err));
        CHECK_FALSE(source.fileSize("link.json", size));
        CHECK_FALSE(source.read("dirlink/secret.json", 1024, bytes, &err));
    }
    fs::remove_all(base);
}

TEST_CASE("DirectoryFileSource streams ranges and lists a folder") {
    const fs::path base = fs::temp_directory_path() / "jamzero-dirlist-test";
    const fs::path root = base / "pkg";
    fs::remove_all(base);
    fs::create_directories(root / "tracks" / "deep");
    { std::ofstream(root / "tracks" / "b.mp3") << "0123456789"; }
    { std::ofstream(root / "tracks" / "a.mp3") << "xy"; }
    { std::ofstream(root / "tracks" / "bad name?.mp3") << "q"; }
    { std::ofstream(root / "tracks" / "deep" / "c.mp3") << "z"; }
    { std::ofstream(base / "secret.mp3") << "outside"; }
    std::error_code ec;
    fs::create_symlink(base / "secret.mp3", root / "tracks" / "link.mp3", ec);
    const bool haveSymlinks = !ec;
    fs::create_directory_symlink(base, root / "dirlink", ec);

    desktop::DirectoryFileSource source(root.string());
    std::vector<uint8_t> bytes;
    CHECK(source.readRange("tracks/b.mp3", 3, 4, bytes, nullptr));
    CHECK(std::string(bytes.begin(), bytes.end()) == "3456");
    CHECK(source.readRange("tracks/b.mp3", 8, 100, bytes, nullptr));
    CHECK(bytes.size() == 2);
    CHECK(source.readRange("tracks/b.mp3", 99, 4, bytes, nullptr));
    CHECK(bytes.empty());
    CHECK_FALSE(source.readRange("tracks/none.mp3", 0, 4, bytes, nullptr));
    CHECK_FALSE(source.readRange("../secret.mp3", 0, 4, bytes, nullptr));

    std::vector<std::string> names;
    CHECK(source.list("tracks", names, nullptr));
    CHECK(names == std::vector<std::string>{"a.mp3", "b.mp3"});  // sorted; no folders, links or unsafe names
    CHECK_FALSE(source.list("missing", names, nullptr));
    CHECK_FALSE(source.list("../", names, nullptr));
    CHECK_FALSE(source.list("tracks/b.mp3", names, nullptr));  // a file, not a folder
    if (haveSymlinks) CHECK_FALSE(source.list("dirlink", names, nullptr));
    fs::remove_all(base);
}

TEST_CASE("DirectoryFileSource writes atomically and stays inside its root") {
    const fs::path base = fs::temp_directory_path() / "jamzero-dirwrite-test";
    const fs::path root = base / "pkg";
    fs::remove_all(base);
    fs::create_directories(root);
    { std::ofstream(root / "a.json") << "old"; }
    { std::ofstream(base / "secret.json") << "outside"; }
    std::error_code ec;
    fs::create_directory_symlink(base, root / "dirlink", ec);
    const bool haveSymlinks = !ec;

    desktop::DirectoryFileSource source(root.string());
    CHECK(source.writable());
    std::string err;
    std::vector<uint8_t> bytes;
    const std::vector<uint8_t> data{'n', 'e', 'w', '!'};

    CHECK(source.write("a.json", data, &err));  // replaces
    CHECK(source.read("a.json", 1024, bytes, &err));
    CHECK(bytes == data);
    CHECK(source.write("presets/new.json", data, &err));  // creates the folder
    CHECK(source.read("presets/new.json", 1024, bytes, &err));
    CHECK(bytes == data);
    CHECK_FALSE(fs::exists(root / "a.json.tmp"));  // no temporary file left behind

    CHECK_FALSE(source.write("../escape.json", data, &err));
    CHECK_FALSE(source.write("/tmp/escape.json", data, &err));
    CHECK_FALSE(source.write("a.json/inner.json", data, &err));  // a file in the way of a folder
    CHECK_FALSE(fs::exists(base / "escape.json"));
    if (haveSymlinks) {
        CHECK_FALSE(source.write("dirlink/secret.json", data, &err));
        std::ifstream secret(base / "secret.json");
        std::string text;
        secret >> text;
        CHECK(text == "outside");
    }
    fs::remove_all(base);
}

TEST_CASE("A preset saved on a host directory loads back") {
    const fs::path base = fs::temp_directory_path() / "jamzero-dirsave-test";
    fs::remove_all(base);
    fs::copy("tests/fixtures/packages/guitarist", base, fs::copy_options::recursive);

    desktop::DirectoryFileSource source(base.string());
    config::LoadedPackage package;
    config::PackageReport report;
    REQUIRE_MESSAGE(config::loadPackage(source, config::PackageLimits{}, package, report), report.message());
    const size_t before = package.presets.size();

    size_t index = 0;
    std::string err;
    config::PresetDoc edited = package.presets[0];
    edited.settings.outputGainDb = -4.0f;
    REQUIRE_MESSAGE(config::savePresetAsNew(source, package, edited, "Saved Copy", index, &err), err);

    config::LoadedPackage again;
    REQUIRE_MESSAGE(config::loadPackage(source, config::PackageLimits{}, again, report), report.message());
    REQUIRE(again.presets.size() == before + 1);
    CHECK(again.presets[index].name == "Saved Copy");
    CHECK(again.presets[index].settings.outputGainDb == -4.0f);
    fs::remove_all(base);
}
