#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

#include "jamzero/update/updater.hpp"

namespace jamzero::update {

constexpr size_t kMaxPresetBytes = 64 * 1024;

// Gets a preset of jamzero.audio by the code its page shows. The requests and the status come from any thread; the work is done
// by the thread that calls run()
class PresetDownload {
public:
    enum class State : uint8_t { Idle, Downloading, Ready, Failed };
    struct Status {
        State state = State::Idle;
        std::string error;  // Failed
    };

    // The code is added to `url` (https://jamzero.audio/api/codes/)
    PresetDownload(ISource& source, std::string url);

    // False for something that is not a code, or while a download runs
    bool request(const std::string& code);
    Status status() const;
    // The preset file once Ready, empty otherwise; a download that ended goes back to Idle
    std::string take();
    // Does the download asked for; false when there was none
    bool run();

private:
    ISource& source_;
    const std::string url_;
    mutable std::mutex mutex_;  // everything below
    Status status_;
    std::string code_;
    std::string preset_;
};

}  // namespace jamzero::update
