#include "jamzero/update/app_check.hpp"

#include <utility>

namespace jamzero::update {

AppCheck::AppCheck(ISource& source, std::string releaseUrl, std::string fileName, std::string currentVersion)
    : source_(source), releaseUrl_(std::move(releaseUrl)), fileName_(std::move(fileName)), current_(std::move(currentVersion)) {}

bool AppCheck::requestCheck() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (requested_) return false;
    requested_ = true;
    status_ = {};
    status_.state = State::Checking;
    return true;
}

AppCheck::Status AppCheck::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

void AppCheck::finish(Status status) {
    std::lock_guard<std::mutex> lock(mutex_);
    status_ = std::move(status);
    requested_ = false;
}

bool AppCheck::run() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!requested_) return false;
    }
    Status result;
    std::string text, error;
    const bool fetched = source_.fetch(releaseUrl_, [&](const uint8_t* data, size_t size) {
        if (text.size() + size > kMaxReleaseBytes) return false;
        text.append(reinterpret_cast<const char*>(data), size);
        return true;
    }, &error);
    File file;
    std::string version;
    if (!fetched) {
        result.state = State::Failed;
        result.error = error.empty() ? "the release's description is too long" : error == kNotFound ? "no update is published" : error;
    } else if (!readReleaseFile(text, fileName_, version, file, &error)) {
        result.state = State::Failed;
        result.error = error;
    } else if (!isNewer(version, current_)) {
        result.state = State::UpToDate;  // an older release is never offered
    } else {
        result.state = State::Available;
        result.version = std::move(version);
        result.url = std::move(file.url);
    }
    finish(std::move(result));
    return true;
}

}  // namespace jamzero::update
