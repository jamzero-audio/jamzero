#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "jamzero/control/json.hpp"

#include "jamzero/control/control.hpp"

namespace jamzero::control {

// The JSON-RPC 2.0 side of the control protocol (see AGENTS.md), independent of the transport: a server reads lines from a
// connection, hands them to that connection's Session, writes back the lines it returns and calls poll() for notifications.

// Splits received bytes into lines (UTF-8 JSON, one object per line); a line longer than the limit closes the connection
class LineReader {
public:
    explicit LineReader(size_t maxLine = 65536) : max_(maxLine) {}
    // Appends complete lines to `lines`; false when a line exceeds the limit (the connection must close)
    bool feed(const char* data, size_t size, std::vector<std::string>& lines);

private:
    size_t max_;
    std::string partial_;
};

// Compares two passwords without stopping at the first difference
bool sameSecret(std::string_view given, std::string_view secret) noexcept;

// Private, link-local and loopback IPv4 addresses (host byte order): who may connect when no password is set
bool isLocalAddress(uint32_t ipv4) noexcept;

// Wrong passwords per address, shared by the sessions of one server: 5 lock the address for 10 s
class AuthGuard {
public:
    static constexpr int kMaxFailures = 5;
    static constexpr double kLockSeconds = 10.0;
    static constexpr size_t kMaxEntries = 64;
    bool locked(uint32_t ipv4, double now) const;
    // A wrong password; true when the address is now locked
    bool failed(uint32_t ipv4, double now);
    void succeeded(uint32_t ipv4) { entries_.erase(ipv4); }

private:
    struct Entry {
        int failures = 0;
        double lockedUntil = 0.0;
        double last = 0.0;
    };
    std::map<uint32_t, Entry> entries_;
};

struct SessionConfig {
    std::string password;  // empty: no password, local addresses only
    std::string device = "JamZero";
    std::string firmware;
    double stateInterval = 0.1;   // at most 10 state notifications a second
    double healthInterval = 1.0;
    double tunerInterval = 0.04;  // at most 25 a second
    double playerInterval = 0.1;
};

// One client connection
class Session {
public:
    Session(Api& api, const SessionConfig& config, AuthGuard& guard, uint32_t peerIpv4);

    // False when this peer may not connect: outside the local network without a password, or locked after wrong passwords
    bool admitted(double now) const;
    // Handles the lines one read brought (several param.set of one parameter: only the last is applied); responses go to `out`.
    // False: close the connection
    bool handle(const std::vector<std::string>& lines, std::vector<std::string>& out, double now);
    // The notifications due now for the topics this client subscribed to
    void poll(std::vector<std::string>& out, double now);

    bool authorized() const noexcept { return authorized_; }

private:
    Api& api_;
    const SessionConfig& config_;
    AuthGuard& guard_;
    uint32_t peer_;
    bool authorized_;
    bool closing_ = false;
    bool subState_ = false, subHealth_ = false, subTuner_ = false, subPlayer_ = false;
    uint64_t sentRevision_ = 0;
    std::string sentCore_, sentLibrary_;
    double lastState_ = -1e9, lastHealth_ = -1e9, lastTuner_ = -1e9, lastPlayer_ = -1e9;
    domain::TunerState sentTuner_;
    domain::PlayerState sentPlayer_;
    domain::RecorderState sentRecorder_;  // the player topic carries the recorder too
    bool tunerSent_ = false, playerSent_ = false;

    std::string dispatch(const Json& request, bool skip, double now);
};

}  // namespace jamzero::control
