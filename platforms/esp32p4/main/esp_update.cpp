#include "esp_update.hpp"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>

#include "esp_app_desc.h"
#include "esp_commands.hpp"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "jamzero/update/preset_download.hpp"
#include "jamzero/update/updater.hpp"
#include "sdkconfig.h"

namespace jamzero::esp {
namespace {

constexpr uint32_t kStackBytes = 16384;  // in PSRAM: this task never writes the flash itself
constexpr UBaseType_t kPriority = 2;     // with the screen, below everything that plays
constexpr size_t kChunkBytes = 4096;     // one flash sector

// GitHub describes the release itself and answers with a redirection to its file server for the files
class HttpsSource final : public update::ISource {
public:
    bool fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string* error) override {
        esp_http_client_config_t config{};
        config.url = url.c_str();
        config.timeout_ms = 15000;
        config.buffer_size = 4096;     // the redirection's address is about 1 KB
        config.buffer_size_tx = 4096;  // and is sent back in the next request
        config.crt_bundle_attach = esp_crt_bundle_attach;
        config.user_agent = "jamzero-pedal";
        const std::unique_ptr<esp_http_client, void (*)(esp_http_client_handle_t)> client(
            esp_http_client_init(&config), [](esp_http_client_handle_t c) { esp_http_client_cleanup(c); });
        if (!client) return fail(error, "not enough memory");
        if (!open(client.get(), error)) return false;
        const std::unique_ptr<char, void (*)(void*)> buffer(static_cast<char*>(heap_caps_malloc(kChunkBytes, MALLOC_CAP_SPIRAM)), heap_caps_free);
        if (!buffer) return fail(error, "not enough memory");
        for (;;) {
            const int n = esp_http_client_read(client.get(), buffer.get(), kChunkBytes);
            if (n < 0) return fail(error, "the connection was lost");
            if (n == 0) break;
            if (!sink(reinterpret_cast<const uint8_t*>(buffer.get()), static_cast<size_t>(n))) return false;
        }
        return esp_http_client_is_complete_data_received(client.get()) || fail(error, "the connection was lost");
    }

private:
    static bool fail(std::string* error, const char* reason) {
        *error = reason;
        return false;
    }
    static bool open(esp_http_client_handle_t client, std::string* error) {
        for (int hop = 0; hop < 5; ++hop) {
            if (esp_http_client_open(client, 0) != ESP_OK || esp_http_client_fetch_headers(client) < 0) {
                return fail(error, "no connection to the server");
            }
            const int status = esp_http_client_get_status_code(client);
            if (status == 200) return true;
            if (status == 404) return fail(error, update::kNotFound);
            if (status == 403 || status == 429) return fail(error, "the server is busy, try again later");  // 60 requests an hour per address
            if (status < 301 || status > 308 || esp_http_client_set_redirection(client) != ESP_OK) break;
            esp_http_client_close(client);
        }
        return fail(error, "the server did not answer as expected");
    }
};

// The slot that does not run, and its package; every flash access runs on the control task
class SlotTarget final : public update::ITarget {
public:
    SlotTarget() : app_(esp_ota_get_next_update_partition(nullptr)) {
        const esp_partition_t* running = esp_ota_get_running_partition();
        const bool second = running && running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1;
        package_ = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, second ? "package" : "package_1");
        if (app_ == running) app_ = nullptr;
    }
    bool ready() const { return app_ && package_; }

    uint32_t capacity(update::Part part) override { return part == update::Part::Firmware ? app_->size : package_->size; }
    bool begin(update::Part part, uint32_t size, std::string* error) override {
        part_ = part;
        size_ = size;
        written_ = erased_ = 0;
        if (part == update::Part::Package) return true;
        return flash([&] { return esp_ota_begin(app_, OTA_WITH_SEQUENTIAL_WRITES, &handle_); }, error);
    }
    bool write(const uint8_t* data, size_t size, std::string* error) override {
        if (part_ == update::Part::Firmware) return flash([&] { return esp_ota_write(handle_, data, size); }, error);
        return flash([&] {
            // The sectors are erased as they are reached, so no call holds the control task for long
            while (erased_ < written_ + size) {
                if (const esp_err_t err = esp_partition_erase_range(package_, erased_, package_->erase_size); err != ESP_OK) return err;
                erased_ += package_->erase_size;
            }
            const esp_err_t err = esp_partition_write(package_, written_, data, size);
            written_ += static_cast<uint32_t>(size);
            return err;
        }, error);
    }
    bool end(std::string* error) override {
        // Also checks the image itself (its header, its own SHA-256)
        return part_ == update::Part::Package || flash([&] { return esp_ota_end(handle_); }, error);
    }
    void abort() override {
        std::string ignored;
        if (part_ == update::Part::Firmware) flash([&] { return esp_ota_abort(handle_); }, &ignored);
    }
    bool activate(std::string* error) override {
        return flash([&] { return esp_ota_set_boot_partition(app_); }, error);
    }

private:
    template <typename F>
    static bool flash(F&& work, std::string* error) {
        esp_err_t err = ESP_FAIL;
        if (!runOnCommandTask([&] { err = work(); })) return false;
        if (err == ESP_OK) return true;
        *error = std::string("the flash refused it (") + esp_err_to_name(err) + ")";
        return false;
    }

    const esp_partition_t* app_ = nullptr;
    const esp_partition_t* package_ = nullptr;
    update::Part part_ = update::Part::Package;
    esp_ota_handle_t handle_ = 0;
    uint32_t size_ = 0, written_ = 0, erased_ = 0;
};

update::Updater* updater = nullptr;
update::PresetDownload* presets = nullptr;
TaskHandle_t task = nullptr;

void updateTaskMain(void*) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (presets->run()) std::printf("  preset: %s\n", presets->status().error.empty() ? "downloaded" : presets->status().error.c_str());
        while (updater->run()) {
            const update::Status s = updater->status();
            std::printf("  update: state %d %s%s\n", static_cast<int>(s.state), s.version.c_str(), s.error.c_str());
        }
    }
}

bool ask(bool (update::Updater::*request)()) {
    if (!updater || !(updater->*request)()) return false;
    xTaskNotifyGive(task);
    return true;
}

}  // namespace

bool startUpdater() {
    static HttpsSource source;
    static SlotTarget target;
    if (!target.ready()) return false;
    static update::Updater instance(source, target, CONFIG_JAMZERO_UPDATE_URL, esp_app_get_description()->version);
    updater = &instance;
    static update::PresetDownload download(source, CONFIG_JAMZERO_PRESET_URL);
    presets = &download;
    if (xTaskCreatePinnedToCoreWithCaps(updateTaskMain, "update", kStackBytes, nullptr, kPriority, &task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) return true;
    updater = nullptr;
    presets = nullptr;
    return false;
}

ui::UpdateInfo updateInfo() {
    ui::UpdateInfo info;
    if (!updater) return info;
    const update::Status s = updater->status();
    info.supported = true;
    using From = update::State;
    using To = ui::UpdateInfo::State;
    switch (s.state) {
        case From::Idle: info.state = To::Idle; break;
        case From::Checking: info.state = To::Checking; break;
        case From::UpToDate: info.state = To::UpToDate; break;
        case From::Available: info.state = To::Available; break;
        case From::Installing: info.state = To::Installing; break;
        case From::Installed: info.state = To::Installed; break;
        case From::Failed: info.state = To::Failed; break;
    }
    info.version = s.version;
    info.percent = s.percent;
    info.error = s.error;
    return info;
}

ui::PresetDownloadInfo presetDownload() {
    ui::PresetDownloadInfo info;
    if (!presets) return info;
    const update::PresetDownload::Status s = presets->status();
    info.supported = true;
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
bool downloadPreset(const std::string& code) {
    if (!presets || !presets->request(code)) return false;
    xTaskNotifyGive(task);
    return true;
}
std::string takePreset() { return presets ? presets->take() : std::string(); }

bool checkForUpdate() { return ask(&update::Updater::requestCheck); }
bool installUpdate() { return ask(&update::Updater::requestInstall); }
void restartBoard() {
    runOnCommandTask([] { esp_restart(); });
}

}  // namespace jamzero::esp
