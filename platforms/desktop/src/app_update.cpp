#include "jamzero/desktop/app_update.hpp"

#include <utility>

#include "jamzero/desktop/file_browser.hpp"
#include "jamzero/domain/preset_name.hpp"

namespace jamzero::desktop {

const char* appReleaseFileName() {
#if defined(__APPLE__)
    return "JamZero-macos.zip";
#elif defined(_WIN32)
    return "JamZero-windows.zip";
#else
    return "";
#endif
}

AppUpdate::AppUpdate(std::string releaseUrl, std::string currentVersion)
    : check_(source_, std::move(releaseUrl), appReleaseFileName(), std::move(currentVersion)) {}

AppUpdate::~AppUpdate() {
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (thread_.joinable()) thread_.join();
}

bool AppUpdate::check() {
    if (*appReleaseFileName() == '\0') return false;
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (!check_.requestCheck()) return false;
    if (thread_.joinable()) thread_.join();  // the last check, finished: requestCheck refuses while one runs
    thread_ = std::thread([this] { check_.run(); });
    return true;
}

ui::UpdateInfo AppUpdate::info() const {
    ui::UpdateInfo info;
    info.supported = *appReleaseFileName() != '\0';
    info.download = true;
    const update::AppCheck::Status s = check_.status();
    using From = update::State;
    using To = ui::UpdateInfo::State;
    switch (s.state) {
        case From::Checking: info.state = To::Checking; break;
        case From::UpToDate: info.state = To::UpToDate; break;
        case From::Available: info.state = To::Available; break;
        case From::Failed: info.state = To::Failed; break;
        default: info.state = To::Idle; break;
    }
    info.version = s.version;
    info.error = s.error;
    return info;
}

bool AppUpdate::openDownload() {
    const update::AppCheck::Status s = check_.status();
    return s.state == update::State::Available && openUrl(s.url);
}

PresetFetch::PresetFetch() : download_(source_, JAMZERO_PRESET_URL) {}

PresetFetch::~PresetFetch() {
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (thread_.joinable()) thread_.join();
}

bool PresetFetch::start(const std::string& code) {
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (!download_.request(code)) return false;
    if (thread_.joinable()) thread_.join();  // the last download, finished: request refuses while one runs
    thread_ = std::thread([this] { download_.run(); });
    return true;
}

ui::PresetDownloadInfo PresetFetch::info() const {
    ui::PresetDownloadInfo info;
#if defined(__APPLE__) || defined(_WIN32)
    info.supported = true;  // HttpsSource has a client there
#endif
    const update::PresetDownload::Status s = download_.status();
    using From = update::PresetDownload::State;
    using To = ui::PresetDownloadInfo::State;
    switch (s.state) {
        case From::Idle: info.state = To::Idle; break;
        case From::Downloading: info.state = To::Downloading; break;
        case From::Ready: info.state = To::Ready; break;
        case From::Failed: info.state = To::Failed; break;
    }
    info.error = s.error;
    return info;
}

std::string presetCodeOfLink(const std::string& link) {
    const std::string prefix = "jamzero://preset/";
    std::string code;
    if (link.compare(0, prefix.size(), prefix) != 0 || !domain::normalizePresetCode(link.substr(prefix.size()), code)) return {};
    return code;
}

#if !defined(__APPLE__)
void onPresetLink(std::function<void(const std::string&)>) {}
#endif

}  // namespace jamzero::desktop
