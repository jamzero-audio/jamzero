#include <doctest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include "aoo.h"
#include "aoo_server.hpp"
#include "jamzero/desktop/desktop_node.hpp"
#include "jamzero/domain/room_code.hpp"
#include "jamzero/network/room_server.hpp"

using namespace jamzero;
using namespace jamzero::desktop;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr uint16_t kServerPort = 19437;
constexpr uint16_t kAlicePort = 19431;
constexpr uint16_t kBobPort = 19432;

// AoO's own server in process, relay off (as jamzero-relay runs it): TCP for rooms, UDP for address queries and pings
struct Server {
    AooServer::Ptr server = AooServer::create();
    std::thread tcp, udp;

    Server() {
        AooServerSettings settings;
        settings.portNumber = kServerPort;
        settings.socketType = kAooSocketIPv4;
        REQUIRE(server->setup(settings) == kAooOk);
        server->setUseInternalRelay(kAooFalse);
        tcp = std::thread([this] { server->run(kAooInfinite); });
        udp = std::thread([this] { server->receive(kAooInfinite); });
    }
    ~Server() {
        server->stop();
        tcp.join();
        udp.join();
    }
};

// A package that plays alone (no package room): rooms are made and joined with codes
fs::path makePackage(const fs::path& root, const char* name) {
    const fs::path dst = root / name;
    fs::create_directories(dst);
    fs::copy(fs::path("tests/fixtures/packages/guitarist"), dst, fs::copy_options::recursive);
    const fs::path file = dst / "config.json";
    std::ifstream in(file);
    nlohmann::json json = nlohmann::json::parse(in);
    in.close();
    json.erase("rooms");
    if (json.contains("aoo")) json["aoo"].erase("room");
    std::ofstream(file) << json.dump(2);
    return dst;
}

// The device thread: one callback per block on the wall clock, a sine as the capture
struct FakeDevice {
    DesktopNode& node;
    double amplitude;
    std::atomic<bool> stop{false};
    std::thread thread;

    FakeDevice(DesktopNode& n, double a) : node(n), amplitude(a) {
        thread = std::thread([this] {
            std::vector<float> in(64), out(128);
            uint64_t frame = 0;
            const auto start = Clock::now();
            const double period = 64.0 / node.sampleRate();
            for (uint64_t block = 0; !stop.load(); ++block) {
                std::this_thread::sleep_until(start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(static_cast<double>(block) * period)));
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

const domain::StreamState* member(DesktopNode& node, const std::string& name) {
    const auto state = node.host().current()->node->device().snapshot();
    for (const auto& s : state->streams) {
        if (s.remote && s.present && s.name == name) return &s;
    }
    return nullptr;
}

}  // namespace

TEST_CASE("parseRoomServer reads host and port") {
    std::string host;
    uint16_t port = 0;
    CHECK(network::parseRoomServer("relay.jamzero.audio", host, port));
    CHECK(host == "relay.jamzero.audio");
    CHECK(port == 7078);
    CHECK(network::parseRoomServer("10.0.0.2:9100", host, port));
    CHECK(host == "10.0.0.2");
    CHECK(port == 9100);
    CHECK_FALSE(network::parseRoomServer("", host, port));
    CHECK_FALSE(network::parseRoomServer("host:", host, port));
    CHECK_FALSE(network::parseRoomServer("host:70000", host, port));
    CHECK_FALSE(network::parseRoomServer("ho st", host, port));
}

TEST_CASE("Two nodes that cannot hear each other's announces meet through the room server and hear each other") {
    REQUIRE(network::RoomServerClient::available());
    const fs::path root = fs::temp_directory_path() / ("jamzero-room-server-test-" + std::to_string(::getpid()));
    fs::remove_all(root);
    struct Cleanup {
        fs::path path;
        ~Cleanup() {
            std::error_code ignored;
            fs::remove_all(path, ignored);
        }
    } cleanup{root};

    Server server;
    const std::string address = "127.0.0.1:" + std::to_string(kServerPort);

    // Different ports: each node broadcasts its announces to its own port, so the local network never joins them
    DesktopNodeConfig aliceConfig;
    aliceConfig.packageDir = makePackage(root, "alice").string();
    aliceConfig.port = kAlicePort;
    aliceConfig.nodeId = 1;
    aliceConfig.roomServer = address;
    DesktopNodeConfig bobConfig;
    bobConfig.packageDir = makePackage(root, "bob").string();
    bobConfig.port = kBobPort;
    bobConfig.nodeId = 2;
    bobConfig.roomServer = address;

    DesktopNode alice(aliceConfig);
    DesktopNode bob(bobConfig);
    std::string error;
    REQUIRE_MESSAGE(alice.start(&error), error);
    REQUIRE_MESSAGE(bob.start(&error), error);
    REQUIRE(alice.controller().submit(domain::Command::setPlayerName("Alice")) == domain::CommandStatus::Ok);
    REQUIRE(bob.controller().submit(domain::Command::setPlayerName("Bob")) == domain::CommandStatus::Ok);
    REQUIRE(alice.controller().submit(domain::Command::createRoom()) == domain::CommandStatus::Ok);
    const auto made = alice.host().current()->node->device().snapshot();
    const std::string code = made->rooms[static_cast<size_t>(made->roomIndex)].code;
    REQUIRE(bob.controller().submit(domain::Command::joinRoom(domain::formatRoomCode(code))) == domain::CommandStatus::Ok);

    {
        FakeDevice aliceDevice(alice, 0.3);
        FakeDevice bobDevice(bob, 0.0);  // Bob only listens
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        while (Clock::now() < deadline && (member(alice, "Bob") == nullptr || member(bob, "Alice") == nullptr)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));  // audio flows
        bob.takeOutputPeak();
        std::this_thread::sleep_for(std::chrono::milliseconds(500));

        const network::RoomServerStatus status = alice.host().current()->node->roomServerStatus();
        CHECK(std::string(network::roomServerStateName(status.state)) == "joined");
        CHECK(status.members == 1);
        CHECK(member(alice, "Bob") != nullptr);
        CHECK(member(bob, "Alice") != nullptr);
        CHECK(bob.host().current()->node->session().stats().activeStreams == 1);
        CHECK(bob.takeOutputPeak() > 0.01f);  // Alice's guitar, through the path the server helped open
    }

    bob.stop();
    alice.stop();
}

TEST_CASE("A node whose room server goes silent (a router restarting) notices it and joins again once the server answers") {
    REQUIRE(network::RoomServerClient::available());
    constexpr uint16_t kSilentPort = 19447;
    // The server in a child process, so it can be frozen: its TCP connection stays open and nothing answers
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        AooServer::Ptr server = AooServer::create();
        AooServerSettings settings;
        settings.portNumber = kSilentPort;
        settings.socketType = kAooSocketIPv4;
        if (server->setup(settings) != kAooOk) ::_exit(1);
        server->setUseInternalRelay(kAooFalse);
        std::thread udp([&] { server->receive(kAooInfinite); });
        server->run(kAooInfinite);
        ::_exit(0);
    }
    struct Reap {
        pid_t pid;
        ~Reap() {
            ::kill(pid, SIGCONT);
            ::kill(pid, SIGKILL);
            ::waitpid(pid, nullptr, 0);
        }
    } reap{child};

    const fs::path root = fs::temp_directory_path() / ("jamzero-room-server-silent-" + std::to_string(::getpid()));
    fs::remove_all(root);
    struct Cleanup {
        fs::path path;
        ~Cleanup() {
            std::error_code ignored;
            fs::remove_all(path, ignored);
        }
    } cleanup{root};
    DesktopNodeConfig config;
    config.packageDir = makePackage(root, "alice").string();
    config.port = kAlicePort;
    config.nodeId = 1;
    config.roomServer = "127.0.0.1:" + std::to_string(kSilentPort);
    DesktopNode alice(config);
    std::string error;
    REQUIRE_MESSAGE(alice.start(&error), error);
    REQUIRE(alice.controller().submit(domain::Command::createRoom()) == domain::CommandStatus::Ok);
    const auto status = [&] { return alice.host().current()->node->roomServerStatus(); };
    const auto waitFor = [&](auto done, int seconds) {
        const auto deadline = Clock::now() + std::chrono::seconds(seconds);
        while (Clock::now() < deadline && !done()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return done();
    };
    REQUIRE(waitFor([&] { return status().state == network::RoomServerStatus::State::Joined; }, 10));
    const uint32_t attempts = status().attempts;

    ::kill(child, SIGSTOP);
    // AoO pings the server every 5 s and gives up 15 s after the last answer: then the client tries again every 5 s
    CHECK(waitFor([&] { return status().state != network::RoomServerStatus::State::Joined; }, 25));
    ::kill(child, SIGCONT);
    CHECK(waitFor([&] { return status().state == network::RoomServerStatus::State::Joined && status().attempts > attempts; }, 20));
    alice.stop();
}
