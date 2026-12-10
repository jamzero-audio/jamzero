#include <doctest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "jamzero/desktop/desktop_node.hpp"

using namespace jamzero;
using namespace jamzero::desktop;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr uint16_t kGuitarPort = 19411;
constexpr uint16_t kBassPort = 19412;

// Copies a fixture package and points its only peer at a loopback port (the fixture's listener peer is dropped)
fs::path makePackage(const fs::path& root, const char* fixture, const char* peerName, uint16_t peerPort) {
    const fs::path dst = root / fixture;
    fs::create_directories(dst);
    fs::copy(fs::path("tests/fixtures/packages") / fixture, dst, fs::copy_options::recursive);
    const fs::path file = dst / "config.json";
    std::ifstream in(file);
    nlohmann::json json = nlohmann::json::parse(in);
    in.close();
    nlohmann::json peers = nlohmann::json::array();
    for (auto peer : json["rooms"][0]["peers"]) {
        if (peer["name"] != peerName) continue;
        peer["address"] = "127.0.0.1:" + std::to_string(peerPort);
        peers.push_back(peer);
    }
    json["rooms"][0]["peers"] = peers;
    std::ofstream(file) << json.dump(2);
    return dst;
}

// Plays the part of the device thread: one callback every block period on the wall clock, a sine as the capture
struct FakeDevice {
    DesktopNode& node;
    double amplitude;
    std::atomic<bool> stop{false};
    std::thread thread;
    std::vector<float> out = std::vector<float>(128);

    FakeDevice(DesktopNode& n, double a) : node(n), amplitude(a) {
        thread = std::thread([this] {
            std::vector<float> in(64);
            uint64_t frame = 0;
            const auto start = Clock::now();
            const double period = 64.0 / node.sampleRate();
            for (uint64_t block = 0; !stop.load(); ++block) {
                const auto due = start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(static_cast<double>(block) * period));
                std::this_thread::sleep_until(due - std::chrono::microseconds(300));
                while (Clock::now() < due) {
                }
                for (uint32_t i = 0; i < 64; ++i) in[i] = static_cast<float>(amplitude * std::sin(6.283185307 * 220.0 * static_cast<double>(frame + i) / node.sampleRate()));
                frame += 64;
                node.process(in.data(), 1, 0, out.data(), 64);
            }
        });
    }
    ~FakeDevice() {
        stop = true;
        thread.join();
    }
};

}  // namespace

TEST_CASE("two desktop nodes hear each other over real UDP sockets and a real clock") {
    const fs::path root = fs::temp_directory_path() / ("jamzero-desktop-test-" + std::to_string(::getpid()));
    fs::remove_all(root);
    struct Cleanup {
        fs::path path;
        ~Cleanup() {
            std::error_code ignored;
            fs::remove_all(path, ignored);
        }
    } cleanup{root};

    DesktopNodeConfig guitarConfig;
    guitarConfig.packageDir = makePackage(root, "guitarist", "bass", kBassPort).string();
    guitarConfig.port = kGuitarPort;
    guitarConfig.nodeId = 1;
    guitarConfig.settingsFile = (root / "guitar.settings").string();
    DesktopNodeConfig bassConfig;
    bassConfig.packageDir = makePackage(root, "bassist", "guitar", kGuitarPort).string();
    bassConfig.port = kBassPort;
    bassConfig.nodeId = 2;

    DesktopNode guitar(guitarConfig);
    DesktopNode bass(bassConfig);
    std::string error;
    REQUIRE_MESSAGE(guitar.start(&error), error);
    REQUIRE_MESSAGE(bass.start(&error), error);
    CHECK(guitar.sampleRate() == 48000);
    CHECK(guitar.blockFrames() == 64);
    CHECK(guitar.port() == kGuitarPort);

    {
        FakeDevice guitarDevice(guitar, 0.3);
        FakeDevice bassDevice(bass, 0.0);  // the bass node only listens
        std::this_thread::sleep_for(std::chrono::milliseconds(4000));
    }

    // The guitar is heard on the bass node's output through the network, and the guitar node plays its own chain
    const network::NetworkStats bassNet = bass.host().current()->node->session().stats();
    const network::NetworkStats guitarNet = guitar.host().current()->node->session().stats();
    CHECK(bassNet.packetsReceived > 100);
    CHECK(guitarNet.packetsReceived > 100);
    CHECK(bass.takeOutputPeak() > 0.01f);
    CHECK(guitar.takeOutputPeak() > 0.001f);
    CHECK(guitar.audioStats().callbacks > 2000);
    CHECK(bass.audioStats().starvedFrames == 0);
    // The bass node's audio thread wakes its network thread, which makes the next received block in time (without the wake, a
    // Linux server's socket timeout let about one block in 75 come late)
    MESSAGE("bass: received blocks not ready " << bassNet.rxQueueUnderruns << ", trimmed " << bassNet.rxQueueTrimmed);
    CHECK(bassNet.rxQueueUnderruns * 200 < guitar.audioStats().callbacks);

    // Commands reach the running node like they do from the touchscreen
    CHECK(guitar.controller().submit(domain::Command::setVolume(-9.0f)) == domain::CommandStatus::Ok);
    CHECK(guitar.host().current()->node->device().snapshot()->volumeDb == doctest::Approx(-9.0f));
    CHECK(guitar.controller().submit(domain::Command::selectPreset(1)) == domain::CommandStatus::Ok);

    bass.stop();
    guitar.stop();
    // The choice of preset is remembered for the next start
    std::ifstream settings(root / "guitar.settings");
    const std::string text((std::istreambuf_iterator<char>(settings)), std::istreambuf_iterator<char>());
    CHECK(text.find("crunch") != std::string::npos);
}
