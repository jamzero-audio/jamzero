// The pedal's own screens (libs/ui, LVGL) in a web page, drawn into a canvas by the TypeScript package.
//
// The UI waits for each command's status, which an AudioWorklet cannot give in time: the page runs a replica of the node (same
// package, no audio) whose controller executes every command first, then hands it over, by identifier, to the node that plays
// (jz_ui_take_commands). The replica is the controller of record; what only the playing node knows (the tuner's note, the
// player's position, the recorder, the health) comes back from it as protocol notifications (jz_ui_feed).

#include <emscripten/emscripten.h>

#include "jamzero/control/codec.hpp"
#include "jamzero/ui/backend.hpp"
#include "jamzero/ui/presenter.hpp"
#include "jamzero/ui/ui_view.hpp"
#include "web_node.hpp"

namespace jamzero::web {

namespace {

bool accepted(domain::CommandStatus s) { return s == domain::CommandStatus::Ok || s == domain::CommandStatus::Clamped; }

// The replica's state with what the playing node reports
class WebUiBackend final : public ui::IUiBackend {
public:
    explicit WebUiBackend(WebNode& node) : node_(node) {}

    std::shared_ptr<const domain::DeviceState> state() override {
        auto base = node_.target->state();
        if (!tuner_.is_object() && !player_.is_object()) return base;
        if (merged_ && base->revision == mergedRevision_ && generation_ == mergedGeneration_) return merged_;
        auto copy = std::make_shared<domain::DeviceState>(*base);
        if (tuner_.is_object() && copy->tuner.available) control::decodeTuner(tuner_, copy->tuner);
        if (player_.is_object()) control::decodePlayer(player_, *copy);
        merged_ = copy;
        mergedRevision_ = base->revision;
        mergedGeneration_ = generation_;
        return merged_;
    }

    domain::DeviceCapabilities capabilities() override { return node_.target->capabilities(); }

    ui::HealthInfo health() override {
        ui::HealthInfo h;
        h.available = health_.available;
        h.deadlineMisses = health_.deadlineMisses;
        h.blocksDropped = health_.blocksDropped;
        h.packetLossPercent = health_.packetLossPercent;
        h.activePeers = health_.activePeers;
        h.activeStreams = health_.activeStreams;
        return h;
    }

    ui::DeviceInfo info() override {
        ui::DeviceInfo i;
        i.firmwareVersion = JAMZERO_VERSION " (web)";
        i.hardware = "Web browser";
        i.sampleRate = node_.sampleRate;
        i.blockFrames = node_.blockFrames;
        return i;
    }

    // Runs on the replica, then queues the same command by identifier for the playing node
    domain::CommandStatus submit(const domain::Command& command) override {
        std::string method;
        control::Json params;
        const bool encoded = control::encodeCommand(*node_.target->state(), command, method, params);  // rows of the state before it
        const domain::CommandStatus status = node_.controller->submit(command);
        if (accepted(status) && encoded) {
            outbox_ += control::Json{{"jsonrpc", "2.0"}, {"id", "ui" + std::to_string(++sent_)}, {"method", method}, {"params", params}}.dump();
            outbox_ += '\n';
        }
        return status;
    }

    // The protocol notifications of the playing node (tuner, player, health; the others are ignored)
    void feed(const std::string& line) {
        const control::Json m = control::Json::parse(line, nullptr, false);
        if (!m.is_object() || !m.contains("method") || !m["method"].is_string() || !m.contains("params")) return;
        const std::string method = m["method"].get<std::string>();
        if (method == "tuner") tuner_ = m["params"];
        else if (method == "player") player_ = m["params"];
        else if (method == "health") control::decodeHealth(m["params"], health_);
        else return;
        ++generation_;
    }

    std::string takeOutbox() {
        std::string out;
        out.swap(outbox_);
        return out;
    }

private:
    WebNode& node_;
    control::Json tuner_, player_;
    control::Health health_;
    uint64_t generation_ = 0;
    std::shared_ptr<const domain::DeviceState> merged_;
    uint64_t mergedRevision_ = 0, mergedGeneration_ = 0;
    std::string outbox_;
    uint64_t sent_ = 0;
};

}  // namespace

struct WebUi {
    WebUi(WebNode& replica, ui::UiConfig config) : node(replica), backend(replica), presenter(backend), view(presenter, config) {
        rgba.resize(static_cast<size_t>(view.width()) * view.height() * 4, 0);
    }
    WebNode& node;
    WebUiBackend backend;
    ui::UiPresenter presenter;
    ui::UiView view;
    std::vector<uint8_t> rgba;  // the screen for a canvas's ImageData
    std::string taken;          // the last commands handed over
    uint32_t sinceCollect = 0;  // ms since the replica last released old graphs
};

}  // namespace jamzero::web

using jamzero::web::WebNode;
using jamzero::web::WebUi;

extern "C" {

// The UI of a started replica node; theme 0 dark, 1 light. Null on failure.
EMSCRIPTEN_KEEPALIVE WebUi* jz_ui_create(WebNode* replica, uint32_t width, uint32_t height, int theme, int scrollLists) {
    if (!replica || !replica->controller) return nullptr;
    try {
        jamzero::ui::UiConfig config;
        config.width = width;
        config.height = height;
        config.theme = theme ? jamzero::ui::Theme::Light : jamzero::ui::Theme::Dark;
        config.scrollLists = scrollLists != 0;
        return new WebUi(*replica, config);
    } catch (...) {
        return nullptr;
    }
}

EMSCRIPTEN_KEEPALIVE void jz_ui_destroy(WebUi* ui) { delete ui; }
EMSCRIPTEN_KEEPALIVE uint32_t jz_ui_width(WebUi* ui) { return ui ? ui->view.width() : 0; }
EMSCRIPTEN_KEEPALIVE uint32_t jz_ui_height(WebUi* ui) { return ui ? ui->view.height() : 0; }

// Shows the chain of effects instead of the home screen
EMSCRIPTEN_KEEPALIVE void jz_ui_show_effects(WebUi* ui) {
    if (ui) ui->presenter.showScreen(jamzero::ui::Screen::Effects);
}

// Lays the screens out again for this size in pixels, at `density` pixels per unit; 0 on failure
EMSCRIPTEN_KEEPALIVE int jz_ui_resize(WebUi* ui, uint32_t width, uint32_t height, float density) {
    if (!ui || width == 0 || height == 0 || !(density > 0.0f)) return 0;
    try {
        ui->view.resize(width, height, density);
        ui->rgba.assign(static_cast<size_t>(ui->view.width()) * ui->view.height() * 4, 0);
        ui->view.invalidateAll();
        return 1;
    } catch (...) {
        return 0;
    }
}

// Scrolls what is under this position by `dy` pixels, positive towards its top
EMSCRIPTEN_KEEPALIVE void jz_ui_scroll(WebUi* ui, int x, int y, float dy) {
    if (ui) ui->view.scroll(x, y, dy);
}

// The pointer in screen pixels and whether it is pressed
EMSCRIPTEN_KEEPALIVE void jz_ui_pointer(WebUi* ui, int x, int y, int pressed) {
    if (ui) ui->view.setPointer(x, y, pressed != 0);
}

// Advances the UI by elapsedMs, handles the pointer and draws; 1 when the pixels changed (read them with jz_ui_pixels)
EMSCRIPTEN_KEEPALIVE int jz_ui_update(WebUi* ui, uint32_t elapsedMs) {
    if (!ui) return 0;
    try {
        ui->sinceCollect += elapsedMs;
        if (ui->sinceCollect >= 1000) {
            ui->sinceCollect = 0;
            ui->node.host->collectRetired();  // the replica never plays: its old graphs can go at once
        }
        if (!ui->view.update(elapsedMs)) return 0;
        const uint32_t* argb = ui->view.pixels();
        const size_t n = static_cast<size_t>(ui->view.width()) * ui->view.height();
        uint8_t* out = ui->rgba.data();
        for (size_t i = 0; i < n; ++i) {
            const uint32_t p = argb[i];
            out[i * 4 + 0] = static_cast<uint8_t>(p >> 16);
            out[i * 4 + 1] = static_cast<uint8_t>(p >> 8);
            out[i * 4 + 2] = static_cast<uint8_t>(p);
            out[i * 4 + 3] = 255;
        }
        return 1;
    } catch (...) {
        return 0;
    }
}

// width * height RGBA pixels
EMSCRIPTEN_KEEPALIVE const uint8_t* jz_ui_pixels(WebUi* ui) { return ui ? ui->rgba.data() : nullptr; }

// Notifications of the playing node, one per line
EMSCRIPTEN_KEEPALIVE void jz_ui_feed(WebUi* ui, const char* lines) {
    if (!ui || !lines) return;
    try {
        std::string all(lines);
        size_t start = 0;
        while (start < all.size()) {
            size_t end = all.find('\n', start);
            if (end == std::string::npos) end = all.size();
            if (end > start) ui->backend.feed(all.substr(start, end - start));
            start = end + 1;
        }
    } catch (...) {
    }
}

// The commands the screen ran on the replica since the last call, as JSON-RPC lines for the playing node
EMSCRIPTEN_KEEPALIVE const char* jz_ui_take_commands(WebUi* ui) {
    if (!ui) return "";
    ui->taken = ui->backend.takeOutbox();
    return ui->taken.c_str();
}

}  // extern "C"
