#include <doctest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <functional>
#include <string>
#include <thread>

#include "control_fixtures.hpp"
#include "jamzero/desktop/control_server.hpp"
#include "jamzero/desktop/remote_backend.hpp"

using namespace jamzero;
using jamzero::testing::ControlRig;
using jamzero::testing::checkSame;
using domain::Command;
using domain::CommandStatus;

namespace {

// Waits up to `seconds` for a condition
bool eventually(const std::function<bool()>& condition, double seconds = 3.0) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < end) {
        if (condition()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return condition();
}

desktop::RemoteConfig remoteTo(const desktop::ControlServer& server, std::string password = {}) {
    desktop::RemoteConfig c;
    c.host = "127.0.0.1";
    c.port = server.port();
    c.password = std::move(password);
    c.timeoutSeconds = 5.0;
    return c;
}

// A raw TCP client on the loopback (what a misbehaving peer would do)
int rawConnect(uint16_t port) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    return fd;
}

// True when the server closed the connection (reads end of stream within the time)
bool closedByPeer(int fd, double seconds = 3.0) {
    timeval tv{static_cast<int>(seconds), 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    char buf[4096];
    for (;;) {
        const ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n == 0) return true;
        if (n < 0) return errno != EAGAIN && errno != EWOULDBLOCK;  // a reset (it closed with our bytes unread) or a timeout
    }
}

}  // namespace

TEST_CASE("a remote UI sees the node's state and drives it over TCP") {
    ControlRig rig;
    desktop::ControlServer server(rig.api, rig.config);
    std::string error;
    REQUIRE_MESSAGE(server.start(0, &error, true), error);
    desktop::RemoteBackend remote(remoteTo(server));
    REQUIRE_MESSAGE(remote.start(&error), error);
    CHECK(remote.connected());
    CHECK(eventually([&] { return server.clients() == 1; }));
    checkSame(*rig.api.state(), *remote.state());
    CHECK(remote.capabilities().supportedModes == rig.target.capabilities().supportedModes);
    CHECK(remote.info().firmwareVersion == "test (remote)");
    CHECK(eventually([&] { return remote.health().available; }));

    // Commands of the UI, by row and index, reach the node by identifier
    CHECK(remote.submit(Command::setEffectType(static_cast<int32_t>(control::findEffect(*remote.state(), "pre.1")), "pitch_sequencer")) ==
          CommandStatus::Ok);
    const int seq = control::findEffect(*remote.state(), "stage:pitch_sequencer");
    REQUIRE(seq >= 0);
    CHECK(remote.submit(Command::setEffectParam(seq, 0, 133.0f)) == CommandStatus::Ok);
    CHECK(remote.state()->effects[static_cast<size_t>(seq)].params[0].value == doctest::Approx(133.0f));  // at once
    CHECK(rig.api.state()->effects[static_cast<size_t>(seq)].params[0].value == doctest::Approx(133.0f));
    CHECK(remote.submit(Command::setVolume(99.0f)) == CommandStatus::Clamped);
    CHECK(remote.submit(Command::selectPreset(1)) == CommandStatus::Ok);
    CHECK(rig.api.state()->presetIndex == 1);
    CHECK(remote.state()->presetIndex == 1);
    CHECK(remote.submit(Command::selectPreset(99)) == CommandStatus::InvalidArgument);  // never sent

    // A change made elsewhere (the pedal's own screen) arrives through the subscription
    CHECK(rig.api.setMute(true).ok());
    CHECK(eventually([&] { return remote.state()->muted; }));
    CHECK(eventually([&] { return remote.state()->revision == rig.api.state()->revision; }));
    checkSame(*rig.api.state(), *remote.state());
}

TEST_CASE("the password is asked for, and wrong ones are refused") {
    ControlRig rig;
    rig.config.password = "pedal board";
    desktop::ControlServer server(rig.api, rig.config);
    std::string error;
    REQUIRE_MESSAGE(server.start(0, &error, true), error);
    {
        desktop::RemoteBackend remote(remoteTo(server));
        CHECK_FALSE(remote.start(&error));
        CHECK(error == "the node asks for a password");
    }
    {
        desktop::RemoteBackend remote(remoteTo(server, "pedal"));
        CHECK_FALSE(remote.start(&error));
        CHECK(error == "wrong password");
    }
    desktop::RemoteBackend remote(remoteTo(server, "pedal board"));
    REQUIRE_MESSAGE(remote.start(&error), error);
    CHECK(remote.submit(Command::setVolume(-3.0f)) == CommandStatus::Ok);
    CHECK(rig.api.state()->volumeDb == doctest::Approx(-3.0f));
}

TEST_CASE("the server bounds its clients and their lines") {
    ControlRig rig;
    desktop::ControlServer server(rig.api, rig.config);
    std::string error;
    REQUIRE_MESSAGE(server.start(0, &error, true), error);
    int fds[desktop::ControlServer::kMaxClients];
    for (int& fd : fds) fd = rawConnect(server.port());
    CHECK(eventually([&] { return server.clients() == desktop::ControlServer::kMaxClients; }));
    const int extra = rawConnect(server.port());
    CHECK(closedByPeer(extra));  // the fifth is turned away
    CHECK(server.refused() == 1);
    close(extra);

    const std::string huge(70000, 'x');  // a line over 64 KiB
    send(fds[0], huge.data(), huge.size(), 0);
    CHECK(closedByPeer(fds[0]));
    const std::string bye = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"auth\",\"params\":{}}\n";
    send(fds[1], bye.data(), bye.size(), 0);  // invalid params: answered, the connection stays
    char buf[512];
    CHECK(recv(fds[1], buf, sizeof(buf), 0) > 0);
    for (int i = 1; i < 4; ++i) close(fds[i]);
    CHECK(eventually([&] { return server.clients() == 0; }));
    close(fds[0]);
}

TEST_CASE("a remote UI survives the node going away and comes back with it") {
    ControlRig rig;
    auto server = std::make_unique<desktop::ControlServer>(rig.api, rig.config);
    std::string error;
    REQUIRE_MESSAGE(server->start(0, &error, true), error);
    const uint16_t port = server->port();
    desktop::RemoteBackend remote(remoteTo(*server));
    REQUIRE_MESSAGE(remote.start(&error), error);

    server.reset();  // the pedal reboots
    CHECK(eventually([&] { return !remote.connected(); }));
    CHECK_FALSE(remote.health().available);
    CHECK(remote.submit(Command::setMute(true)) == CommandStatus::Failed);
    CHECK_FALSE(remote.state()->presets.empty());  // the last state stays on screen

    rig.api.setVolume(-9.0f);
    server = std::make_unique<desktop::ControlServer>(rig.api, rig.config);
    REQUIRE_MESSAGE(server->start(port, &error, true), error);
    CHECK(eventually([&] { return remote.connected(); }, 5.0));
    CHECK(remote.reconnects() == 1);
    CHECK(remote.state()->volumeDb == doctest::Approx(-9.0f));
    CHECK(remote.submit(Command::setMute(true)) == CommandStatus::Ok);
    CHECK(rig.api.state()->muted);
}
