#pragma once

#include <mutex>
#include <string>

#include "jamzero/update/updater.hpp"

namespace jamzero::update {

// A computer's app: looks for a later release and gives the address of its file for this computer; installs nothing (the person
// downloads it in the browser). The requests and the status come from any thread; the work is done by the thread that calls run()
class AppCheck {
public:
    struct Status {
        State state = State::Idle;  // Idle, Checking, UpToDate, Available or Failed
        std::string version;        // Available: of the release found
        std::string url;            // Available: its file for this computer
        std::string error;          // Failed
    };

    // releaseUrl: GitHub's description of the latest release (readRelease); fileName: the release's file for this computer
    AppCheck(ISource& source, std::string releaseUrl, std::string fileName, std::string currentVersion);

    // False while a check runs
    bool requestCheck();
    Status status() const;
    // Does the check asked for; false when there was none
    bool run();

private:
    void finish(Status status);

    ISource& source_;
    const std::string releaseUrl_;
    const std::string fileName_;
    const std::string current_;
    mutable std::mutex mutex_;  // status_ and requested_
    Status status_;
    bool requested_ = false;
};

}  // namespace jamzero::update
