#include "esp_ui.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_commands.hpp"
#include "esp_platform.hpp"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_heap_caps.h"
#include "esp_shield.hpp"
#include "esp_timer.h"
#include "esp_update.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/ui/presenter.hpp"
#include "jamzero/ui/ui_view.hpp"

// LVGL's memory pool (lv_conf.h): PSRAM, internal RAM is kept for the audio and the drivers
extern "C" void* jamzero_lvgl_pool_alloc(unsigned long bytes) { return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM); }

namespace jamzero::esp {

namespace {

constexpr int kWidth = 640;  // landscape, as the UI is designed
constexpr int kHeight = 480;
// The screen shown the other way up (a case holding the panel turned): set by the node's setting, taken by the UI task between
// two frames (the picture) and by the touch task (its fit)
std::atomic<bool> gTurned{false};
constexpr uint8_t kTouch = 0x14;  // GT911
constexpr int kCore = 0;
constexpr UBaseType_t kPriority = 2;     // below control (5), player (8) and network (10)
constexpr uint32_t kStackBytes = 49152;  // commands prepare presets and effects on the caller's stack, as on the control threads
constexpr uint32_t kFrameMs = 20;        // touch poll and UI update period

// The node as the touchscreen sees it: the same calls as the desktop node's backend
class EspBackend final : public ui::IUiBackend {
public:
    EspBackend(node::NodeHost& host, node::NodeController& controller) : host_(host), controller_(controller) {}

    // Each call holds the instance it reads: a mode change frees the previous one once nothing holds it
    std::shared_ptr<const domain::DeviceState> state() override { return host_.current()->node->device().snapshot(); }
    domain::DeviceCapabilities capabilities() override { return host_.current()->node->device().capabilities(); }
    ui::HealthInfo health() override {
        const auto current = host_.current();
        node::AudioNode& n = *current->node;
        const network::NetworkStats net = n.session().stats();
        ui::HealthInfo h;
        h.available = true;
        h.deadlineMisses = n.deadlineMisses();
        h.blocksDropped = net.blocksDropped;
        h.packetLossPercent = net.reportedPacketLoss * 100.0;
        h.activePeers = net.activePeers;
        h.activeStreams = net.activeStreams;
        return h;
    }
    ui::DeviceInfo info() override {
        ui::DeviceInfo i;
        i.firmwareVersion = std::string(esp_app_get_description()->version) + " (ESP32-P4)";
        i.hardware = "Waveshare ESP32-P4-ETH + ES8388 shield";
        i.sampleRate = 48000;
        i.blockFrames = 64;
        // The board's current address on the room port (DHCP or link-local; none before Ethernet has one)
        EthernetInfo eth;
        if (refreshEthernetAddress(eth)) {
            char text[24];
            std::snprintf(text, sizeof(text), "%u.%u.%u.%u:9000", static_cast<unsigned>(eth.ipv4 >> 24),
                          static_cast<unsigned>((eth.ipv4 >> 16) & 0xFF), static_cast<unsigned>((eth.ipv4 >> 8) & 0xFF),
                          static_cast<unsigned>(eth.ipv4 & 0xFF));
            i.address = text;
        }
        return i;
    }
    // Commands run on the control task (internal stack: preparing a preset reads flash, which switches the cache off, and this
    // task's stack is in PSRAM); the UI task waits for the result, as it would for a direct call
    domain::CommandStatus submit(const domain::Command& command) override {
        const int64_t start = esp_timer_get_time();
        const domain::CommandStatus status = runCommand(command);
        if (const int64_t took = esp_timer_get_time() - start; took > longestWaitUs) {
            longestWaitUs = took;
            longestWaitCommand = static_cast<int>(command.type);
        }
        return status;
    }
    // The longest wait for a command since the last report: the screen stands still meanwhile, and a redraw's time includes it
    int64_t longestWaitUs = 0;
    int longestWaitCommand = -1;
    ui::UpdateInfo updateInfo() override { return esp::updateInfo(); }
    bool checkForUpdate() override { return esp::checkForUpdate(); }
    bool installUpdate() override { return esp::installUpdate(); }
    ui::PresetDownloadInfo presetDownload() override { return esp::presetDownload(); }
    bool downloadPreset(const std::string& code) override { return esp::downloadPreset(code); }
    std::string takePreset() override { return esp::takePreset(); }
    void restart() override { restartBoard(); }

private:
    node::NodeHost& host_;
    node::NodeController& controller_;
};

// GT911 touch controller: 16-bit registers, big-endian addresses, little-endian values
class Gt911 {
public:
    explicit Gt911(EspI2cBus& i2c) : i2c_(i2c) {}

    // Reads the product id and the resolution it reports; false when nothing answers
    bool begin() {
        uint8_t id[4] = {};
        if (!read(0x8140, id, 4)) return false;
        uint8_t res[4] = {};
        if (!read(0x8048, res, 4)) return false;
        std::printf("  touch: GT%c%c%c%c at 0x%02x, reports %dx%d\n", id[0] ? id[0] : ' ', id[1] ? id[1] : ' ', id[2] ? id[2] : ' ',
                    id[3] ? id[3] : ' ', kTouch, res[0] | (res[1] << 8), res[2] | (res[3] << 8));
        return true;
    }

    // Latest touch in the panel's native coordinates; false when the read failed (the last state stays)
    bool poll(int& x, int& y, bool& pressed) {
        uint8_t status = 0;
        if (!read(0x814E, &status, 1)) return false;
        if (!(status & 0x80)) {
            x = x_, y = y_, pressed = pressed_;  // no new report: unchanged
            return true;
        }
        const int count = status & 0x0F;
        if (count > 0) {
            uint8_t p[4] = {};
            if (read(0x8150, p, 4)) {
                x_ = p[0] | (p[1] << 8);
                y_ = p[2] | (p[3] << 8);
            }
        }
        pressed_ = count > 0;
        const uint8_t clear[3] = {0x81, 0x4E, 0x00};  // hands the buffer back to the controller
        i2c_.transfer(kTouch, clear, 3, nullptr, 0);
        x = x_, y = y_, pressed = pressed_;
        return true;
    }


private:
    bool read(uint16_t reg, uint8_t* out, size_t n) {
        const uint8_t addr[2] = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF)};
        return i2c_.transfer(kTouch, addr, 2, out, n);
    }

    EspI2cBus& i2c_;
    int x_ = 0, y_ = 0;
    bool pressed_ = false;
};

// Raw touch (px, py) -> landscape pixels: x = a px + b py + c, y = d px + e py + f, least-squares fits measured on the first
// panel (Waveshare 2.8inch DSI LCD; ASSUMED the same on every panel of that model). The GT911 says 480 x 640, but its x runs
// along the 640-pixel side.
//  - Normal way up: five targets, 9.9 px at worst.
//  - Turned: 9 targets tapped 8 times, mean error per target 0-13 px (the taps themselves spread about 30 px). Turning the
//    normal fit by 180 degrees instead put every tap 26-38 px too low: the fit holds where a finger lands against what it
//    aims at, which does not turn with the panel. The raw py stops at 639, which is y = 451: the lowest 29 lines read as 451.
struct TouchCalibration {
    float a, b, c, d, e, f;
};
constexpr TouchCalibration kNormalFit{-1.3614f, -0.0383f, 660.6f, 0.0109f, -0.6994f, 445.2f};
constexpr TouchCalibration kTurnedFit{1.2843f, -0.0043f, 5.0f, -0.0121f, 0.6976f, 7.8f};

struct UiTask {
    DisplayInfo display;
    EspI2cBus* i2c = nullptr;
    node::NodeHost* host = nullptr;
    node::NodeController* controller = nullptr;
};

constexpr int kBandLines = 16;  // LVGL draws 640 x 16 at a time (20 KiB), internal RAM

// Band rendering: LVGL's RGB565 band -> rotated into the panel's orientation -> copied into the frame buffer by the 2D DMA
struct BandFlush {
    esp_lcd_panel_handle_t panel = nullptr;
    uint16_t* rotated = nullptr;  // kWidth x kBandLines, DMA-capable internal RAM
    SemaphoreHandle_t done = nullptr;

    static bool IRAM_ATTR copied(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t*, void* ctx) {
        BaseType_t woken = pdFALSE;
        xSemaphoreGiveFromISR(static_cast<BandFlush*>(ctx)->done, &woken);
        return woken == pdTRUE;
    }

    // Landscape (x, y) is the panel's (y, 639 - x): the band x1..x2 x y1..y2 becomes panel columns y1..y2, rows 639-x2..639-x1.
    // Turned it is the panel's (479 - y, x): columns 479-y2..479-y1, rows x1..x2.
    bool turned = false;  // UI task: the way up of the frame being drawn
    void flush(int x1, int y1, int x2, int y2, const uint16_t* src) {
        const int w = x2 - x1 + 1, h = y2 - y1 + 1;
        if (turned) {
            for (int y = 0; y < h; ++y) {
                const uint16_t* row = src + y * w;
                for (int x = 0; x < w; ++x) rotated[x * h + (h - 1 - y)] = row[x];
            }
            esp_lcd_panel_draw_bitmap(panel, kHeight - 1 - y2, x1, kHeight - y1, x2 + 1, rotated);
            xSemaphoreTake(done, portMAX_DELAY);
            return;
        }
        for (int y = 0; y < h; ++y) {
            const uint16_t* row = src + y * w;
            for (int x = 0; x < w; ++x) rotated[(w - 1 - x) * h + y] = row[x];
        }
        esp_lcd_panel_draw_bitmap(panel, y1, kWidth - 1 - x2, y2 + 1, kWidth - x1, rotated);
        xSemaphoreTake(done, portMAX_DELAY);  // LVGL reuses its buffer, and the next band reuses `rotated`
    }
};

constexpr UBaseType_t kTouchPriority = 3;  // above the UI task, below control
constexpr uint32_t kTouchPollMs = 10;

// The touch reading the UI task takes each frame: positions packed as x << 16 | y in landscape pixels
struct TouchShared {
    EspI2cBus* i2c;
    std::atomic<uint32_t> at{0};
    std::atomic<bool> down{false};
    std::atomic<uint32_t> pressAt{0};
    std::atomic<uint32_t> presses{0};  // counts finger-down events
};

void touchTaskMain(void* arg) {
    auto* shared = static_cast<TouchShared*>(arg);
    Gt911 touch(*shared->i2c);
    if (!touch.begin()) {
        std::printf("  touch: no GT911 answers at 0x%02x, the screen only shows\n", kTouch);
        vTaskDelete(nullptr);
    }
    bool wasDown = false;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        int px = 0, py = 0;
        bool down = false;
        if (touch.poll(px, py, down)) {
            const TouchCalibration& cal = gTurned.load(std::memory_order_relaxed) ? kTurnedFit : kNormalFit;
            const float fx = cal.a * px + cal.b * py + cal.c, fy = cal.d * px + cal.e * py + cal.f;
            const int lx = std::clamp(static_cast<int>(std::lround(fx)), 0, kWidth - 1);
            const int ly = std::clamp(static_cast<int>(std::lround(fy)), 0, kHeight - 1);
            const uint32_t packed = static_cast<uint32_t>(lx) << 16 | static_cast<uint32_t>(ly);
            shared->at.store(packed, std::memory_order_relaxed);
            if (down && !wasDown) {
                shared->pressAt.store(packed, std::memory_order_relaxed);
                shared->presses.fetch_add(1, std::memory_order_release);
            }
            shared->down.store(down, std::memory_order_relaxed);
            wasDown = down;
        }
        xTaskDelayUntil(&wake, pdMS_TO_TICKS(kTouchPollMs));
    }
}

std::atomic<bool> gDrawing{false};

void uiTaskMain(void* arg) {
    std::unique_ptr<UiTask> t(static_cast<UiTask*>(arg));
    EspBackend backend(*t->host, *t->controller);
    ui::UiPresenter presenter(backend);
    constexpr size_t kBandBytes = kWidth * kBandLines * sizeof(uint16_t);
    BandFlush band;
    band.panel = static_cast<esp_lcd_panel_handle_t>(t->display.panel);
    // PSRAM: internal RAM goes to the command worker's stack; 20 KiB each stays small against the shared L2 cache, and the
    // 2D DMA reads PSRAM (its driver writes the cache back first)
    band.rotated = static_cast<uint16_t*>(heap_caps_aligned_alloc(64, kBandBytes, MALLOC_CAP_DMA | MALLOC_CAP_SPIRAM));
    auto* draw = static_cast<uint16_t*>(heap_caps_aligned_alloc(64, kBandBytes, MALLOC_CAP_SPIRAM));
    band.done = xSemaphoreCreateBinary();
    esp_lcd_dpi_panel_event_callbacks_t callbacks = {};
    callbacks.on_color_trans_done = BandFlush::copied;
    if (!band.rotated || !draw || !band.done ||
        esp_lcd_dpi_panel_register_event_callbacks(band.panel, &callbacks, &band) != ESP_OK) {
        std::printf("  ui: no memory for the draw buffers, the screen stays dark\n");
        vTaskDelete(nullptr);
    }
    ui::UiConfig config;
    config.width = kWidth;
    config.height = kHeight;
    config.bandBuffer = draw;
    config.bandPixels = kWidth * kBandLines;
    config.flushBand = [&band](int x1, int y1, int x2, int y2, const uint16_t* pixels) { band.flush(x1, y1, x2, y2, pixels); };
    ui::UiView view(presenter, config);
    // The touch controller is read by a task of its own every 10 ms, so a tap during a redraw (up to about 100 ms) is not lost
    auto* touch = new TouchShared{t->i2c};
    if (xTaskCreatePinnedToCoreWithCaps(touchTaskMain, "touch", 4096, touch, kTouchPriority, nullptr, kCore, MALLOC_CAP_SPIRAM) != pdPASS) {
        std::printf("  touch: could not start its task\n");
    }

    uint32_t pressesSeen = 0;
    int64_t last = esp_timer_get_time();
    uint32_t frames = 0;
    int64_t drawUs = 0, worstUs = 0;
    int64_t lastReport = last;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        const uint32_t presses = touch->presses.load(std::memory_order_acquire);
        if (presses != pressesSeen) {  // a press since the last frame, perhaps already released: the view clicks there
            pressesSeen = presses;
            const uint32_t at = touch->pressAt.load(std::memory_order_relaxed);
            view.setPointer(static_cast<int>(at >> 16), static_cast<int>(at & 0xFFFF), true);
        }
        const uint32_t at = touch->at.load(std::memory_order_relaxed);
        view.setPointer(static_cast<int>(at >> 16), static_cast<int>(at & 0xFFFF), touch->down.load(std::memory_order_relaxed));
        const int64_t now = esp_timer_get_time();
        const uint32_t elapsed = static_cast<uint32_t>((now - last) / 1000);
        last += static_cast<int64_t>(elapsed) * 1000;
        // A new way up takes effect between two frames: the whole screen is drawn again into its new place
        if (const bool turned = gTurned.load(std::memory_order_relaxed); turned != band.turned) {
            band.turned = turned;
            view.invalidateAll();
        }
        gDrawing.store(true, std::memory_order_relaxed);
        const bool drew = view.update(elapsed);
        gDrawing.store(false, std::memory_order_relaxed);
        if (drew) {
            const int64_t took = esp_timer_get_time() - now;
            drawUs += took;
            worstUs = std::max(worstUs, took);
            ++frames;
        }
        if (now - lastReport >= 10'000'000) {
            size_t pool = 0, peak = 0;
            ui::UiView::poolUsage(pool, peak);
            std::printf("  ui: %u redraws in 10 s, mean %.1f ms, worst %.1f ms (drawing, the copy and the commands; longest command %.1f ms, type %d), LVGL pool peak %u of %u KiB\n",
                        static_cast<unsigned>(frames), frames ? drawUs / 1000.0 / frames : 0.0, worstUs / 1000.0,
                        backend.longestWaitUs / 1000.0, backend.longestWaitCommand,
                        static_cast<unsigned>(peak / 1024), static_cast<unsigned>(pool / 1024));
            frames = 0, drawUs = 0, worstUs = 0, lastReport = now;
            backend.longestWaitUs = 0, backend.longestWaitCommand = -1;
        }
        xTaskDelayUntil(&wake, pdMS_TO_TICKS(kFrameMs));
    }
}

}  // namespace

bool uiDrawing() noexcept { return gDrawing.load(std::memory_order_relaxed); }

void setScreenTurned(bool turned) { gTurned.store(turned, std::memory_order_relaxed); }

bool startUi(const DisplayInfo& display, EspI2cBus& i2c, node::NodeHost& host, node::NodeController& controller) {
    if (!display.frameBuffer) return false;
    auto* t = new UiTask{display, &i2c, &host, &controller};
    if (xTaskCreatePinnedToCoreWithCaps(uiTaskMain, "ui", kStackBytes, t, kPriority, nullptr, kCore, MALLOC_CAP_SPIRAM) != pdPASS) {
        delete t;
        return false;
    }
    return true;
}

}  // namespace jamzero::esp
