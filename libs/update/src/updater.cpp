#include "jamzero/update/updater.hpp"

#include <utility>

#include "jamzero/crypto/crypto.hpp"

namespace jamzero::update {

Updater::Updater(ISource& source, ITarget& target, std::string releaseUrl, std::string currentVersion)
    : source_(source), target_(target), releaseUrl_(std::move(releaseUrl)), current_(std::move(currentVersion)) {}

bool Updater::requestCheck() {
    std::lock_guard<std::mutex> lock(mutex_);
    // An installed update waits for the restart: looking again would only write the same slot twice
    if (request_ != Request::None || status_.state == State::Installed) return false;
    request_ = Request::Check;
    status_ = {};
    status_.state = State::Checking;
    return true;
}

bool Updater::requestInstall() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (request_ != Request::None || status_.state != State::Available) return false;
    request_ = Request::Install;
    status_.state = State::Installing;
    status_.percent = 0;
    return true;
}

Status Updater::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

bool Updater::run() {
    Request request;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        request = request_;
    }
    if (request == Request::None) return false;
    if (request == Request::Check) check();
    else install();
    return true;
}

void Updater::finish(State state, const std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    status_.state = state;
    status_.error = error;
    status_.version = state == State::Available || state == State::Installed ? found_.version : std::string();
    request_ = Request::None;
}

void Updater::check() {
    std::string text, error;
    const bool fetched = source_.fetch(releaseUrl_, [&](const uint8_t* data, size_t size) {
        if (text.size() + size > kMaxReleaseBytes) return false;
        text.append(reinterpret_cast<const char*>(data), size);
        return true;
    }, &error);
    if (error == kNotFound) error = "no update is published";
    if (!fetched) return finish(State::Failed, error.empty() ? "the release's description is too long" : error);
    Release release;
    if (!readRelease(text, release, &error)) return finish(State::Failed, error);
    // An older release is never offered
    if (!isNewer(release.version, current_)) return finish(State::UpToDate);
    if (release.firmware.size > target_.capacity(Part::Firmware) || release.package.size > target_.capacity(Part::Package)) {
        return finish(State::Failed, "the update does not fit: install it over USB");
    }
    found_ = std::move(release);
    finish(State::Available);
}

void Updater::install() {
    const uint32_t total = found_.package.size + found_.firmware.size;
    std::string error;
    if (!installPart(Part::Package, found_.package, 0, total, error) ||
        !installPart(Part::Firmware, found_.firmware, found_.package.size, total, error) || !target_.activate(&error)) {
        return finish(State::Failed, error);
    }
    finish(State::Installed);
}

bool Updater::installPart(Part part, const File& file, uint32_t done, uint32_t total, std::string& error) {
    if (!target_.begin(part, file.size, &error)) return false;
    crypto::Sha256 hash;
    uint32_t written = 0;
    std::string writeError;
    const bool fetched = source_.fetch(file.url, [&](const uint8_t* data, size_t size) {
        if (size > file.size - written) {
            writeError = "the downloaded file is not the one announced";
            return false;
        }
        if (!target_.write(data, size, &writeError)) return false;
        hash.update(data, size);
        written += static_cast<uint32_t>(size);
        const int percent = static_cast<int>(static_cast<uint64_t>(done + written) * 100 / total);
        std::lock_guard<std::mutex> lock(mutex_);
        status_.percent = percent;
        return true;
    }, &error);
    Hash actual{};
    hash.finish(actual.data());
    if (!fetched || written != file.size || !crypto::equal(actual.data(), file.hash.data(), actual.size())) {
        target_.abort();
        if (!writeError.empty()) error = writeError;
        else if (fetched) error = "the downloaded file is damaged";
        return false;
    }
    return target_.end(&error);
}

}  // namespace jamzero::update
