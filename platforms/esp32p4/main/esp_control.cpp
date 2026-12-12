#include "esp_control.hpp"

#include <cstdio>
#include <memory>
#include <vector>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_heap_caps.h"
#include "esp_pthread.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jamzero/control/tcp_server.hpp"

namespace jamzero::esp {

namespace {

constexpr int kCore = 0;              // the control core
constexpr UBaseType_t kPriority = 4;  // under the control task (5) and the player (8)
constexpr uart_port_t kUart = UART_NUM_0;
// Commands run on the control task (esp_commands.hpp): these threads only read lines and write JSON (ASSUMED enough: the high
// water is printed in the live status)
constexpr uint32_t kStackBytes = 16384;

struct Serial {
    control::Api* api = nullptr;
    control::SessionConfig config;
    control::AuthGuard guard;
};

double secondsNow() { return esp_timer_get_time() / 1e6; }

void serialTaskMain(void* arg) {
    auto* s = static_cast<Serial*>(arg);
    control::Session session(*s->api, s->config, s->guard, 0x7F000001u);  // the cable: local, like loopback
    control::LineReader reader;
    std::vector<std::string> lines, out;
    char buf[256];
    for (;;) {
        const int n = uart_read_bytes(kUart, buf, sizeof(buf), pdMS_TO_TICKS(20));
        const double now = secondsNow();
        lines.clear();
        out.clear();
        if (n > 0 && !reader.feed(buf, static_cast<size_t>(n), lines)) reader = control::LineReader();  // an oversized line: start over
        if (!lines.empty()) session.handle(lines, out, now);
        session.poll(out, now);
        for (std::string& line : out) {
            line += '\n';
            // One driver call holds the UART for the whole line, so a log line of another task cannot cut it (stdio would split
            // a long line into several writes)
            uart_write_bytes(kUart, line.data(), line.size());
        }
    }
}

}  // namespace

void startSerialControl(control::Api& api, const control::SessionConfig& config) {
    // printf keeps working through the driver; a client reads both and keeps the JSON lines
    std::fflush(stdout);
    uart_driver_install(kUart, 2048, 8192, 0, nullptr, 0);
    uart_vfs_dev_use_driver(kUart);
    auto* s = new Serial;
    s->api = &api;
    s->config = config;
    // Its stack is in PSRAM, as ctl-tcp's: it only reads the UART and writes JSON, never the flash
    if (xTaskCreatePinnedToCoreWithCaps(serialTaskMain, "ctl-serial", kStackBytes, s, kPriority, nullptr, kCore, MALLOC_CAP_SPIRAM) != pdPASS) {
        std::printf("  control: could not start the serial task\n");
    }
}

namespace {
control::ControlServer* gTcpServer = nullptr;
}

control::ControlServer::LoopStats tcpControlStats() { return gTcpServer ? gTcpServer->loopStats() : control::ControlServer::LoopStats{}; }

bool startTcpControl(control::Api& api, const control::SessionConfig& config, uint16_t port, std::string* error) {
    // ESP-IDF's default std::thread stack is 3 KB
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.stack_size = kStackBytes;
    // Started once the network is up, when internal RAM may be too fragmented for 16 KB; it only reads and writes sockets (commands
    // run on the control task), never the flash, so its stack is in PSRAM
    cfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    cfg.prio = kPriority;
    cfg.pin_to_core = kCore;
    cfg.thread_name = "ctl-tcp";
    esp_pthread_set_cfg(&cfg);
    static control::ControlServer* server = nullptr;
    if (server) return true;
    auto* candidate = new control::ControlServer(api, config);
    if (!candidate->start(port, error)) {
        delete candidate;
        return false;
    }
    server = candidate;
    gTcpServer = candidate;
    return true;
}

}  // namespace jamzero::esp
