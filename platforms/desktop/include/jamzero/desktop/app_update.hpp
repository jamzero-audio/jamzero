#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "jamzero/ui/backend.hpp"
#include "jamzero/update/app_check.hpp"
#include "jamzero/update/preset_download.hpp"

namespace jamzero::desktop {

// Downloads over HTTPS with the system's own client (macOS: NSURLSession, Windows: WinHTTP); elsewhere it always fails
class HttpsSource final : public update::ISource {
public:
    bool fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string* error) override;
};

// The release's file of this computer's app (JamZero-macos.zip, JamZero-windows.zip); empty where none is published
const char* appReleaseFileName();

// Looks for a later release of the app on a thread of its own, only when asked; the person downloads it in the browser
class AppUpdate {
public:
    // releaseUrl: GitHub's description of the latest release
    AppUpdate(std::string releaseUrl, std::string currentVersion);
    // Waits for a check that is still running (the HTTPS client gives up after 15 s)
    ~AppUpdate();
    AppUpdate(const AppUpdate&) = delete;
    AppUpdate& operator=(const AppUpdate&) = delete;

    // False when this computer has no file in the releases or a check runs
    bool check();
    ui::UpdateInfo info() const;
    // Opens the file found in the browser; false when none was found or the browser could not be started
    bool openDownload();

private:
    HttpsSource source_;
    update::AppCheck check_;
    std::mutex threadMutex_;
    std::thread thread_;
};

// Gets a preset of the site by its code, on a thread of its own
class PresetFetch {
public:
    PresetFetch();
    // Waits for a download that is still running (the HTTPS client gives up after 15 s)
    ~PresetFetch();
    PresetFetch(const PresetFetch&) = delete;
    PresetFetch& operator=(const PresetFetch&) = delete;

    bool start(const std::string& code);
    ui::PresetDownloadInfo info() const;
    std::string take() { return download_.take(); }

private:
    HttpsSource source_;
    update::PresetDownload download_;
    std::mutex threadMutex_;
    std::thread thread_;
};

// Calls `open` with the code of each jamzero://preset/<code> link the system hands to the app (macOS; nothing elsewhere).
// Main thread, before the window opens: the link that started the app comes with the first events
void onPresetLink(std::function<void(const std::string& code)> open);
// The code of such a link; empty when it is not one
std::string presetCodeOfLink(const std::string& link);

}  // namespace jamzero::desktop
