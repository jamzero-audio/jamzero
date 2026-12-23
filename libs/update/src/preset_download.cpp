#include "jamzero/update/preset_download.hpp"

#include <utility>

#include "jamzero/domain/preset_name.hpp"

namespace jamzero::update {

PresetDownload::PresetDownload(ISource& source, std::string url) : source_(source), url_(std::move(url)) {}

bool PresetDownload::request(const std::string& code) {
    std::string digits;
    if (!domain::normalizePresetCode(code, digits)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.state == State::Downloading) return false;
    status_ = {State::Downloading, {}};
    code_ = std::move(digits);
    preset_.clear();
    return true;
}

PresetDownload::Status PresetDownload::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

std::string PresetDownload::take() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.state == State::Downloading) return {};
    status_ = {};
    return std::exchange(preset_, {});
}

bool PresetDownload::run() {
    std::string url;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_.state != State::Downloading) return false;
        url = url_ + code_;
    }
    std::string text, error;
    const bool fetched = source_.fetch(url, [&](const uint8_t* data, size_t size) {
        if (text.size() + size > kMaxPresetBytes) return false;
        text.append(reinterpret_cast<const char*>(data), size);
        return true;
    }, &error);
    std::lock_guard<std::mutex> lock(mutex_);
    if (fetched && !text.empty()) {
        status_.state = State::Ready;
        preset_ = std::move(text);
    } else {
        status_.state = State::Failed;
        status_.error = error == kNotFound ? "this code is wrong or has expired" : error.empty() ? "the answer is not a preset" : error;
    }
    return true;
}

}  // namespace jamzero::update
