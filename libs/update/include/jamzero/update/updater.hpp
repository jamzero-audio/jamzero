#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "jamzero/update/release.hpp"

namespace jamzero::update {

// The reason a source gives when the server has nothing at the address (404)
constexpr const char* kNotFound = "not found";

// How a release or a preset is downloaded (HTTPS)
class ISource {
public:
    virtual ~ISource() = default;
    // Gives what is at `url` to `sink` in parts; stops when it returns false. False with a reason unless all of it came
    virtual bool fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string* error) = 0;
};

enum class Part : uint8_t { Package, Firmware };

// Where an update is written: the slot that does not run
class ITarget {
public:
    virtual ~ITarget() = default;
    virtual uint32_t capacity(Part part) = 0;
    virtual bool begin(Part part, uint32_t size, std::string* error) = 0;
    virtual bool write(const uint8_t* data, size_t size, std::string* error) = 0;
    virtual bool end(std::string* error) = 0;
    // Drops the part being written
    virtual void abort() = 0;
    // The next start runs the new slot; called once both parts are written and checked
    virtual bool activate(std::string* error) = 0;
};

enum class State : uint8_t { Idle, Checking, UpToDate, Available, Installing, Installed, Failed };

struct Status {
    State state = State::Idle;
    std::string version;  // of the update found
    int percent = 0;      // Installing
    std::string error;    // Failed
};

// Looks for an update and installs it, each only when asked. The requests and the status come from any thread; the work is done
// by the thread that calls run(), which must be neither the audio nor the network thread
class Updater {
public:
    // releaseUrl: GitHub's description of the latest release (readRelease)
    Updater(ISource& source, ITarget& target, std::string releaseUrl, std::string currentVersion);

    // False when something is already going on. An update can be installed once a check has found it
    bool requestCheck();
    bool requestInstall();
    Status status() const;
    // Does what was asked for; false when there was nothing to do. An update that fails leaves the running firmware in place
    bool run();

private:
    enum class Request : uint8_t { None, Check, Install };
    void check();
    void install();
    bool installPart(Part part, const File& file, uint32_t done, uint32_t total, std::string& error);
    void finish(State state, const std::string& error = {});

    ISource& source_;
    ITarget& target_;
    const std::string releaseUrl_;
    const std::string current_;
    mutable std::mutex mutex_;  // status_ and request_
    Status status_;
    Request request_ = Request::None;
    Release found_;  // the worker's only
};

}  // namespace jamzero::update
