#include <doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <cmath>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "jamzero/dsp/stage_effect.hpp"
#include "jamzero/desktop/file_settings_store.hpp"
#include "jamzero/sim/virtual_audio.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/testkit/alloc_guard.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "package_fixtures.hpp"

#include <fstream>
#include <iterator>

using namespace jamzero;
using jamzero::testing::PackageBuilder;
using jamzero::testing::makeStandardPackage;
using domain::Command;
using domain::CommandStatus;
using domain::DeviceMode;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;

class TestClock final : public IClock {
public:
    std::atomic<uint64_t> now{0};  // a test moves it
    uint64_t nowNs() const noexcept override { return now.load(); }
    uint64_t cycles() const noexcept override {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
};

// Peers are unreachable in these tests: datagrams go nowhere
class DropTransport final : public network::IPacketTransport {
public:
    void sendPacket(const uint8_t*, uint32_t, const network::Endpoint&) noexcept override {}
};

std::string text(PackageBuilder& b, const std::string& path) {
    const auto* bytes = b.source.find(path);
    return std::string(bytes->begin(), bytes->end());
}

std::string replaceOnce(std::string s, const std::string& from, const std::string& to) {
    const size_t pos = s.find(from);
    REQUIRE_MESSAGE(pos != std::string::npos, from);
    s.replace(pos, from.size(), to);
    return s;
}

// A node host fed by a sine "guitar", driven block by block from the test
struct Rig {
    std::shared_ptr<config::MemoryFileSource> source;
    TestClock clock;
    DropTransport transport;
    sim::SineInput input;
    sim::CaptureOutput output;
    node::NodeHost host;
    node::NodeController controller;
    std::string error;

    explicit Rig(const PackageBuilder& pkg, node::ControllerSettings settings = {})
        : source(std::make_shared<config::MemoryFileSource>(pkg.source)),
          input(1, 220.0, 0.3, kRate),
          output(2, kRate * 20),
          host(output, kBlock),
          controller(host, input, transport, clock, std::move(settings)) {
        network::initAooRuntime(16u << 20);
    }

    bool import() { return controller.importPackage(source, &error); }

    void run(int blocks) {
        for (int i = 0; i < blocks; ++i) {
            host.processAudioBlock();
            controller.service();  // the service thread: card player and tuner
        }
        host.collectRetired();
    }

    uint64_t hash() const {
        uint64_t h = 0;
        for (uint32_t c = 0; c < 2; ++c) h = h * 1099511628211ull ^ testkit::hashSignal(output.channel(c));
        return h;
    }

    // Largest sample-to-sample step of the left channel inside [begin, end) frames
    float maxStep(size_t begin, size_t end) const {
        const auto& ch = output.channel(0);
        end = std::min(end, output.frames());
        float step = 0.0f;
        for (size_t i = std::max<size_t>(begin, 1); i < end; ++i) step = std::max(step, std::fabs(ch[i] - ch[i - 1]));
        return step;
    }
};

// Largest step of the last 100 blocks written so far (the steady sound of the current configuration)
float steadyStep(const Rig& rig) {
    const size_t end = rig.output.frames();
    return rig.maxStep(end - kBlock * 100, end);
}

PackageBuilder standardPackage() {
    PackageBuilder b;
    makeStandardPackage(b);
    return b;
}

node::ControllerSettings forcedMode(DeviceMode mode) {
    node::ControllerSettings s;
    s.overrideMode = true;
    s.mode = mode;
    return s;
}

}  // namespace

TEST_CASE("Each operating mode is a different audio graph built from the same package") {
    PackageBuilder b = standardPackage();

    {
        Rig rig(b);
        REQUIRE_MESSAGE(rig.import(), rig.error);
        const auto inst = rig.host.current();
        CHECK(inst->mode == DeviceMode::Guitar);
        REQUIRE(inst->chain != nullptr);
        const auto& cfg = inst->node->config();
        REQUIRE(cfg.localInputs.size() == 1);
        CHECK(cfg.routing.inputs[0].channels == 2);  // stereo after a stereo effect, from one capture channel
        CHECK(cfg.localInputs[0].captureChannels == 1);
        CHECK(cfg.routing.inputs[0].sendToNetwork);
        CHECK(cfg.sendStreams.size() == 1);
        CHECK(cfg.sendStreams[0].channels == 0);  // the input's two: the room hears the chain in stereo
        CHECK(cfg.sendStreams[0].destinations.size() == 1);  // only the bass takes our guitar
        REQUIRE(cfg.receiveStreams.size() == 2);
        CHECK(cfg.receiveStreams[0].busInputId == node::kFirstPeerInputId);
        CHECK(cfg.receiveStreams[1].busInputId == node::kFirstPeerInputId + 1);
        CHECK(cfg.receiveStreams[1].channels == 2);
        CHECK(cfg.name == "Guitar Node A");
        CHECK(cfg.routing.masterGainDb == doctest::Approx(-6.0f));
        CHECK(cfg.aoo.sinkLatencySeconds == doctest::Approx(0.005));  // the package's 10 ms, capped for playing in a room
        CHECK(cfg.aoo.adaptiveLatency);
        CHECK(cfg.aoo.bitDepth == network::PcmBitDepth::Int24);
        const auto state = inst->node->device().snapshot();
        CHECK(state->presets.size() == 2);
        CHECK(state->presets[1].name == "Crunch");
        CHECK(state->presetIndex == 0);
        CHECK(state->rooms.size() == 1);
        CHECK(state->roomIndex == 0);
        // The local guitar and the track player (the package can be recorded to) are not peers, the streams from the room are
        REQUIRE(state->streams.size() == 4);
        CHECK_FALSE(state->streams[0].remote);
        CHECK(state->streams[1].id == node::kTrackInputId);
        CHECK_FALSE(state->streams[1].remote);
        CHECK(state->streams[2].remote);
        CHECK(state->streams[3].remote);
        CHECK(cfg.sendStreams[0].mixInputId == node::kTrackInputId);  // the room hears the track inside our stream
        CHECK(rig.controller.report().presets.size() == 2);
    }
    {
        Rig rig(b, forcedMode(DeviceMode::Audio));
        REQUIRE_MESSAGE(rig.import(), rig.error);
        const auto inst = rig.host.current();
        CHECK(inst->chain == nullptr);  // no neural processing in audio mode
        CHECK(inst->node->config().routing.inputs[0].name == "Line");
        CHECK(inst->node->config().receiveStreams.size() == 2);
    }
    {
        Rig rig(b, forcedMode(DeviceMode::Monitor));
        REQUIRE_MESSAGE(rig.import(), rig.error);
        const auto& cfg = rig.host.current()->node->config();
        CHECK(cfg.localInputs.empty());
        CHECK(cfg.sendStreams.empty());  // monitor mode never sends
        CHECK(cfg.receiveStreams.size() == 2);
        rig.run(200);
        CHECK(testkit::peak(rig.output.channel(0)) == 0.0);  // nothing to hear
    }
    {
        // Guitar monitors locally and hears the room even if the package says otherwise ("jam" reads as guitar); Audio
        // follows the package
        PackageBuilder quiet;
        makeStandardPackage(quiet);
        std::string cfgText = replaceOnce(text(quiet, "config.json"), "\"local\": true", "\"local\": false");
        cfgText = replaceOnce(cfgText, "\"remote\": true", "\"remote\": false");
        quiet.source.add("config.json", replaceOnce(cfgText, "\"mode\": \"guitar\"", "\"mode\": \"jam\""));
        Rig guitar(quiet);
        REQUIRE_MESSAGE(guitar.import(), guitar.error);
        CHECK(guitar.host.current()->mode == DeviceMode::Guitar);
        const auto& cfg = guitar.host.current()->node->config();
        CHECK(guitar.host.current()->chain != nullptr);
        CHECK(cfg.routing.inputs[0].monitor);
        CHECK(cfg.receiveStreams.size() == 2);

        Rig audio(quiet, forcedMode(DeviceMode::Audio));
        REQUIRE_MESSAGE(audio.import(), audio.error);
        CHECK_FALSE(audio.host.current()->node->config().routing.inputs[0].monitor);
        CHECK(audio.host.current()->node->config().aoo.sinkLatencySeconds == doctest::Approx(0.005));  // every mode plays live
        CHECK(audio.host.current()->node->config().aoo.adaptiveLatency);
    }
}

TEST_CASE("The guitar mode outputs the processed guitar and the configured preset is audible") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    rig.run(400);
    CHECK(testkit::peak(rig.output.channel(0)) > 0.01);
    CHECK(testkit::peak(rig.output.channel(0)) < 1.0);
    for (const float v : rig.output.channel(0)) REQUIRE(std::isfinite(v));
}

TEST_CASE("Selecting a preset changes the sound without a click") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    rig.run(300);
    const size_t before = rig.output.frames();
    const float stepBefore = steadyStep(rig);
    const double levelBefore = testkit::rms(rig.output.channel(0), before - kBlock * 100, before);

    CHECK(rig.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);
    rig.run(300);
    const size_t after = rig.output.frames();
    const float stepAfter = steadyStep(rig);
    const double levelAfter = testkit::rms(rig.output.channel(0), after - kBlock * 100, after);

    CHECK(rig.host.current()->node->device().snapshot()->presetIndex == 1);
    CHECK(rig.controller.stats().presetChanges == 1);
    CHECK(levelAfter != doctest::Approx(levelBefore).epsilon(0.02));  // a different amp and cabinet
    CHECK(rig.maxStep(before, after) <= 1.5f * std::max(stepBefore, stepAfter));

    // Going back restores the first sound
    CHECK(rig.controller.submit(Command::selectPreset(0)) == CommandStatus::Ok);
    rig.run(300);
    CHECK(testkit::rms(rig.output.channel(0), rig.output.frames() - kBlock * 100, rig.output.frames()) ==
          doctest::Approx(levelBefore).epsilon(0.02));
}

TEST_CASE("A preset that cannot be prepared is rejected and the running sound is untouched") {
    PackageBuilder b = standardPackage();

    Rig control(b);
    REQUIRE_MESSAGE(control.import(), control.error);
    control.run(400);

    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    rig.run(150);
    // Damage appears after the import (card removed, file changed): preparing the preset fails
    rig.source->find("models/crunch-amp.json")->resize(300);
    CHECK(rig.controller.submit(Command::selectPreset(1)) == CommandStatus::Failed);
    CHECK(rig.controller.lastError().find("crunch-amp.json") != std::string::npos);
    CHECK(rig.controller.submit(Command::selectPreset(9)) == CommandStatus::InvalidArgument);
    CHECK(rig.controller.submit(Command::selectPreset(-1)) == CommandStatus::InvalidArgument);
    rig.run(250);

    CHECK(rig.host.current()->node->device().snapshot()->presetIndex == 0);
    CHECK(rig.controller.stats().failedCommands == 1);
    CHECK(rig.controller.stats().presetChanges == 0);
    CHECK(rig.hash() == control.hash());
}

TEST_CASE("Mode changes carry the user's levels over and never click") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(rig.controller.submit(Command::setVolume(-9.0f)) == CommandStatus::Ok);
    CHECK(rig.controller.submit(Command::setGain(3.0f)) == CommandStatus::Ok);
    CHECK(rig.controller.submit(Command::setStreamGain(node::kFirstPeerInputId, -4.0f)) == CommandStatus::Ok);
    CHECK(rig.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);
    rig.run(300);

    for (const DeviceMode mode : {DeviceMode::Audio, DeviceMode::Monitor, DeviceMode::Guitar}) {
        CAPTURE(domain::deviceModeName(mode));
        const size_t at = rig.output.frames();
        const float stepBefore = steadyStep(rig);
        CHECK(rig.controller.submit(Command::changeMode(mode)) == CommandStatus::Ok);
        rig.run(300);
        CHECK(rig.controller.mode() == mode);
        CHECK(rig.host.current()->mode == mode);

        const auto state = rig.host.current()->node->device().snapshot();
        CHECK(state->mode == mode);
        CHECK(state->volumeDb == doctest::Approx(-9.0f));
        CHECK(state->presetIndex == 1);
        if (const auto* s = state->findStream(node::kFirstPeerInputId)) CHECK(s->gainDb == doctest::Approx(-4.0f));
        if (mode != DeviceMode::Monitor) CHECK(state->inputGainDb == doctest::Approx(3.0f));

        // Levels differ between modes, but the switch itself must never add a spike
        CHECK(rig.maxStep(at, rig.output.frames()) <= 1.5f * std::max(stepBefore, steadyStep(rig)) + 1e-4f);
        // Between the fades the output holds 10 ms of silence while the new instance's first (slow) blocks run
        size_t run = 0, longest = 0;
        for (size_t i = at; i < rig.output.frames(); ++i) {
            run = rig.output.channel(0)[i] == 0.0f ? run + 1 : 0;
            longest = std::max(longest, run);
        }
        CHECK(longest >= 480);
        if (mode == DeviceMode::Guitar) rig.controller.submit(Command::setGain(3.0f));  // monitor mode could not keep it
    }
    CHECK(rig.controller.stats().modeChanges == 3);
    CHECK(rig.controller.submit(Command::changeMode(DeviceMode::Guitar)) == CommandStatus::Ok);  // already active
    CHECK(rig.controller.stats().modeChanges == 3);
    // Old graphs are released once the audio thread has moved on
    CHECK(rig.host.collectRetired() == 0);
}

TEST_CASE("A mode the package cannot support is refused and the current mode keeps running") {
    PackageBuilder noPresets;
    noPresets.add("config.json", R"({"schema_version":1,"device":{"mode":"audio"}})");

    Rig control(noPresets);
    REQUIRE_MESSAGE(control.import(), control.error);
    control.run(300);

    Rig rig(noPresets);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    rig.run(100);
    CHECK(rig.controller.submit(Command::changeMode(DeviceMode::Guitar)) == CommandStatus::Failed);
    CHECK(rig.controller.lastError().find("needs a preset") != std::string::npos);
    rig.run(200);
    CHECK(rig.controller.mode() == DeviceMode::Audio);
    CHECK(rig.host.current()->mode == DeviceMode::Audio);
    CHECK(rig.controller.stats().failedCommands == 1);
    CHECK(rig.hash() == control.hash());

    // Monitor mode needs nothing, so it works
    CHECK(rig.controller.submit(Command::changeMode(DeviceMode::Monitor)) == CommandStatus::Ok);
}

TEST_CASE("Importing a package is all or nothing") {
    PackageBuilder good = standardPackage();

    Rig control(good);
    REQUIRE_MESSAGE(control.import(), control.error);
    control.run(400);

    Rig rig(good);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    rig.run(150);

    // Corrupted package: nothing changes
    auto bad = std::make_shared<config::MemoryFileSource>(good.source);
    bad->find("models/clean-amp.json")->resize(200);
    std::string err;
    CHECK_FALSE(rig.controller.importPackage(bad, &err));
    CHECK(err.find("clean-amp.json") != std::string::npos);
    CHECK(rig.controller.report().ok() == false);
    CHECK_FALSE(rig.controller.importPackage(nullptr, &err));
    CHECK(rig.controller.stats().importFailures == 2);
    CHECK(rig.host.current()->mode == DeviceMode::Guitar);

    // A valid package that fails to start (mode needs a preset the package does not have) also changes nothing
    PackageBuilder presetless;
    presetless.add("config.json", R"({"schema_version":1,"device":{"mode":"guitar"}})");
    CHECK_FALSE(rig.controller.importPackage(std::make_shared<config::MemoryFileSource>(presetless.source), &err));
    rig.run(250);
    CHECK(rig.hash() == control.hash());
    // Later preset changes still read from the original package
    CHECK(rig.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);

    // A different valid package replaces the configuration
    PackageBuilder next;
    next.add("config.json", R"({"schema_version":1,"device":{"name":"Second","mode":"audio"},"audio":{"output_gain_db":-3}})");
    CHECK(rig.controller.importPackage(std::make_shared<config::MemoryFileSource>(next.source), &err));
    rig.run(200);
    CHECK(rig.host.current()->mode == DeviceMode::Audio);
    CHECK(rig.host.current()->node->config().name == "Second");
    CHECK(rig.controller.stats().imports == 2);
}

TEST_CASE("Rooms are switched by rebuilding the network side only") {
    PackageBuilder rooms;
    makeStandardPackage(rooms);
    std::string cfg = text(rooms, "config.json");
    cfg = replaceOnce(cfg, "\"rooms\": [{\"id\": \"studio\"",
                      "\"rooms\": [{\"id\": \"garage\", \"name\": \"Garage\", \"peers\": [{\"name\": \"solo\", "
                      "\"address\": \"10.0.1.9:9000\", \"send_sink\": 5}]},\n    {\"id\": \"studio\"");
    rooms.source.add("config.json", cfg);

    Rig rig(rooms);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(rig.controller.room() == "studio");
    CHECK(rig.host.current()->node->device().snapshot()->roomIndex == 1);
    CHECK(rig.host.current()->node->config().sendStreams[0].destinations.size() == 1);
    CHECK(rig.host.current()->node->config().sendStreams[0].destinations[0].remoteSinkId == 1);

    rig.run(100);
    CHECK(rig.controller.submit(Command::selectRoom(0)) == CommandStatus::Ok);
    rig.run(100);
    CHECK(rig.controller.room() == "garage");
    const auto& cfgNow = rig.host.current()->node->config();
    REQUIRE(cfgNow.sendStreams.size() == 1);
    CHECK(cfgNow.sendStreams[0].destinations.size() == 1);
    CHECK(cfgNow.sendStreams[0].destinations[0].remoteSinkId == 5);
    CHECK(cfgNow.receiveStreams.empty());
    CHECK(rig.host.current()->node->device().snapshot()->roomIndex == 0);
    CHECK(rig.controller.stats().roomChanges == 1);

    CHECK(rig.controller.submit(Command::selectRoom(0)) == CommandStatus::Ok);  // already there
    CHECK(rig.controller.stats().roomChanges == 1);
    CHECK(rig.controller.submit(Command::selectRoom(5)) == CommandStatus::InvalidArgument);
    CHECK(rig.controller.submit(Command::selectRoom(-1)) == CommandStatus::InvalidArgument);
}

TEST_CASE("Commands are refused before a configuration exists") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    CHECK_FALSE(rig.controller.hasConfiguration());
    CHECK(rig.controller.submit(Command::setVolume(-3.0f)) == CommandStatus::Unsupported);
    CHECK(rig.controller.submit(Command::selectPreset(0)) == CommandStatus::Unsupported);
    rig.run(10);  // nothing to run, nothing breaks
    CHECK(rig.output.frames() == 0);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(rig.controller.hasConfiguration());
}

TEST_CASE("The audio thread never allocates, including while it adopts a new graph") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);

    testkit::AllocGuard guard;
    uint64_t audioAllocations = 0;
    const auto measured = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
            const uint64_t before = guard.allocations();
            rig.host.processAudioBlock();
            audioAllocations += guard.allocations() - before;
        }
    };
    measured(100);
    // Preparation runs on the control thread and is allowed to allocate
    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
    measured(200);  // fade out, adoption and fade in all happen inside these blocks
    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Guitar)) == CommandStatus::Ok);
    measured(200);
    REQUIRE(rig.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);
    measured(200);
    CHECK(audioAllocations == 0);
    CHECK(rig.host.activeSeq() == 3);
}

TEST_CASE("Switching modes from a control thread while audio runs is safe") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);

    std::atomic<bool> stop{false};
    std::atomic<uint64_t> blocks{0};
    std::thread audio([&] {
        while (!stop.load()) {
            rig.host.processAudioBlock();
            blocks.fetch_add(1);
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    });

    const DeviceMode modes[] = {DeviceMode::Audio, DeviceMode::Monitor, DeviceMode::Guitar};
    for (int i = 0; i < 24; ++i) {
        const CommandStatus status = rig.controller.submit(Command::changeMode(modes[i % 3]));
        CHECK(status == CommandStatus::Ok);
        if (i % 3 == 0) rig.controller.submit(Command::selectPreset(i % 2));
        // Let the audio thread run a few blocks so adoption and retirement interleave with control calls
        const uint64_t target = blocks.load() + 20;
        while (blocks.load() < target) std::this_thread::sleep_for(std::chrono::microseconds(200));
        rig.host.collectRetired();
    }
    stop = true;
    audio.join();

    CHECK(rig.controller.stats().modeChanges == 24);
    rig.host.processAudioBlock();
    for (uint32_t c = 0; c < 2; ++c) {
        for (const float v : rig.output.channel(c)) REQUIRE(std::isfinite(v));
    }
    rig.run(30);  // let the last pending graph be adopted
    CHECK(rig.host.activeSeq() == rig.host.current()->seq);
}

TEST_CASE("The last mode, preset and room come back at the next boot without a screen") {
    PackageBuilder b = standardPackage();
    auto store = std::make_shared<node::MemorySettingsStore>();
    node::ControllerSettings settings;
    settings.store = store;

    {
        Rig rig(b, settings);
        REQUIRE_MESSAGE(rig.import(), rig.error);
        CHECK(store->saves == 1);  // the first boot only remembers the device secret it drew (rooms: member ids)
        CHECK(rig.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);
        CHECK(rig.controller.submit(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
        CHECK(store->saves == 3);
        node::SavedSettings saved;
        REQUIRE(store->load(saved));
        CHECK(saved.mode == DeviceMode::Audio);
        CHECK(saved.presetId == "crunch");
        CHECK(saved.room == "studio");
    }
    {
        // A fresh boot of the same package starts where the player left it
        Rig rig(b, settings);
        REQUIRE_MESSAGE(rig.import(), rig.error);
        const auto inst = rig.host.current();
        CHECK(inst->mode == DeviceMode::Audio);
        CHECK(inst->chain == nullptr);
        const auto state = inst->node->device().snapshot();
        CHECK(state->mode == DeviceMode::Audio);
        CHECK(state->presetIndex == 1);
        // Importing again while running goes back to the package: the saved values are for the first import only
        CHECK(rig.import());
        CHECK(rig.host.current()->mode == DeviceMode::Guitar);
    }
}

TEST_CASE("Saved choices that no longer exist are ignored and a forced mode wins") {
    PackageBuilder b = standardPackage();
    auto store = std::make_shared<node::MemorySettingsStore>();
    node::SavedSettings stale;
    stale.hasMode = true;
    stale.mode = DeviceMode::Monitor;
    stale.presetId = "deleted-preset";
    stale.hasRoom = true;
    stale.room = "deleted-room";
    store->save(stale);

    node::ControllerSettings settings;
    settings.store = store;
    {
        Rig rig(b, settings);
        REQUIRE_MESSAGE(rig.import(), rig.error);
        const auto inst = rig.host.current();
        CHECK(inst->mode == DeviceMode::Monitor);  // still valid
        const auto state = inst->node->device().snapshot();
        CHECK(state->presetIndex == 0);            // package default instead of the missing preset
        CHECK(state->roomIndex == 0);
    }
    {
        node::ControllerSettings forced = forcedMode(DeviceMode::Audio);
        forced.store = store;
        Rig rig(b, forced);
        REQUIRE_MESSAGE(rig.import(), rig.error);
        CHECK(rig.host.current()->mode == DeviceMode::Audio);
    }
}

TEST_CASE("The settings text form and the file store survive garbage and round trips") {
    node::SavedSettings s;
    s.hasMode = true;
    s.mode = DeviceMode::Monitor;
    s.presetId = "lead";
    s.hasRoom = true;
    s.room = "";
    node::SavedSettings back;
    REQUIRE(node::decodeSettings(node::encodeSettings(s), back));
    CHECK(back.mode == DeviceMode::Monitor);
    CHECK(back.presetId == "lead");
    CHECK(back.hasRoom);
    CHECK(back.room.empty());

    node::SavedSettings unchanged;
    CHECK_FALSE(node::decodeSettings("", unchanged));
    CHECK_FALSE(node::decodeSettings("mode=banana\nnonsense\n\x01\x02", unchanged));
    CHECK_FALSE(unchanged.hasMode);

    const auto path = std::filesystem::temp_directory_path() / "jamzero_settings_test.txt";
    std::filesystem::remove(path);
    desktop::FileSettingsStore file(path.string());
    node::SavedSettings missing;
    CHECK_FALSE(file.load(missing));
    REQUIRE(file.save(s));
    node::SavedSettings loaded;
    REQUIRE(file.load(loaded));
    CHECK(loaded.presetId == "lead");
    CHECK_FALSE(std::filesystem::exists(path.string() + ".tmp"));
    std::filesystem::remove(path);
}

namespace {

// Package as a read-only card would show it
class ReadOnlyView final : public config::IFileSource {
public:
    explicit ReadOnlyView(std::shared_ptr<config::MemoryFileSource> inner) : inner_(std::move(inner)) {}
    bool fileSize(const std::string& path, uint64_t& size) override { return inner_->fileSize(path, size); }
    bool read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) override {
        return inner_->read(path, maxBytes, out, error);
    }

private:
    std::shared_ptr<config::MemoryFileSource> inner_;
};

constexpr int kEffectGate = 1;
constexpr int kEffectAmp = 3;
constexpr int kEffectOutput = 7;
constexpr int kEffectAddPre = 2;

std::shared_ptr<const domain::DeviceState> stateOf(Rig& rig) { return rig.host.current()->node->device().snapshot(); }

// Peak of the left channel over the blocks played from now on
double playedPeak(Rig& rig, int blocks) {
    const size_t from = rig.output.frames();
    rig.run(blocks);
    const auto& ch = rig.output.channel(0);
    double peak = 0.0;
    for (size_t i = from; i < ch.size(); ++i) peak = std::max(peak, static_cast<double>(std::fabs(ch[i])));
    return peak;
}

}  // namespace

TEST_CASE("The device exposes the effects of the active preset") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    const auto state = stateOf(rig);
    REQUIRE(state->effects.size() == 8);
    CHECK_FALSE(state->presetModified);
    CHECK(state->presetsWritable);
    CHECK(state->effects[kEffectGate].id == "gate");
    CHECK(state->effects[kEffectGate].toggleable);
    CHECK(state->effects[kEffectGate].enabled);  // the noise reduction is on by default
    REQUIRE(state->effects[kEffectGate].params.size() == 5);
    CHECK(state->effects[kEffectGate].params[0].value == doctest::Approx(6.0f));  // reduction
    CHECK(state->effects[kEffectGate].params[1].value == 0.0f);                   // no hard gate
    CHECK(state->effects[kEffectAmp].toggleable);
    CHECK(state->effects[kEffectAmp].enabled);
    CHECK(state->effects[0].params[0].value == doctest::Approx(-2.0f));       // clean preset input trim
    CHECK(state->effects[kEffectOutput].params[0].value == doctest::Approx(-3.0f));

    // Another preset shows its own values
    REQUIRE(rig.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);
    const auto crunch = stateOf(rig);
    CHECK(crunch->effects[kEffectGate].enabled);
    CHECK(crunch->effects[kEffectGate].params[1].value == 1.0f);  // its hard gate
    CHECK(crunch->effects[kEffectGate].params[2].value == doctest::Approx(-55.0f));
    CHECK_FALSE(crunch->presetModified);
}

TEST_CASE("Audio mode has no effects and refuses effect commands") {
    PackageBuilder b = standardPackage();
    Rig rig(b, forcedMode(DeviceMode::Audio));
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(stateOf(rig)->effects.empty());
    CHECK(rig.controller.submit(Command::setEffectEnabled(kEffectGate, true)) == CommandStatus::Unsupported);
    CHECK(rig.controller.submit(Command::savePreset()) == CommandStatus::Unsupported);
}

TEST_CASE("A room change keeps the guitar chain and its unsaved edits, and only the node is announced to the platform") {
    PackageBuilder b = standardPackage();
    node::ControllerSettings settings;
    std::vector<bool> told;
    settings.onNodeBuild = [&](bool building) { told.push_back(building); };
    Rig rig(b, settings);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(told == std::vector<bool>{true, false, true, false});  // around the chain, not during it
    rig.run(300);
    const double before = playedPeak(rig, 200);
    REQUIRE(before > 0.01);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, -23.0f)) == CommandStatus::Ok);
    const auto edited = stateOf(rig);
    const auto* chain = rig.host.current()->chain.get();

    told.clear();
    REQUIRE(rig.controller.submit(Command::createRoom("")) == CommandStatus::Ok);
    CHECK(told == std::vector<bool>{true, false});
    rig.run(300);
    CHECK(playedPeak(rig, 200) < before * 0.2);
    REQUIRE(rig.controller.submit(Command::leaveRoom()) == CommandStatus::Ok);
    rig.run(300);
    CHECK(rig.controller.room().empty());
    CHECK(rig.host.current()->chain.get() == chain);
    CHECK(playedPeak(rig, 200) < before * 0.2);
    const auto now = stateOf(rig);
    CHECK(now->presetModified);
    CHECK(now->modelPath == edited->modelPath);
    REQUIRE(now->effects.size() == edited->effects.size());
    CHECK(now->effects[kEffectOutput].params[0].value == edited->effects[kEffectOutput].params[0].value);

    // Edits still reach the chain, and choosing the preset again reverts them
    REQUIRE(rig.controller.submit(Command::selectPreset(now->presetIndex)) == CommandStatus::Ok);
    rig.run(300);
    CHECK(playedPeak(rig, 200) > before * 0.5);
    CHECK_FALSE(stateOf(rig)->presetModified);

    // Another mode drops the chain
    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
    rig.run(100);
    CHECK(rig.host.current()->chain == nullptr);
}

TEST_CASE("Editing an effect changes the sound and marks the preset modified") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    rig.run(300);
    const double before = playedPeak(rig, 200);
    REQUIRE(before > 0.01);

    CHECK(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, -23.0f)) == CommandStatus::Ok);  // 20 dB down
    CHECK(stateOf(rig)->presetModified);
    rig.run(300);
    const double after = playedPeak(rig, 200);
    CHECK(after < before * 0.2);

    // Bypassing the amp changes the sound too
    CHECK(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, -3.0f)) == CommandStatus::Ok);
    rig.run(300);
    const double withAmp = playedPeak(rig, 200);
    CHECK(rig.controller.submit(Command::setEffectEnabled(kEffectAmp, false)) == CommandStatus::Ok);
    rig.run(300);
    const double withoutAmp = playedPeak(rig, 200);
    CHECK(std::fabs(withAmp - withoutAmp) > 0.001);
    CHECK_FALSE(stateOf(rig)->effects[kEffectAmp].enabled);

    CHECK(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, 99.0f)) == CommandStatus::Clamped);
    CHECK(rig.controller.submit(Command::setEffectEnabled(0, false)) == CommandStatus::Unsupported);  // trim
}

TEST_CASE("The amp row holds the knobs of a model that has knobs, and turning one changes the sound without a gap") {
    PackageBuilder b;
    jamzero::testing::makeKnobAmpPackage(b);
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(stateOf(rig)->effects[kEffectAmp].params.empty());  // the first preset runs a network
    REQUIRE(rig.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);

    constexpr int kGain = 0, kVolume = 5;
    const auto state = stateOf(rig);
    const domain::EffectState& amp = state->effects[kEffectAmp];
    REQUIRE(amp.params.size() == 20);
    CHECK(amp.mainParams == 6);
    CHECK(amp.params[kGain].name == "Gain");
    CHECK(amp.params[kGain].value == 3.0f);       // the preset file
    CHECK(amp.params[kVolume].name == "Volume");
    CHECK(amp.params[kVolume].unit == "dB");
    CHECK(amp.params[kVolume].value == -6.0f);
    CHECK(amp.params[1].value == doctest::Approx(0.0f));  // Bass: the model file

    // Volume 6 dB down: half the level, reached without a step larger than the wave already has
    rig.run(400);
    const size_t before = rig.output.frames();
    const float stepBefore = steadyStep(rig);
    const double levelBefore = testkit::rms(rig.output.channel(0), before - kBlock * 100, before);
    REQUIRE(levelBefore > 0.001);
    CHECK(rig.controller.submit(Command::setEffectParam(kEffectAmp, kVolume, -12.0f)) == CommandStatus::Ok);
    CHECK(stateOf(rig)->presetModified);
    rig.run(400);
    const size_t after = rig.output.frames();
    CHECK(testkit::rms(rig.output.channel(0), after - kBlock * 100, after) == doctest::Approx(levelBefore * 0.5012).epsilon(0.01));
    CHECK(rig.maxStep(before, after) <= 1.05f * stepBefore);
    // No gap: the quietest block of the transition is not quieter than the new level
    double quietest = 1.0;
    for (size_t at = before; at + kBlock * 4 <= after; at += kBlock * 4) quietest = std::min(quietest, testkit::rms(rig.output.channel(0), at, at + kBlock * 4));
    CHECK(quietest > levelBefore * 0.45);

    // Gain up: a different, more driven sound
    const double cleanCrest = testkit::peak(rig.output.channel(0), after - kBlock * 100, after) / testkit::rms(rig.output.channel(0), after - kBlock * 100, after);
    CHECK(rig.controller.submit(Command::setEffectParam(kEffectAmp, kGain, 9.0f)) == CommandStatus::Ok);
    rig.run(400);
    const size_t driven = rig.output.frames();
    const double drivenCrest = testkit::peak(rig.output.channel(0), driven - kBlock * 100, driven) / testkit::rms(rig.output.channel(0), driven - kBlock * 100, driven);
    CHECK(drivenCrest != doctest::Approx(cleanCrest).epsilon(0.02));
    CHECK(rig.controller.submit(Command::setEffectParam(kEffectAmp, kGain, 99.0f)) == CommandStatus::Clamped);
    CHECK(rig.controller.submit(Command::setEffectParam(kEffectAmp, 20, 1.0f)) == CommandStatus::InvalidArgument);

    // Saved: the knobs are in the preset file and come back after a restart
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectAmp, kGain, 7.5f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::savePreset()) == CommandStatus::Ok);
    const auto* saved = rig.source->find("presets/crunch.json");
    REQUIRE(saved != nullptr);
    const std::string savedText(saved->begin(), saved->end());
    CHECK(savedText.find("\"knobs\"") != std::string::npos);
    CHECK(savedText.find("\"gain\": 7.5") != std::string::npos);
    CHECK(savedText.find("\"volume\": -12") != std::string::npos);

    Rig again(b);
    again.source = rig.source;
    REQUIRE_MESSAGE(again.import(), again.error);
    REQUIRE(again.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);
    CHECK(stateOf(again)->effects[kEffectAmp].params[kGain].value == 7.5f);
    CHECK(stateOf(again)->effects[kEffectAmp].params[kVolume].value == -12.0f);

    // An unsaved turn is dropped by selecting the preset again, and the sound goes back with it
    again.run(400);
    const size_t savedEnd = again.output.frames();
    const double savedLevel = testkit::rms(again.output.channel(0), savedEnd - kBlock * 100, savedEnd);
    REQUIRE(again.controller.submit(Command::setEffectParam(kEffectAmp, kVolume, 0.0f)) == CommandStatus::Ok);
    again.run(400);
    REQUIRE(again.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);
    CHECK(stateOf(again)->effects[kEffectAmp].params[kVolume].value == -12.0f);
    CHECK_FALSE(stateOf(again)->presetModified);
    again.run(400);
    const size_t revertedEnd = again.output.frames();
    CHECK(testkit::rms(again.output.channel(0), revertedEnd - kBlock * 100, revertedEnd) == doctest::Approx(savedLevel).epsilon(0.01));
}

TEST_CASE("Stages are added, edited, replaced and removed around the amp") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(stateOf(rig)->effectTypes.size() >= 4);
    CHECK(stateOf(rig)->effects[kEffectAddPre].slot);
    CHECK(stateOf(rig)->effects[kEffectAddPre].type.empty());

    // A pitch stage before the amp: the row appears in front of the amp and a new add row follows it
    REQUIRE(rig.controller.submit(Command::setEffectType(kEffectAddPre, "pitch")) == CommandStatus::Ok);
    auto state = stateOf(rig);
    REQUIRE(state->effects.size() == 9);
    CHECK(state->presetModified);
    CHECK(state->effects[kEffectAddPre].id == "pitch");
    CHECK(state->effects[kEffectAddPre].type == "pitch");
    CHECK(state->effects[kEffectAddPre].toggleable);
    CHECK(state->effects[kEffectAddPre].params.size() == 5);
    CHECK(state->effects[kEffectAddPre + 1].slot);
    CHECK(state->effects[kEffectAddPre + 1].type.empty());
    CHECK(state->effects[kEffectAddPre + 2].id == "amp");

    // Its parameters and switch work like any other effect's
    CHECK(rig.controller.submit(Command::setEffectParam(kEffectAddPre, 0, -12.0f)) == CommandStatus::Ok);
    CHECK(rig.controller.submit(Command::setEffectEnabled(kEffectAddPre, false)) == CommandStatus::Ok);
    CHECK_FALSE(stateOf(rig)->effects[kEffectAddPre].enabled);
    CHECK(stateOf(rig)->effects[kEffectAddPre].params[0].value == doctest::Approx(-12.0f));

    // A tape delay after the EQ
    const int addPost = 6 + 1;
    REQUIRE(stateOf(rig)->effects[addPost].slot);
    REQUIRE(rig.controller.submit(Command::setEffectType(addPost, "delay_rhythm")) == CommandStatus::Ok);
    state = stateOf(rig);
    REQUIRE(state->effects.size() == 10);
    CHECK(state->effects[addPost].type == "delay_rhythm");
    CHECK(state->effects[addPost + 1].slot);
    CHECK(state->effects[addPost + 2].id == "output");

    // Replacing a type restores that type's defaults, an unknown type or a fixed row is refused
    CHECK(rig.controller.submit(Command::setEffectType(addPost, "delay_single")) == CommandStatus::Ok);
    CHECK(stateOf(rig)->effects[addPost].type == "delay_single");
    CHECK(rig.controller.submit(Command::setEffectType(addPost, "flanger")) == CommandStatus::InvalidArgument);
    CHECK(rig.controller.submit(Command::setEffectType(kEffectGate, "pitch")) == CommandStatus::Unsupported);
    CHECK(rig.controller.submit(Command::setEffectType(99, "pitch")) == CommandStatus::InvalidArgument);

    // The stages run: a delay after the amp adds energy after the signal stops
    rig.run(300);
    CHECK(rig.controller.submit(Command::setEffectType(kEffectAddPre, "")) == CommandStatus::Ok);
    state = stateOf(rig);
    CHECK(state->effects.size() == 9);
    CHECK(state->effects[kEffectAddPre].slot);
    CHECK(state->effects[kEffectAddPre].type.empty());
    CHECK(state->effects[kEffectAddPre + 1].id == "amp");

    // Save, then a restart brings the stage back with its values
    REQUIRE(rig.controller.submit(Command::setEffectParam(6, 2, 250.0f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::savePreset()) == CommandStatus::Ok);
    Rig again(b);
    again.source = rig.source;
    REQUIRE_MESSAGE(again.import(), again.error);
    const auto reloaded = stateOf(again);
    REQUIRE(reloaded->effects.size() == 9);
    CHECK(reloaded->effects[6].type == "delay_single");
    CHECK(reloaded->effects[6].params[2].value == doctest::Approx(250.0f));
    CHECK_FALSE(reloaded->presetModified);
}

TEST_CASE("Every stage type runs in the chain and sounds") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    rig.run(300);
    const double bare = playedPeak(rig, 200);
    REQUIRE(bare > 0.01);
    const auto types = stateOf(rig)->effectTypes;
    size_t built = 0;
    for (int t = 1; t < static_cast<int>(dsp::StageType::Count); ++t) built += dsp::stageTypeBuilt(static_cast<dsp::StageType>(t));
    REQUIRE(types.size() == built);
    for (const auto& t : types) {
        CAPTURE(t.id);
        REQUIRE(rig.controller.submit(Command::setEffectType(kEffectAddPre, t.id)) == CommandStatus::Ok);
        rig.run(300);
        const double peak = playedPeak(rig, 200);
        CHECK(std::isfinite(peak));
        CHECK(peak > 0.001);
        CHECK(peak < 20.0 * bare);
        REQUIRE(rig.controller.submit(Command::setEffectType(kEffectAddPre, "")) == CommandStatus::Ok);
    }
}

TEST_CASE("A zone holds four stages and selecting the preset again drops the changes") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    for (int i = 0; i < 4; ++i) REQUIRE(rig.controller.submit(Command::setEffectType(kEffectAddPre + i, i % 2 ? "pitch" : "delay_dual")) == CommandStatus::Ok);
    auto state = stateOf(rig);
    REQUIRE(state->effects.size() == 8 + 4 - 1 + 0);  // the add row of the full zone is gone
    CHECK(state->effects[kEffectAddPre + 4].id == "amp");
    CHECK(rig.controller.submit(Command::setEffectType(kEffectAddPre + 4, "pitch")) == CommandStatus::Unsupported);
    rig.run(100);
    REQUIRE(rig.controller.submit(Command::selectPreset(0)) == CommandStatus::Ok);
    state = stateOf(rig);
    CHECK_FALSE(state->presetModified);
    CHECK(state->effects.size() == 8);
}

TEST_CASE("Selecting the same preset again reverts the edits") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, -20.0f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::setEffectEnabled(kEffectGate, false)) == CommandStatus::Ok);
    REQUIRE(stateOf(rig)->presetModified);
    REQUIRE(rig.controller.submit(Command::selectPreset(0)) == CommandStatus::Ok);
    const auto state = stateOf(rig);
    CHECK_FALSE(state->presetModified);
    CHECK(state->effects[kEffectOutput].params[0].value == doctest::Approx(-3.0f));
    CHECK(state->effects[kEffectGate].enabled);
}

TEST_CASE("An imported preset is saved once, chosen, and never costs unsaved edits") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    rig.run(200);
    const auto snapshot = [&] { return rig.host.current()->node->device().snapshot(); };
    const size_t before = snapshot()->presets.size();
    const std::string file = R"({"schema_version": 1, "id": "riff", "name": "Riff", "output_gain_db": -6})";

    REQUIRE_MESSAGE(rig.controller.submit(Command::importPreset(file)) == CommandStatus::Ok, rig.controller.lastError());
    REQUIRE(snapshot()->presets.size() == before + 1);
    CHECK(snapshot()->presetIndex == static_cast<int32_t>(before));
    CHECK(snapshot()->presets.back().name == "Riff");

    // Again: chosen, not added twice
    REQUIRE(rig.controller.submit(Command::selectPreset(0)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::importPreset(file)) == CommandStatus::Ok);
    CHECK(snapshot()->presets.size() == before + 1);
    CHECK(snapshot()->presetIndex == static_cast<int32_t>(before));

    // Unsaved edits stay: another preset of the same name joins the list under an id of its own
    REQUIRE(rig.controller.submit(Command::selectPreset(0)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::setEffectEnabled(1, false)) == CommandStatus::Ok);
    REQUIRE(snapshot()->presetModified);
    REQUIRE(rig.controller.submit(Command::importPreset(R"({"schema_version": 1, "id": "riff", "name": "Riff", "output_gain_db": -9})")) == CommandStatus::Ok);
    CHECK(snapshot()->presets.size() == before + 2);
    CHECK(snapshot()->presetIndex == 0);
    CHECK(snapshot()->presetModified);
    CHECK(snapshot()->presets[before].id != snapshot()->presets[before + 1].id);

    // Nothing is written for what is not a preset, or names a file that is not here
    CHECK(rig.controller.submit(Command::importPreset("<html>")) == CommandStatus::InvalidArgument);
    CHECK(rig.controller.submit(Command::importPreset(R"({"schema_version": 1, "id": "x", "name": "X", "model": {"path": "models/none.nam"}})")) == CommandStatus::Failed);
    CHECK(rig.controller.submit(Command::importPreset(R"({"schema_version": 1, "id": "x", "name": "X", "model": {"path": "../../secret"}})")) == CommandStatus::InvalidArgument);
    CHECK(snapshot()->presets.size() == before + 2);
}

TEST_CASE("A preset from outside the package joins the list, sounds, and is what a revert brings back") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    rig.run(200);
    const size_t before = rig.host.current()->node->device().snapshot()->presets.size();

    config::PresetDoc doc;
    std::string error;
    REQUIRE(config::parsePreset(R"({"schema_version": 1, "id": "visitor", "name": "Visitor", "output_gain_db": -6})", config::PackageLimits{}, doc, &error));
    REQUIRE_MESSAGE(rig.controller.openPreset(doc, &error), error);
    rig.run(200);
    auto state = rig.host.current()->node->device().snapshot();
    REQUIRE(state->presets.size() == before + 1);
    CHECK(state->presetIndex == static_cast<int32_t>(before));
    CHECK(state->presets.back().name == "Visitor");
    CHECK_FALSE(state->presetModified);

    // The same id again replaces it; a revert drops the edits, not the document
    doc.settings.outputGainDb = -12.0f;
    REQUIRE(rig.controller.openPreset(doc, &error));
    REQUIRE(rig.controller.submit(Command::setEffectEnabled(1, false)) == CommandStatus::Ok);
    CHECK(rig.host.current()->node->device().snapshot()->presetModified);
    REQUIRE(rig.controller.submit(Command::selectPreset(static_cast<int32_t>(before))) == CommandStatus::Ok);
    config::PresetDoc edited;
    REQUIRE(rig.controller.editedPreset(edited));
    CHECK(edited.settings.outputGainDb == doctest::Approx(-12.0f));

    // A model that is not there: refused with a reason, nothing changed
    doc.id = "broken";
    doc.modelPath = "models/none.nam";
    error.clear();
    CHECK_FALSE(rig.controller.openPreset(doc, &error));
    CHECK_FALSE(error.empty());
    state = rig.host.current()->node->device().snapshot();
    CHECK(state->presets.size() == before + 1);
    CHECK(state->presets[static_cast<size_t>(state->presetIndex)].id == "visitor");
}

TEST_CASE("Overwrite writes the edits to the preset file and they survive a restart") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, -9.0f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectGate, 0, 7.5f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectGate, 1, 1.0f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectGate, 2, -70.0f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectGate, 4, 1.0f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::savePreset()) == CommandStatus::Ok);
    CHECK_FALSE(stateOf(rig)->presetModified);
    CHECK(rig.controller.stats().presetsSaved == 1);
    CHECK(stateOf(rig)->presets.size() == 2);

    // A second node over the same files, as after a reboot
    Rig again(b);
    again.source = rig.source;
    REQUIRE_MESSAGE(again.import(), again.error);
    const auto state = stateOf(again);
    CHECK(state->effects[kEffectOutput].params[0].value == doctest::Approx(-9.0f));
    CHECK(state->effects[kEffectGate].enabled);
    CHECK(state->effects[kEffectGate].params[0].value == doctest::Approx(7.5f));
    CHECK(state->effects[kEffectGate].params[1].value == 1.0f);
    CHECK(state->effects[kEffectGate].params[2].value == doctest::Approx(-70.0f));
    CHECK(state->effects[kEffectGate].params[4].value == 1.0f);  // 60 Hz mains
    // The other preset is untouched
    REQUIRE(again.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);
    CHECK(stateOf(again)->effects[kEffectGate].params[2].value == doctest::Approx(-55.0f));
}

TEST_CASE("Clone writes a new preset, selects it and leaves the original alone") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, -9.0f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::clonePreset("My Lead")) == CommandStatus::Ok);

    auto state = stateOf(rig);
    REQUIRE(state->presets.size() == 3);
    CHECK(state->presets[2].id == "my-lead");
    CHECK(state->presets[2].name == "My Lead");
    CHECK(state->presetIndex == 2);
    CHECK_FALSE(state->presetModified);
    CHECK(state->effects[kEffectOutput].params[0].value == doctest::Approx(-9.0f));

    // The original still has its saved value
    REQUIRE(rig.controller.submit(Command::selectPreset(0)) == CommandStatus::Ok);
    CHECK(stateOf(rig)->effects[kEffectOutput].params[0].value == doctest::Approx(-3.0f));
    REQUIRE(rig.controller.submit(Command::selectPreset(2)) == CommandStatus::Ok);
    CHECK(stateOf(rig)->effects[kEffectOutput].params[0].value == doctest::Approx(-9.0f));

    // Restart: the clone is part of the package and loads with its model and cabinet
    Rig again(b);
    again.source = rig.source;
    REQUIRE_MESSAGE(again.import(), again.error);
    const auto reloaded = stateOf(again);
    REQUIRE(reloaded->presets.size() == 3);
    REQUIRE(again.controller.submit(Command::selectPreset(2)) == CommandStatus::Ok);
    CHECK(stateOf(again)->effects[kEffectOutput].params[0].value == doctest::Approx(-9.0f));
}

TEST_CASE("Clone without a name picks the next free numbered name") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::clonePreset()) == CommandStatus::Ok);
    CHECK(stateOf(rig)->presets[2].name == "Clean 2");
    REQUIRE(rig.controller.submit(Command::clonePreset()) == CommandStatus::Ok);  // clones "Clean 2"
    CHECK(stateOf(rig)->presets[3].name == "Clean 3");
    CHECK(stateOf(rig)->presets[3].id == "clean-3");
}

TEST_CASE("Clone rejects an invalid name without touching the card") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(rig.controller.submit(Command::clonePreset(std::string(65, 'x'))) == CommandStatus::InvalidArgument);
    CHECK(rig.controller.submit(Command::clonePreset("caf\xc3\xa9")) == CommandStatus::InvalidArgument);
    CHECK(stateOf(rig)->presets.size() == 2);
    uint64_t size = 0;
    CHECK_FALSE(rig.source->fileSize("presets/xxxxxxxx.json", size));
}

TEST_CASE("A read-only package can be edited but not saved") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    auto readOnly = std::make_shared<ReadOnlyView>(rig.source);
    REQUIRE_MESSAGE(rig.controller.importPackage(readOnly, &rig.error), rig.error);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, -9.0f)) == CommandStatus::Ok);
    CHECK_FALSE(stateOf(rig)->presetsWritable);
    CHECK(rig.controller.submit(Command::savePreset()) == CommandStatus::Unsupported);
    CHECK(rig.controller.submit(Command::clonePreset("x")) == CommandStatus::Unsupported);
    CHECK(rig.controller.lastError().find("read-only") != std::string::npos);
    CHECK(stateOf(rig)->presetModified);  // the edits are still there, only unsaved
    CHECK(stateOf(rig)->presets.size() == 2);
}

TEST_CASE("A failed write keeps the edits and the previous files") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, -9.0f)) == CommandStatus::Ok);
    const std::string before = [&] {
        const auto* bytes = rig.source->find("presets/clean.json");
        return std::string(bytes->begin(), bytes->end());
    }();

    rig.source->failWrites(true);
    CHECK(rig.controller.submit(Command::savePreset()) == CommandStatus::Failed);
    CHECK(rig.controller.submit(Command::clonePreset("Nope")) == CommandStatus::Failed);
    CHECK(rig.controller.stats().failedCommands == 2);
    CHECK(stateOf(rig)->presetModified);
    CHECK(stateOf(rig)->presets.size() == 2);
    CHECK(stateOf(rig)->effects[kEffectOutput].params[0].value == doctest::Approx(-9.0f));
    const auto* bytes = rig.source->find("presets/clean.json");
    CHECK(std::string(bytes->begin(), bytes->end()) == before);

    // The card comes back: saving works again
    rig.source->failWrites(false);
    CHECK(rig.controller.submit(Command::savePreset()) == CommandStatus::Ok);
    CHECK_FALSE(stateOf(rig)->presetModified);
}

TEST_CASE("Changing the mode drops unsaved edits") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, -9.0f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Guitar)) == CommandStatus::Ok);
    const auto state = stateOf(rig);
    CHECK_FALSE(state->presetModified);
    CHECK(state->effects[kEffectOutput].params[0].value == doctest::Approx(-3.0f));
}

namespace {

std::vector<uint8_t> loadTrack(const char* name) {
    std::ifstream f(std::string(JAMZERO_PLAYER_FIXTURE_DIR) + "/" + name, std::ios::binary);
    REQUIRE_MESSAGE(f.good(), name);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

PackageBuilder packageWithTracks() {
    PackageBuilder b = standardPackage();
    b.addBytes("tracks/stereo_44k.mp3", loadTrack("stereo_44k.mp3"));
    b.addBytes("tracks/mono_48k.mp3", loadTrack("mono_48k.mp3"));
    b.add("tracks/notes.txt", "not a track");
    return b;
}

std::shared_ptr<const domain::DeviceState> playerState(Rig& rig) { return rig.host.current()->node->device().snapshot(); }

// Runs until the player reports a state; false when it never does
bool runUntilPlayback(Rig& rig, domain::PlaybackState state, int maxBlocks) {
    for (int i = 0; i < maxBlocks; ++i) {
        if (playerState(rig)->player.state == state) return true;
        rig.run(1);
    }
    return playerState(rig)->player.state == state;
}

}  // namespace

TEST_CASE("A package lists its tracks and plays one on demand") {
    PackageBuilder b = packageWithTracks();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    const auto idle = playerState(rig);
    REQUIRE(idle->tracks.size() == 2);
    CHECK(idle->tracks[0].name == "mono_48k");  // sorted, notes.txt ignored
    CHECK(idle->tracks[1].id == "tracks/stereo_44k.mp3");
    CHECK(idle->findStream(node::kTrackInputId) != nullptr);
    CHECK(idle->player.state == domain::PlaybackState::Stopped);
    rig.run(100);

    REQUIRE(rig.controller.submit(Command::playTrack(1)) == CommandStatus::Ok);
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Playing);
    CHECK(playerState(rig)->player.trackIndex == 1);
    rig.run(200);
    CHECK(playerState(rig)->player.positionMs > 0);
    CHECK(playerState(rig)->player.durationMs > 500);
    REQUIRE(runUntilPlayback(rig, domain::PlaybackState::Finished, 3000));
    CHECK(playerState(rig)->player.underruns == 0);
    CHECK(playerState(rig)->player.trackIndex == 1);
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Finished);
}

TEST_CASE("A muted track leaves the output untouched and an audible one changes it") {
    PackageBuilder b = packageWithTracks();
    PackageBuilder plain = standardPackage();
    Rig idle(plain);
    Rig muted(b);
    Rig audible(b);
    REQUIRE_MESSAGE(idle.import(), idle.error);
    REQUIRE_MESSAGE(muted.import(), muted.error);
    REQUIRE_MESSAGE(audible.import(), audible.error);
    REQUIRE(muted.controller.submit(Command::setStreamMute(node::kTrackInputId, true)) == CommandStatus::Ok);
    REQUIRE(muted.controller.submit(Command::playTrack(1)) == CommandStatus::Ok);
    REQUIRE(audible.controller.submit(Command::playTrack(1)) == CommandStatus::Ok);
    for (Rig* rig : {&idle, &muted, &audible}) rig->run(600);
    CHECK(muted.hash() == idle.hash());
    CHECK(audible.hash() != idle.hash());
    float peakDiff = 0.0f;
    for (size_t i = 0; i < idle.output.frames(); ++i) peakDiff = std::max(peakDiff, std::fabs(audible.output.channel(0)[i] - idle.output.channel(0)[i]));
    CHECK(peakDiff > 0.05f);
}

TEST_CASE("The track keeps playing across a mode change and stops on request") {
    PackageBuilder b = packageWithTracks();
    {
        // A track longer than the test: the same file six times
        const std::vector<uint8_t> one = loadTrack("stereo_44k.mp3");
        std::vector<uint8_t> six;
        for (int i = 0; i < 6; ++i) six.insert(six.end(), one.begin(), one.end());
        b.addBytes("tracks/zz_long.mp3", six);
    }
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::playTrack(2)) == CommandStatus::Ok);
    rig.run(300);
    const uint32_t before = playerState(rig)->player.positionMs;
    CHECK(before > 0);
    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
    rig.run(200);
    const auto after = playerState(rig);
    CHECK(after->tracks.size() == 3);
    CHECK(after->player.state == domain::PlaybackState::Playing);
    CHECK(after->player.trackIndex == 2);
    CHECK(after->player.positionMs > before);

    REQUIRE(rig.controller.submit(Command::stopTrack()) == CommandStatus::Ok);
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Stopped);
    rig.run(50);
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Stopped);
    // And it can play again
    REQUIRE(rig.controller.submit(Command::playTrack(1)) == CommandStatus::Ok);
    REQUIRE(runUntilPlayback(rig, domain::PlaybackState::Finished, 3000));
}

TEST_CASE("Seeking moves the position, restarts a finished track and is validated") {
    PackageBuilder b = packageWithTracks();
    {
        const std::vector<uint8_t> one = loadTrack("stereo_44k.mp3");
        std::vector<uint8_t> six;
        for (int i = 0; i < 6; ++i) six.insert(six.end(), one.begin(), one.end());
        b.addBytes("tracks/zz_long.mp3", six);
    }
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(rig.controller.submit(Command::seekTrack(500)) == CommandStatus::Failed);  // nothing loaded yet
    REQUIRE(rig.controller.submit(Command::playTrack(2)) == CommandStatus::Ok);
    rig.run(100);
    CHECK(rig.controller.submit(Command::seekTrack(-1)) == CommandStatus::InvalidArgument);
    REQUIRE(rig.controller.submit(Command::seekTrack(2500)) == CommandStatus::Ok);
    CHECK(playerState(rig)->player.positionMs >= 2500);  // the bar moves at once
    rig.run(200);
    const auto jumped = playerState(rig);
    CHECK(jumped->player.state == domain::PlaybackState::Playing);
    CHECK(jumped->player.positionMs >= 2500);
    CHECK(jumped->player.positionMs < 3600);
    CHECK(jumped->player.underruns == 0);

    // Past the end: clamped, and the track finishes
    CHECK(rig.controller.submit(Command::seekTrack(10000000)) == CommandStatus::Clamped);
    REQUIRE(runUntilPlayback(rig, domain::PlaybackState::Finished, 3000));
    // A finished track starts again from the tapped position
    REQUIRE(rig.controller.submit(Command::seekTrack(1000)) == CommandStatus::Ok);
    rig.run(200);
    const auto again = playerState(rig);
    CHECK(again->player.state == domain::PlaybackState::Playing);
    CHECK(again->player.trackIndex == 2);
    CHECK(again->player.positionMs >= 1000);
    CHECK(again->player.positionMs < 2500);
    REQUIRE(rig.controller.submit(Command::stopTrack()) == CommandStatus::Ok);
    CHECK(rig.controller.submit(Command::seekTrack(500)) == CommandStatus::Failed);  // stopped: nothing to jump in
}

TEST_CASE("Track commands are validated and report a track that cannot be opened") {
    PackageBuilder b = packageWithTracks();
    b.add("tracks/zz_broken.mp3", std::string(3000, 'x'));
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(rig.controller.submit(Command::playTrack(-1)) == CommandStatus::InvalidArgument);
    CHECK(rig.controller.submit(Command::playTrack(3)) == CommandStatus::InvalidArgument);
    CHECK(rig.controller.submit(Command::playTrack(2)) == CommandStatus::Failed);  // not an MP3
    CHECK(rig.controller.stats().failedCommands == 1);
    CHECK_FALSE(playerState(rig)->player.error.empty());
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Stopped);
    CHECK(rig.controller.submit(Command::playTrack(0)) == CommandStatus::Ok);
    CHECK(playerState(rig)->player.error.empty());

    // The device itself does not read files
    CHECK(rig.host.current()->node->device().apply(Command::playTrack(0)) == CommandStatus::Unsupported);
}

namespace {

// A card with nothing on it that cannot be written to
struct EmptyReadOnlySource final : config::IFileSource {
    bool fileSize(const std::string&, uint64_t&) override { return false; }
    bool read(const std::string&, uint64_t, std::vector<uint8_t>&, std::string*) override { return false; }
};

}  // namespace

TEST_CASE("Without files or a card to record to there is no player") {
    PackageBuilder b = standardPackage();
    node::ControllerSettings settings;
    settings.media = std::make_shared<EmptyReadOnlySource>();
    Rig rig(b, settings);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    const auto state = playerState(rig);
    CHECK(state->tracks.empty());
    CHECK(state->findStream(node::kTrackInputId) == nullptr);
    CHECK(rig.controller.submit(Command::playTrack(0)) == CommandStatus::Unsupported);
    CHECK(rig.controller.submit(Command::stopTrack()) == CommandStatus::Unsupported);
    CHECK(rig.controller.submit(Command::seekTrack(0)) == CommandStatus::Unsupported);
    CHECK(rig.controller.submit(Command::record(true)) == CommandStatus::Unsupported);
    CHECK_FALSE(state->recorder.available);
}

TEST_CASE("A device without its card says so in every graph") {
    PackageBuilder b = standardPackage();
    node::ControllerSettings settings;
    settings.media = std::make_shared<EmptyReadOnlySource>();
    settings.cardMissing = true;
    Rig rig(b, settings);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(playerState(rig)->recorder.cardMissing);
    CHECK_FALSE(playerState(rig)->recorder.available);
    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
    rig.run(50);
    CHECK(playerState(rig)->recorder.cardMissing);
}

TEST_CASE("Playing a track allocates nothing on the audio thread") {
    PackageBuilder b = packageWithTracks();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    testkit::AllocGuard guard;
    uint64_t audioAllocations = 0;
    REQUIRE(rig.controller.submit(Command::playTrack(1)) == CommandStatus::Ok);
    for (int i = 0; i < 1500; ++i) {
        const uint64_t before = guard.allocations();
        rig.host.processAudioBlock();
        audioAllocations += guard.allocations() - before;
        rig.controller.servicePlayer();
        if (i == 400) REQUIRE(rig.controller.submit(Command::seekTrack(300)) == CommandStatus::Ok);
        if (i == 700) REQUIRE(rig.controller.submit(Command::playTrack(0)) == CommandStatus::Ok);
    }
    CHECK(audioAllocations == 0);
}

TEST_CASE("The tuner names the note of the guitar and silences the output while it listens") {
    PackageBuilder b = standardPackage();
    Rig rig(b);  // the capture is a 220 Hz sine: A3
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(rig.host.current()->node->device().snapshot()->tuner.available);
    CHECK_FALSE(rig.host.current()->node->device().snapshot()->tuner.active);

    rig.run(400);
    const size_t before = rig.output.frames();
    CHECK(rig.maxStep(before - kBlock * 100, before) > 0.001f);  // the guitar is heard

    REQUIRE(rig.controller.submit(Command::setTuner(true)) == CommandStatus::Ok);
    rig.run(400);  // 0.5 s
    const auto tuned = rig.host.current()->node->device().snapshot()->tuner;
    CHECK(tuned.active);
    REQUIRE(tuned.voiced);
    CHECK(tuned.note == 9);
    CHECK(tuned.octave == 3);
    CHECK(std::fabs(tuned.cents) < 1.0f);
    CHECK(tuned.frequencyHz == doctest::Approx(220.0f).epsilon(0.002));
    const size_t after = rig.output.frames();
    CHECK(rig.maxStep(after - kBlock * 100, after) < 1e-4f);  // silent while tuning

    // Stopping brings the sound back and clears the note
    REQUIRE(rig.controller.submit(Command::setTuner(false)) == CommandStatus::Ok);
    rig.run(400);
    const auto stopped = rig.host.current()->node->device().snapshot()->tuner;
    CHECK_FALSE(stopped.active);
    CHECK_FALSE(stopped.voiced);
    CHECK(steadyStep(rig) > 0.001f);
}

TEST_CASE("The tuner follows the node through a preset change and is refused without a guitar") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::setTuner(true)) == CommandStatus::Ok);
    rig.run(100);

    REQUIRE(rig.controller.submit(Command::selectPreset(1)) == CommandStatus::Ok);
    rig.run(400);
    auto state = rig.host.current()->node->device().snapshot();
    CHECK(state->presetIndex == 1);
    CHECK(state->tuner.active);  // the new graph listens too

    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
    rig.run(10);
    state = rig.host.current()->node->device().snapshot();
    CHECK_FALSE(state->tuner.available);
    CHECK_FALSE(state->tuner.active);
    CHECK(rig.controller.submit(Command::setTuner(true)) == CommandStatus::Unsupported);
}

namespace {

constexpr int kEffectCab = 4;

const char* kEncorePreset = R"({
  "schema_version": 1, "id": "encore", "name": "Encore",
  "model": {"path": "models/clean-amp.json"},
  "output_gain_db": -4
})";

bool hasModel(const domain::DeviceState& s, const std::string& path) {
    return std::any_of(s.models.begin(), s.models.end(), [&](const domain::LibraryItem& i) { return i.path == path; });
}

int presetIndexOf(const domain::DeviceState& s, const std::string& id) {
    for (size_t i = 0; i < s.presets.size(); ++i) {
        if (s.presets[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

}  // namespace

TEST_CASE("The device lists the models and impulse responses of the package, subfolders included") {
    PackageBuilder b = standardPackage();
    b.add("models/Blues/JCM (v2).json", jamzero::testing::loadFixtureText("nam_a2_lite.nam"));
    b.addBytes("impulses/Rooms/small room.wav", jamzero::testing::loadFixtureBytes("cab_ir_short.wav"));
    b.add("models/readme.txt", "not a model");
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    const auto s = stateOf(rig);
    REQUIRE(s->models.size() == 3);
    CHECK(s->models[0].path == "models/clean-amp.json");
    CHECK(s->models[2].path == "models/Blues/JCM (v2).json");
    CHECK(s->models[2].name == "JCM (v2)");
    CHECK(s->models[2].folder == "Blues");
    REQUIRE(s->cabinets.size() == 3);
    CHECK(s->cabinets[2].folder == "Rooms");
    CHECK(s->modelPath == "models/clean-amp.json");
    CHECK(s->cabinetPath == "impulses/clean-cab.wav");
}

TEST_CASE("Choosing another model or cabinet changes the sound, marks the preset modified and Overwrite keeps it") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    rig.run(300);
    const uint64_t before = rig.hash();

    REQUIRE(rig.controller.submit(Command::setModel("models/crunch-amp.json")) == CommandStatus::Ok);
    auto s = stateOf(rig);
    CHECK(s->modelPath == "models/crunch-amp.json");
    CHECK(s->presetModified);
    rig.run(300);
    CHECK(rig.hash() != before);
    // The same file again changes nothing
    CHECK(rig.controller.submit(Command::setModel("models/crunch-amp.json")) == CommandStatus::Ok);

    REQUIRE(rig.controller.submit(Command::setCabinet("impulses/crunch-cab.wav")) == CommandStatus::Ok);
    CHECK(stateOf(rig)->cabinetPath == "impulses/crunch-cab.wav");

    // An edit of another effect keeps the chosen files
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectOutput, 0, -8.0f)) == CommandStatus::Ok);
    CHECK(stateOf(rig)->modelPath == "models/crunch-amp.json");

    REQUIRE(rig.controller.submit(Command::savePreset()) == CommandStatus::Ok);
    CHECK_FALSE(stateOf(rig)->presetModified);
    const auto* file = rig.source->find("presets/clean.json");
    REQUIRE(file);
    const std::string saved(file->begin(), file->end());
    CHECK(saved.find("models/crunch-amp.json") != std::string::npos);
    CHECK(saved.find("impulses/crunch-cab.wav") != std::string::npos);

    // After a restart the preset loads with them
    Rig again(b);
    again.source = rig.source;
    REQUIRE_MESSAGE(again.import(), again.error);
    CHECK(stateOf(again)->modelPath == "models/crunch-amp.json");
    CHECK(stateOf(again)->cabinetPath == "impulses/crunch-cab.wav");
}

TEST_CASE("Selecting the preset again drops a model change") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::setModel("models/crunch-amp.json")) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::selectPreset(0)) == CommandStatus::Ok);
    CHECK(stateOf(rig)->modelPath == "models/clean-amp.json");
    CHECK_FALSE(stateOf(rig)->presetModified);
}

TEST_CASE("A model with knobs fills the amp row from its file, a network empties it again") {
    PackageBuilder b;
    jamzero::testing::makeKnobAmpPackage(b);
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(stateOf(rig)->effects[kEffectAmp].params.empty());
    REQUIRE(rig.controller.submit(Command::setModel("models/crunch-amp.json")) == CommandStatus::Ok);
    auto s = stateOf(rig);
    REQUIRE(s->effects[kEffectAmp].params.size() == 20);
    CHECK(s->effects[kEffectAmp].params[1].value == doctest::Approx(0.0f));  // Bass as the model file has it
    // A knob turned on the new model sounds and is saved with it
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectAmp, 0, 7.0f)) == CommandStatus::Ok);
    rig.run(200);
    REQUIRE(rig.controller.submit(Command::setModel("models/clean-amp.json")) == CommandStatus::Ok);
    CHECK(stateOf(rig)->effects[kEffectAmp].params.empty());
}

TEST_CASE("None takes the amp or the cabinet out, unknown and broken files are refused and the sound stays") {
    PackageBuilder b = standardPackage();
    b.add("models/broken.json", "{\"not\": \"a model\"}");
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    CHECK(rig.controller.submit(Command::setModel("models/nope.json")) == CommandStatus::InvalidArgument);
    CHECK(rig.controller.submit(Command::setModel("presets/clean.json")) == CommandStatus::InvalidArgument);
    rig.run(200);
    REQUIRE(rig.controller.submit(Command::setModel("models/broken.json")) == CommandStatus::Failed);
    CHECK_FALSE(rig.controller.lastError().empty());
    auto s = stateOf(rig);
    CHECK(s->modelPath == "models/clean-amp.json");
    CHECK_FALSE(s->presetModified);
    rig.run(200);
    CHECK(steadyStep(rig) > 0.0f);

    REQUIRE(rig.controller.submit(Command::setCabinet("")) == CommandStatus::Ok);
    s = stateOf(rig);
    CHECK(s->cabinetPath.empty());
    CHECK_FALSE(s->effects[kEffectCab].toggleable);
    REQUIRE(rig.controller.submit(Command::setModel("")) == CommandStatus::Ok);
    s = stateOf(rig);
    CHECK(s->modelPath.empty());
    CHECK_FALSE(s->effects[kEffectAmp].toggleable);
    rig.run(200);
    CHECK(steadyStep(rig) > 0.0f);  // the dry guitar still comes through
    REQUIRE(rig.controller.submit(Command::savePreset()) == CommandStatus::Ok);
    const auto* file = rig.source->find("presets/clean.json");
    const std::string saved(file->begin(), file->end());
    CHECK(saved.find("models/") == std::string::npos);
    CHECK(saved.find("impulses/") == std::string::npos);
    Rig again(b);
    again.source = rig.source;
    REQUIRE_MESSAGE(again.import(), again.error);
    CHECK(stateOf(again)->modelPath.empty());
}

TEST_CASE("Files dropped into the package folders appear after a rescan, presets in subfolders included") {
    PackageBuilder b = standardPackage();
    b.add("presets/Live/encore.json", kEncorePreset);
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    auto s = stateOf(rig);
    REQUIRE(s->presets.size() == 3);  // two listed in config.json, one found in presets/Live
    CHECK(s->presets[2].id == "encore");
    CHECK(s->presets[2].folder == "Live");
    CHECK(s->presets[0].folder.empty());

    // Dropped while running: a model, a preset in a new folder, a file that is not a preset and one whose id is taken
    rig.source->add("models/Dropped/new amp.json", jamzero::testing::loadFixtureText("nam_a2_lite.nam"));
    rig.source->add("presets/Blues/Slow/slow.json", replaceOnce(kEncorePreset, "\"encore\", \"name\": \"Encore\"", "\"slow\", \"name\": \"Slow blues\""));
    rig.source->add("presets/Blues/garbage.json", "{");
    rig.source->add("presets/Blues/again.json", kEncorePreset);
    REQUIRE(rig.controller.submit(Command::rescanLibrary()) == CommandStatus::Ok);
    s = stateOf(rig);
    CHECK(hasModel(*s, "models/Dropped/new amp.json"));
    REQUIRE(s->presets.size() == 5);
    CHECK(presetIndexOf(*s, "encore-2") >= 0);  // the copy is kept, with an id of its own
    const int slow = presetIndexOf(*s, "slow");
    REQUIRE(slow >= 0);
    CHECK(s->presets[static_cast<size_t>(slow)].folder == "Blues/Slow");
    CHECK(s->presetIndex == 0);

    // A found preset plays, and a found model can be chosen
    REQUIRE(rig.controller.submit(Command::selectPreset(slow)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::setModel("models/Dropped/new amp.json")) == CommandStatus::Ok);
    rig.run(100);

    // A removed file leaves the list at the next rescan, except the active preset
    rig.source->remove("presets/Live/encore.json");
    rig.source->remove("presets/Blues/Slow/slow.json");
    REQUIRE(rig.controller.submit(Command::rescanLibrary()) == CommandStatus::Ok);
    s = stateOf(rig);
    CHECK(presetIndexOf(*s, "encore") < 0);
    REQUIRE(presetIndexOf(*s, "encore-2") >= 0);
    CHECK(s->presets[static_cast<size_t>(presetIndexOf(*s, "encore-2"))].folder == "Blues");
    CHECK(presetIndexOf(*s, "slow") == s->presetIndex);
    CHECK(s->presets[static_cast<size_t>(s->presetIndex)].id == "slow");
}

TEST_CASE("Clone saves the copy into the folder of the preset it was made from") {
    PackageBuilder b = standardPackage();
    b.add("presets/Live/encore.json", kEncorePreset);
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::selectPreset(2)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::clonePreset("Encore Loud")) == CommandStatus::Ok);
    const auto s = stateOf(rig);
    REQUIRE(s->presets.size() == 4);
    CHECK(s->presets[3].folder == "Live");
    CHECK(rig.source->find("presets/Live/encore-loud.json") != nullptr);
    // A restart finds it in config.json, still in its folder
    Rig again(b);
    again.source = rig.source;
    REQUIRE_MESSAGE(again.import(), again.error);
    const auto reloaded = stateOf(again);
    REQUIRE(presetIndexOf(*reloaded, "encore-loud") >= 0);
    CHECK(reloaded->presets[static_cast<size_t>(presetIndexOf(*reloaded, "encore-loud"))].folder == "Live");
}

TEST_CASE("A stage moves within its zone and across the amp, and the sound follows") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::setEffectType(kEffectAddPre, "delay_single")) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::setEffectType(kEffectAddPre + 1, "pitch")) == CommandStatus::Ok);
    auto s = stateOf(rig);
    CHECK(s->effects[kEffectAddPre].zone == domain::EffectZone::BeforeAmp);
    CHECK(s->effects[kEffectAddPre].position == 0);
    CHECK(s->effects[kEffectAddPre + 1].position == 1);
    CHECK(s->effectTypes.front().category == (dsp::stageTypeBuilt(dsp::StageType::FuzzMaker) ? "drive" : "delay"));  // grouped by category
    CHECK(s->effectTypes.back().category == "eq");

    REQUIRE(rig.controller.submit(Command::moveEffect(kEffectAddPre, 1)) == CommandStatus::Ok);
    s = stateOf(rig);
    CHECK(s->effects[kEffectAddPre].type == "pitch");
    CHECK(s->effects[kEffectAddPre + 1].type == "delay_single");
    CHECK(s->presetModified);
    // The delay goes past the amp: first after the EQ
    REQUIRE(rig.controller.submit(Command::moveEffect(kEffectAddPre + 1, 1)) == CommandStatus::Ok);
    s = stateOf(rig);
    int delay = -1;
    for (size_t i = 0; i < s->effects.size(); ++i) {
        if (s->effects[i].type == "delay_single") delay = static_cast<int>(i);
    }
    REQUIRE(delay >= 0);
    CHECK(s->effects[static_cast<size_t>(delay)].zone == domain::EffectZone::AfterAmp);
    CHECK(s->effects[static_cast<size_t>(delay)].position == 0);
    CHECK(s->effects[static_cast<size_t>(delay) - 1].id == "eq");
    rig.run(200);
    CHECK(steadyStep(rig) > 0.0f);
    // The last stage of the chain cannot go further; fixed rows do not move
    CHECK(rig.controller.submit(Command::moveEffect(delay, 1)) == CommandStatus::Unsupported);
    CHECK(rig.controller.submit(Command::moveEffect(kEffectAmp, -1)) == CommandStatus::Unsupported);
    CHECK(rig.controller.submit(Command::moveEffect(99, 1)) == CommandStatus::InvalidArgument);
    // The order is saved
    REQUIRE(rig.controller.submit(Command::savePreset()) == CommandStatus::Ok);
    const auto* file = rig.source->find("presets/clean.json");
    const std::string saved(file->begin(), file->end());
    CHECK(saved.find("\"post\": [\n      {\n        \"type\": \"delay_single\"") != std::string::npos);
}

TEST_CASE("The platform hears of every active mode, to set the shield's input impedance") {
    CHECK(node::instrumentInput(DeviceMode::Guitar));
    CHECK_FALSE(node::instrumentInput(DeviceMode::Audio));
    CHECK_FALSE(node::instrumentInput(DeviceMode::Monitor));

    std::vector<DeviceMode> active;
    node::ControllerSettings settings;
    settings.onModeActive = [&](DeviceMode m) { active.push_back(m); };
    Rig rig(standardPackage(), settings);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(active.size() == 1);
    CHECK(active.back() == DeviceMode::Guitar);  // the package's mode

    CHECK(rig.controller.submit(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
    REQUIRE(active.size() == 2);
    CHECK(active.back() == DeviceMode::Audio);
    CHECK(rig.controller.submit(Command::changeMode(DeviceMode::Guitar)) == CommandStatus::Ok);
    CHECK(active.back() == DeviceMode::Guitar);

    // A refused change leaves the hardware as it is
    const size_t before = active.size();
    CHECK(rig.controller.submit(Command::changeMode(static_cast<DeviceMode>(42))) != CommandStatus::Ok);
    CHECK(active.size() == before);
}

TEST_CASE("Recording takes what is heard into numbered WAV files of the recordings folder") {
    PackageBuilder b = packageWithTracks();
    b.add("recordings/rec-007.wav", std::string(44, '\0'));  // numbering continues after the highest
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    auto state = playerState(rig);
    CHECK(state->recorder.available);
    CHECK_FALSE(state->recorder.recording);
    rig.run(50);
    const size_t start = rig.output.frames();
    REQUIRE(rig.controller.submit(Command::record(true)) == CommandStatus::Ok);
    CHECK(rig.controller.submit(Command::record(true)) == CommandStatus::Ok);  // already recording
    rig.run(1);
    state = playerState(rig);
    CHECK(state->recorder.recording);
    CHECK(state->recorder.path == "recordings/rec-008.wav");
    // A mode change keeps the recording going: every graph writes to the same recorder
    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
    rig.run(749);
    const size_t end = rig.output.frames();
    REQUIRE(rig.controller.submit(Command::record(false)) == CommandStatus::Ok);
    state = playerState(rig);
    CHECK_FALSE(state->recorder.recording);
    CHECK(state->recorder.elapsedMs == 1000);
    CHECK(state->recorder.droppedMs == 0);
    CHECK(state->recorder.error.empty());

    // It is listed as a recording, and holds exactly what went to the output
    int index = -1;
    for (size_t i = 0; i < state->tracks.size(); ++i) {
        if (state->tracks[i].id == "recordings/rec-008.wav") index = static_cast<int>(i);
    }
    REQUIRE(index >= 0);
    CHECK(state->tracks[static_cast<size_t>(index)].recording);
    CHECK(state->tracks[static_cast<size_t>(index)].folder == "recordings");
    CHECK_FALSE(state->tracks.back().recording);  // tracks/... are not recordings
    CHECK(state->tracks.back().folder == "tracks");
    const std::vector<uint8_t>* file = rig.source->find("recordings/rec-008.wav");
    REQUIRE(file);
    REQUIRE(file->size() == player::Recorder::kHeaderBytes + (end - start) * 6);
    float peak = 0.0f;
    bool same = true;
    for (size_t f = 0; f < end - start && same; ++f) {
        const uint8_t* p = file->data() + player::Recorder::kHeaderBytes + f * 6;
        const int32_t v = static_cast<int32_t>(static_cast<uint32_t>(p[0]) << 8 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 24) >> 8;
        const float heard = rig.output.channel(0)[start + f];
        peak = std::max(peak, std::fabs(heard));
        same = std::fabs(static_cast<float>(v) / 8388607.0f - heard) < 2e-7f;
        if (!same) FAIL("frame " << f << ": " << v << " vs " << heard);
    }
    CHECK(peak > 0.05f);

    REQUIRE(rig.controller.submit(Command::record(true)) == CommandStatus::Ok);
    CHECK(playerState(rig)->recorder.path == "recordings/rec-009.wav");
    rig.run(10);
    REQUIRE(rig.controller.submit(Command::record(false)) == CommandStatus::Ok);
}

TEST_CASE("A recorder thread of its own writes the card; a failing card stops the recording, not the track") {
    node::ControllerSettings settings;
    settings.recorderThread = true;
    Rig rig(packageWithTracks(), settings);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::setTrackLoop(true)) == CommandStatus::Ok);  // the test file is short
    REQUIRE(rig.controller.submit(Command::playTrack(0)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::record(true)) == CommandStatus::Ok);
    rig.run(300);  // service() alone: nothing is written yet
    const std::vector<uint8_t>* file = rig.source->find("recordings/rec-001.wav");
    REQUIRE(file);
    CHECK(file->size() <= player::Recorder::kHeaderBytes);
    rig.controller.serviceRecorder();  // one whole chunk of the 300 blocks; the rest waits for the next chunk or the stop
    file = rig.source->find("recordings/rec-001.wav");
    REQUIRE(file);
    CHECK(file->size() == player::Recorder::kHeaderBytes + player::RecorderConfig{}.writeFrames * 6);

    rig.source->failWrites(true);  // the card stops answering
    rig.run(300);  // a whole chunk is due
    rig.controller.serviceRecorder();
    rig.run(1);
    const auto state = playerState(rig);
    CHECK_FALSE(state->recorder.recording);
    CHECK(state->recorder.error.find("write error") != std::string::npos);
    CHECK(state->player.state == domain::PlaybackState::Playing);
    rig.source->failWrites(false);
}

TEST_CASE("The card is not scanned while it records or plays") {
    Rig rig(packageWithTracks());
    REQUIRE_MESSAGE(rig.import(), rig.error);
    const size_t before = playerState(rig)->tracks.size();
    REQUIRE(rig.controller.submit(Command::record(true)) == CommandStatus::Ok);
    rig.source->add("tracks/new.wav", std::string(44, '\0'));
    CHECK(rig.controller.submit(Command::rescanLibrary()) == CommandStatus::Ok);
    rig.run(1);
    CHECK(playerState(rig)->tracks.size() == before);  // left alone while recording
    REQUIRE(rig.controller.submit(Command::record(false)) == CommandStatus::Ok);
    CHECK(playerState(rig)->tracks.size() == before + 2);  // the stop reads it again: the recording and the new file

    REQUIRE(rig.controller.submit(Command::playTrack(0)) == CommandStatus::Ok);
    rig.source->add("tracks/other.wav", std::string(44, '\0'));
    CHECK(rig.controller.submit(Command::rescanLibrary()) == CommandStatus::Ok);
    CHECK(playerState(rig)->tracks.size() == before + 2);  // nor while playing
    REQUIRE(rig.controller.submit(Command::stopTrack()) == CommandStatus::Ok);
    CHECK(rig.controller.submit(Command::rescanLibrary()) == CommandStatus::Ok);
    CHECK(playerState(rig)->tracks.size() == before + 3);
}

TEST_CASE("Recordings are renamed and deleted; other files and bad names are refused") {
    PackageBuilder b = packageWithTracks();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    REQUIRE(rig.controller.submit(Command::record(true)) == CommandStatus::Ok);
    rig.run(100);
    REQUIRE(rig.controller.submit(Command::record(false)) == CommandStatus::Ok);
    auto find = [&](const std::string& id) {
        const auto state = playerState(rig);
        for (size_t i = 0; i < state->tracks.size(); ++i) {
            if (state->tracks[i].id == id) return static_cast<int32_t>(i);
        }
        return -1;
    };
    const int32_t take = find("recordings/rec-001.wav");
    REQUIRE(take >= 0);
    for (const std::string& bad : {std::string(), std::string("a/b"), std::string(".hidden"), std::string(" padded"), std::string("semi;colon"),
                                  std::string(65, 'a')}) {
        CHECK_MESSAGE(rig.controller.submit(Command::renameTrack(take, bad)) == CommandStatus::InvalidArgument, bad);
    }
    CHECK(rig.controller.submit(Command::renameTrack(find("tracks/mono_48k.mp3"), "x")) == CommandStatus::InvalidArgument);
    CHECK(rig.controller.submit(Command::deleteTrack(find("tracks/mono_48k.mp3"))) == CommandStatus::InvalidArgument);
    CHECK(rig.controller.submit(Command::renameTrack(99, "x")) == CommandStatus::InvalidArgument);

    REQUIRE(rig.controller.submit(Command::renameTrack(take, "Riff idea (take 2)")) == CommandStatus::Ok);
    CHECK(find("recordings/rec-001.wav") < 0);
    const int32_t renamed = find("recordings/Riff idea (take 2).wav");
    REQUIRE(renamed >= 0);
    CHECK(playerState(rig)->tracks[static_cast<size_t>(renamed)].name == "Riff idea (take 2)");
    CHECK(rig.source->find("recordings/Riff idea (take 2).wav") != nullptr);

    // A name in use is refused; the playing file stops before it is deleted
    rig.source->add("recordings/taken.wav", std::string(44, '\0'));
    REQUIRE(rig.controller.submit(Command::rescanLibrary()) == CommandStatus::Ok);
    CHECK(rig.controller.submit(Command::renameTrack(find("recordings/Riff idea (take 2).wav"), "taken")) == CommandStatus::Failed);
    const int32_t playing = find("recordings/Riff idea (take 2).wav");
    REQUIRE(rig.controller.submit(Command::playTrack(playing)) == CommandStatus::Ok);
    rig.run(20);
    REQUIRE(rig.controller.submit(Command::deleteTrack(playing)) == CommandStatus::Ok);
    CHECK(find("recordings/Riff idea (take 2).wav") < 0);
    CHECK(rig.source->find("recordings/Riff idea (take 2).wav") == nullptr);
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Stopped);
}

TEST_CASE("A looping track keeps playing and the room hears the track inside our stream") {
    PackageBuilder b = packageWithTracks();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    const int32_t mono = [&] {
        const auto state = playerState(rig);
        for (size_t i = 0; i < state->tracks.size(); ++i) {
            if (state->tracks[i].id == "tracks/mono_48k.mp3") return static_cast<int32_t>(i);
        }
        return -1;
    }();
    REQUIRE(mono >= 0);
    REQUIRE(rig.controller.submit(Command::setTrackLoop(true)) == CommandStatus::Ok);
    CHECK(playerState(rig)->player.loop);
    REQUIRE(rig.controller.submit(Command::playTrack(mono)) == CommandStatus::Ok);
    const uint32_t duration = [&] {
        rig.run(100);
        return playerState(rig)->player.durationMs;
    }();
    REQUIRE(duration > 0);
    rig.run(static_cast<int>(duration * 2 / 1.333));  // twice through
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Playing);
    CHECK(playerState(rig)->player.positionMs < duration);
    REQUIRE(rig.controller.submit(Command::setTrackLoop(false)) == CommandStatus::Ok);
    CHECK(runUntilPlayback(rig, domain::PlaybackState::Finished, static_cast<int>(duration / 1.333) + 2000));
}

TEST_CASE("The stage guard refuses a stage the audio thread has no time left for") {
    PackageBuilder b = standardPackage();
    auto load = std::make_shared<std::atomic<float>>(0.5f);
    node::ControllerSettings settings;
    settings.audioLoad = [load] { return load->load(); };
    settings.stageLoad = [](dsp::StageType t) {
        return t == dsp::StageType::Reverb ? 0.2f : t == dsp::StageType::DelaySingle ? 0.05f : -1.0f;  // others unknown
    };
    Rig rig(b, settings);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    const int addPost = 6;  // the add row after the EQ
    REQUIRE(stateOf(rig)->effects[addPost].slot);

    // 50% + 20% fits under the 80% limit
    REQUIRE(rig.controller.submit(Command::setEffectType(addPost, "reverb")) == CommandStatus::Ok);
    // Right after, the measured load has not taken the first one in: the guard counts it, 50 + 20 + 20 > 80
    CHECK(rig.controller.submit(Command::setEffectType(addPost + 1, "reverb")) == CommandStatus::Overloaded);
    CHECK(stateOf(rig)->effects[addPost + 1].type.empty());
    CHECK(rig.controller.lastError().find("processing power") != std::string::npos);
    CHECK(rig.controller.submit(Command::setEffectType(addPost + 1, "delay_single")) == CommandStatus::Ok);  // 75%
    // A type whose cost is not known is not refused
    CHECK(rig.controller.submit(Command::setEffectType(kEffectAddPre, "pitch")) == CommandStatus::Ok);
    const int reverb = addPost + 1, delay = addPost + 2;  // the pitch stage moved the post rows down by one
    REQUIRE(stateOf(rig)->effects[reverb].type == "reverb");
    REQUIRE(stateOf(rig)->effects[delay].type == "delay_single");

    // Later the measured load has them all; replacing the reverb by a delay frees its cost: 78 - 20 + 5
    rig.clock.now = 3'000'000'000ull;
    load->store(0.78f);
    CHECK(rig.controller.submit(Command::setEffectType(reverb, "delay_single")) == CommandStatus::Ok);

    // A bypassed stage costs nothing; switching it on again is guarded like adding it
    rig.clock.now = 6'000'000'000ull;
    REQUIRE(rig.controller.submit(Command::setEffectEnabled(delay, false)) == CommandStatus::Ok);
    load->store(0.77f);
    CHECK(rig.controller.submit(Command::setEffectEnabled(delay, true)) == CommandStatus::Overloaded);
    CHECK_FALSE(stateOf(rig)->effects[delay].enabled);
    load->store(0.70f);
    CHECK(rig.controller.submit(Command::setEffectEnabled(delay, true)) == CommandStatus::Ok);

    // A load that is not known (the audio has not run yet) refuses nothing
    rig.clock.now = 9'000'000'000ull;
    load->store(-1.0f);
    CHECK(rig.controller.submit(Command::setEffectType(reverb, "reverb")) == CommandStatus::Ok);
}

TEST_CASE("a preset has one tempo: set on one stage it reaches the others, and a new stage takes it") {
    PackageBuilder b = standardPackage();
    Rig rig(b);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    const auto tempoOf = [&](const std::string& type) {
        for (const auto& e : stateOf(rig)->effects) {
            if (e.type != type) continue;
            for (const auto& p : e.params) {
                if (p.key == "tempo") return p.value;
            }
        }
        return -1.0f;
    };
    REQUIRE(rig.controller.submit(Command::setEffectType(kEffectAddPre, "pitch_sequencer")) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectAddPre, 0, 97.0f)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::setEffectType(kEffectAddPre + 1, "delay_dual")) == CommandStatus::Ok);
    CHECK(tempoOf("delay_dual") == 97.0f);
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectAddPre + 1, 2, 140.0f)) == CommandStatus::Ok);
    CHECK(tempoOf("delay_dual") == 140.0f);
    CHECK(tempoOf("pitch_sequencer") == 140.0f);
    // Another parameter stays where it is
    const float steps = stateOf(rig)->effects[kEffectAddPre].params[2].value;
    REQUIRE(rig.controller.submit(Command::setEffectParam(kEffectAddPre + 1, 1, 4.0f)) == CommandStatus::Ok);
    CHECK(stateOf(rig)->effects[kEffectAddPre].params[2].value == steps);
    CHECK(stateOf(rig)->effects[kEffectAddPre].params[1].value == 3.0f);
}

TEST_CASE("a preset found in the folder has the knobs of its amp after a boot and after a mode change, as when it is chosen") {
    PackageBuilder b;
    jamzero::testing::makeKnobAmpPackage(b);
    b.add("presets/Amps/found.json", R"({"schema_version": 1, "id": "found", "name": "Found", "model": {"path": "models/crunch-amp.json"}})");
    auto store = std::make_shared<node::MemorySettingsStore>();
    node::ControllerSettings settings;
    settings.store = store;
    {
        Rig rig(b, settings);
        REQUIRE_MESSAGE(rig.import(), rig.error);
        REQUIRE(rig.controller.submit(Command::selectPreset(presetIndexOf(*stateOf(rig), "found"))) == CommandStatus::Ok);
        REQUIRE(stateOf(rig)->effects[kEffectAmp].params.size() == 20);
    }
    Rig rig(b, settings);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    const auto s = stateOf(rig);
    CHECK(s->presetIndex == presetIndexOf(*s, "found"));
    CHECK(s->effects[kEffectAmp].params.size() == 20);
    CHECK_FALSE(s->presetModified);
    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::changeMode(DeviceMode::Guitar)) == CommandStatus::Ok);
    CHECK(stateOf(rig)->effects[kEffectAmp].params.size() == 20);
}

TEST_CASE("Choosing a preset plays its song, which its sequencers follow, and leaving it stops the song") {
    PackageBuilder b = packageWithTracks();
    const std::string clean = text(b, "presets/clean.json");
    const auto withSequence = [&](const std::string& id, const std::string& file) {
        const std::string named = replaceOnce(clean, "\"id\": \"clean\"", "\"id\": \"" + id + "\"");
        b.add("sequences/" + id + ".seq", "file tracks/" + file + "\nbar 1 at 0\nplay up*64\n");
        b.add("presets/song/" + id + ".json",
              replaceOnce(named, "\"schema_version\": 1,",
                          "\"schema_version\": 1, \"sequence\": {\"path\": \"sequences/" + id +
                              ".seq\"}, \"stages\": {\"pre\": [{\"type\": \"pitch_sequencer\", \"params\": {\"mix\": 100, \"steps\": 1, \"step_1\": 0}}]},"));
    };
    withSequence("with", "stereo_44k.mp3");
    withSequence("gone", "none.mp3");
    node::ControllerSettings settings;
    settings.watchSequence = true;
    std::vector<std::string> reports;
    settings.onSequence = [&](const std::string&, const std::string& error) { reports.push_back(error); };
    Rig rig(b, settings);
    REQUIRE_MESSAGE(rig.import(), rig.error);
    const auto row = [&](const std::string& id) {
        const auto state = stateOf(rig);
        for (size_t i = 0; i < state->presets.size(); ++i) {
            if (state->presets[i].id == id) return static_cast<int32_t>(i);
        }
        return -1;
    };
    REQUIRE(row("with") >= 0);
    rig.run(50);
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Stopped);  // nothing starts by itself at boot
    CHECK(rig.controller.submit(Command::setStreamMute(node::kTrackInputId, true)) == CommandStatus::Ok);

    REQUIRE_MESSAGE(rig.controller.submit(Command::selectPreset(row("with"))) == CommandStatus::Ok, rig.controller.lastError());
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Playing);
    CHECK(playerState(rig)->player.trackIndex == 1);
    // The 220 Hz guitar comes out an octave up while the song plays, and as it is once the song stopped (the effect's own step)
    const auto octave = [&] {
        rig.run(150);
        const size_t end = rig.output.frames();
        const std::vector<float> x(rig.output.channel(0).begin() + static_cast<std::ptrdiff_t>(end - 4800), rig.output.channel(0).begin() + static_cast<std::ptrdiff_t>(end));
        const auto level = [&](double hz) {
            double re = 0, im = 0;
            for (size_t i = 0; i < x.size(); ++i) {
                re += x[i] * std::cos(2 * 3.14159265358979 * hz * static_cast<double>(i) / kRate);
                im += x[i] * std::sin(2 * 3.14159265358979 * hz * static_cast<double>(i) / kRate);
            }
            return std::hypot(re, im);
        };
        return level(440.0) / (level(220.0) + 1e-9);
    };
    const double during = octave();
    REQUIRE(rig.controller.submit(Command::stopTrack()) == CommandStatus::Ok);
    const double after = octave();
    CHECK(during > 10.0 * after);

    // Its file edited while it plays: a broken one is reported once and changes nothing, a good one is heard
    REQUIRE(rig.controller.submit(Command::selectPreset(row("with"))) == CommandStatus::Ok);
    const auto edit = [&](const std::string& t) {
        REQUIRE(rig.source->write("sequences/with.seq", std::vector<uint8_t>(t.begin(), t.end()), nullptr));
        rig.clock.now += 2'000'000'000ull;
        rig.run(2);
        rig.clock.now += 2'000'000'000ull;
    };
    edit("file tracks/stereo_44k.mp3\nbar 1 at 0\nplay sideways\n");
    CHECK(octave() > 10.0 * after);
    REQUIRE(reports.size() == 1);
    CHECK(reports[0].find("line 3") != std::string::npos);
    REQUIRE(rig.controller.submit(Command::selectPreset(0)) == CommandStatus::Ok);
    edit("file tracks/stereo_44k.mp3\nbar 1 at 0\nplay up*64\n");
    REQUIRE(rig.controller.submit(Command::selectPreset(row("with"))) == CommandStatus::Ok);
    rig.run(20);
    edit("file tracks/stereo_44k.mp3\nbar 1 at 0\nplay dry*64\n");
    CHECK(reports.size() == 2);
    CHECK(reports.back().empty());
    CHECK(during > 10.0 * octave());
    edit("file tracks/stereo_44k.mp3\nbar 1 at 0\nplay up*64\n");

    // Chosen again it starts from its beginning; another file leaves the sequencers alone; a preset without a song stops it
    REQUIRE(rig.controller.submit(Command::selectPreset(row("with"))) == CommandStatus::Ok);
    rig.run(20);
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Playing);
    REQUIRE(rig.controller.submit(Command::playTrack(0)) == CommandStatus::Ok);
    CHECK(during > 10.0 * octave());
    REQUIRE(rig.controller.submit(Command::selectPreset(row("with"))) == CommandStatus::Ok);
    REQUIRE(rig.controller.submit(Command::selectPreset(0)) == CommandStatus::Ok);
    CHECK(playerState(rig)->player.state == domain::PlaybackState::Stopped);

    // A missing file: the preset is there, the player says why it is silent
    REQUIRE(rig.controller.submit(Command::selectPreset(row("gone"))) == CommandStatus::Ok);
    CHECK_FALSE(playerState(rig)->player.error.empty());
}
