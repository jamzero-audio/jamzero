#include "plugin.hpp"

#include <clap/clap.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "jamzero/config/authoring.hpp"
#include "jamzero/config/documents.hpp"
#include "jamzero/desktop/desktop_backend.hpp"
#include "jamzero/desktop/desktop_node.hpp"
#include "jamzero/desktop/user_package.hpp"
#include "jamzero/desktop/window.hpp"
#include "jamzero/ui/presenter.hpp"
#include "jamzero/ui/ui_view.hpp"

#if defined(__APPLE__)
#include <os/log.h>
#endif

namespace jamzero::plugin {

namespace {

// What went wrong, where the user can find it: the system log on macOS (a host's stderr goes nowhere), stderr elsewhere
void report(const std::string& text) {
#if defined(__APPLE__)
    static os_log_t log = os_log_create("org.jamzero.jamzero", "plugin");
    os_log_error(log, "JamZero: %{public}s", text.c_str());
#endif
    std::fprintf(stderr, "JamZero: %s\n", text.c_str());
}

constexpr uint32_t kUiWidth = 640;  // the panel; the host may resize the view, which keeps this aspect ratio
constexpr uint32_t kUiHeight = 480;
constexpr const char* kStateFormat = "jamzero-plugin";
constexpr int kStateVersion = 1;

const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_DISTORTION, CLAP_PLUGIN_FEATURE_STEREO, nullptr};

const clap_plugin_descriptor_t kDescriptor = {
    CLAP_VERSION_INIT, kPluginId, "JamZero", "JamZero", "", "", "", JAMZERO_VERSION,
    "Guitar amp models, cabinets and effects of the JamZero pedal", kFeatures};

#if defined(__APPLE__)
constexpr const char* kWindowApi = CLAP_WINDOW_API_COCOA;
#elif defined(_WIN32)
constexpr const char* kWindowApi = CLAP_WINDOW_API_WIN32;
#else
constexpr const char* kWindowApi = CLAP_WINDOW_API_X11;
#endif

// The editor of one instance: presenter, LVGL view and the child view in the host's window
struct Editor {
    std::unique_ptr<desktop::DesktopBackend> backend;
    std::unique_ptr<ui::UiPresenter> presenter;
    std::unique_ptr<ui::UiView> view;
    std::unique_ptr<desktop::EmbeddedView> embedded;
};

class Plugin {
public:
    explicit Plugin(const clap_host_t* host) : host_(host) {
        clap_.desc = &kDescriptor;
        clap_.plugin_data = this;
        clap_.init = [](const clap_plugin_t* p) { return self(p).init(); };
        clap_.destroy = [](const clap_plugin_t* p) { delete &self(p); };
        clap_.activate = [](const clap_plugin_t* p, double rate, uint32_t minFrames, uint32_t maxFrames) {
            return self(p).activate(rate, minFrames, maxFrames);
        };
        clap_.deactivate = [](const clap_plugin_t* p) { self(p).active_ = false; };
        clap_.start_processing = [](const clap_plugin_t*) { return true; };
        clap_.stop_processing = [](const clap_plugin_t*) {};
        clap_.reset = [](const clap_plugin_t*) {};
        clap_.process = [](const clap_plugin_t* p, const clap_process_t* process) { return self(p).process(process); };
        clap_.get_extension = [](const clap_plugin_t* p, const char* id) { return self(p).extension(id); };
        clap_.on_main_thread = [](const clap_plugin_t*) {};
    }

    ~Plugin() {
        editor_.reset();  // the view goes before the node it shows
        if (node_) node_->stop();
    }

    const clap_plugin_t* clap() const { return &clap_; }

    static Plugin& self(const clap_plugin_t* p) { return *static_cast<Plugin*>(p->plugin_data); }

    // --- Life cycle (main thread) ---

    bool init() {
        const char* env = std::getenv(kPluginPackageEnv);
        packageDir_ = env && *env ? env : desktop::defaultUserPackageDir();
        std::string err;
        if (!desktop::ensureUserPackage(packageDir_, &err)) {
            report(err);
            return true;  // passes the sound through, without a UI
        }
        desktop::DesktopNodeConfig config;
        config.packageDir = packageDir_;
        config.factoryAmps = !(env && *env);
        config.network = false;        // no room in a plugin yet, and no UDP port to share between instances
        config.fixedLatency = true;    // the delay is reported once to the host
        config.forceGuitarMode = true;
        config.inputChannels = 1;
        node_ = std::make_unique<desktop::DesktopNode>(config);
        if (!node_->start(&err)) {
            report("package " + packageDir_ + ": " + err);
            node_.reset();
        }
        return true;
    }

    bool activate(double rate, uint32_t, uint32_t maxFrames) {
        hostRate_ = static_cast<uint32_t>(std::lround(rate));
        mono_.assign(maxFrames, 0.0f);
        stereo_.assign(static_cast<size_t>(maxFrames) * 2, 0.0f);
        latency_ = 0;
        passThrough_ = false;
        if (node_) {
            std::string err;
            if (!node_->setDeviceRate(hostRate_, &err)) {
                // A rate the converter does not take (under 8 kHz, over 384 kHz, an odd ratio): the guitar goes through untouched
                report(err + "; passing the sound through");
                passThrough_ = true;
                active_ = true;
                return true;
            }
            // The bridge's slack at the node rate plus the converters, in host frames
            const double seconds = node_->conversionLatencySeconds() + static_cast<double>(node_->bridgeLatencyFrames()) / node_->sampleRate();
            latency_ = static_cast<uint32_t>(std::lround(seconds * hostRate_));
        }
        active_ = true;
        return true;
    }

    // --- Audio thread ---

    clap_process_status process(const clap_process_t* p) {
        const uint32_t frames = p->frames_count;
        if (p->audio_outputs_count == 0 || frames == 0) return CLAP_PROCESS_CONTINUE;
        const clap_audio_buffer_t& out = p->audio_outputs[0];
        const clap_audio_buffer_t* in = p->audio_inputs_count > 0 ? &p->audio_inputs[0] : nullptr;
        const bool haveInput = in && in->channel_count > 0 && in->data32;

        // The guitar is mono: the mean of a stereo input
        if (frames > mono_.size()) return CLAP_PROCESS_ERROR;
        for (uint32_t i = 0; i < frames; ++i) {
            float v = 0.0f;
            if (haveInput) {
                v = in->data32[0][i];
                if (in->channel_count > 1) v = 0.5f * (v + in->data32[1][i]);
            }
            mono_[i] = v;
        }
        if (!node_ || passThrough_) {
            for (uint32_t c = 0; c < out.channel_count; ++c) std::memcpy(out.data32[c], mono_.data(), frames * sizeof(float));
            return CLAP_PROCESS_CONTINUE;
        }
        node_->process(mono_.data(), 1, 0, stereo_.data(), frames);
        for (uint32_t c = 0; c < out.channel_count; ++c) {
            const uint32_t from = std::min<uint32_t>(c, 1);
            for (uint32_t i = 0; i < frames; ++i) out.data32[c][i] = stereo_[static_cast<size_t>(i) * 2 + from];
        }
        return CLAP_PROCESS_CONTINUE;
    }

    // --- Extensions ---

    const void* extension(const char* id);







    // The active preset, its unsaved edits and the levels, as JSON
    bool saveState(const clap_ostream_t* stream) {
        nlohmann::json j;
        j["format"] = kStateFormat;
        j["version"] = kStateVersion;
        j["package"] = packageDir_;
        if (node_) {
            const auto state = node_->host().current()->node->device().snapshot();
            if (state->presetIndex >= 0 && static_cast<size_t>(state->presetIndex) < state->presets.size()) {
                j["preset"] = state->presets[static_cast<size_t>(state->presetIndex)].id;
            }
            j["volume_db"] = state->volumeDb;
            j["input_gain_db"] = state->inputGainDb;
            config::PresetDoc edited;
            if (state->presetModified && node_->controller().editedPreset(edited)) j["edits"] = config::serializePreset(edited);
        }
        const std::string text = j.dump();
        for (size_t done = 0; done < text.size();) {
            const int64_t n = stream->write(stream, text.data() + done, text.size() - done);
            if (n <= 0) return false;
            done += static_cast<size_t>(n);
        }
        return true;
    }

    bool loadState(const clap_istream_t* stream) {
        std::string text;
        char buffer[4096];
        for (;;) {
            const int64_t n = stream->read(stream, buffer, sizeof(buffer));
            if (n < 0) return false;
            if (n == 0) break;
            text.append(buffer, static_cast<size_t>(n));
            if (text.size() > 4u << 20) return false;
        }
        const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
        if (!j.is_object() || j.value("format", "") != kStateFormat || j.value("version", 0) != kStateVersion) return false;
        if (!node_) return true;
        node::NodeController& controller = node_->controller();
        const auto state = node_->host().current()->node->device().snapshot();
        // A preset that no longer exists keeps the current one; the levels come back either way
        const std::string id = j.value("preset", "");
        for (size_t i = 0; i < state->presets.size(); ++i) {
            if (state->presets[i].id != id) continue;
            if (static_cast<int32_t>(i) != state->presetIndex || state->presetModified) controller.submit(domain::Command::selectPreset(static_cast<int32_t>(i)));
            if (j.contains("edits") && j["edits"].is_string()) {
                config::PresetDoc doc;
                std::string err;
                const std::string edits = j["edits"].get<std::string>();
                if (!config::parsePreset(edits, config::PackageLimits{}, doc, &err) || !controller.restoreEditedPreset(doc, &err)) {
                    report("the edits saved with the project cannot be restored: " + err);
                }
            }
        }
        if (j.contains("volume_db") && j["volume_db"].is_number()) controller.submit(domain::Command::setVolume(j["volume_db"].get<float>()));
        if (j.contains("input_gain_db") && j["input_gain_db"].is_number()) controller.submit(domain::Command::setGain(j["input_gain_db"].get<float>()));
        return true;
    }

    // --- Editor (main thread) ---



    bool createEditor(const char* api, bool floating) {
        if (floating || std::strcmp(api, kWindowApi) != 0 || !node_) return false;
        width_ = static_cast<uint32_t>(std::lround(kUiWidth * scale_));
        height_ = static_cast<uint32_t>(std::lround(kUiHeight * scale_));
        auto e = std::make_unique<Editor>();
        e->backend = std::make_unique<desktop::DesktopBackend>(*node_, "Plugin (no network)", "Desktop plugin");
        e->presenter = std::make_unique<ui::UiPresenter>(*e->backend);
        ui::UiConfig config;
        config.realTimeClock = true;  // several editors may be open at once
        e->view = std::make_unique<ui::UiView>(*e->presenter, config);
        ui::UiView* view = e->view.get();
        e->embedded = std::make_unique<desktop::EmbeddedView>(*view, [view](uint32_t dt) { view->update(dt); });
        editor_ = std::move(e);
        return true;
    }

    bool attachEditor(const clap_window_t* window) {
        if (!editor_ || !window || std::strcmp(window->api, kWindowApi) != 0) return false;
        std::string err;
        if (!editor_->embedded->attach(window->ptr, width_, height_, &err)) {
            report(err);
            return false;
        }
        return true;
    }

    clap_plugin_t clap_{};
    const clap_host_t* host_;
    std::string packageDir_;
    std::unique_ptr<desktop::DesktopNode> node_;
    std::unique_ptr<Editor> editor_;
    bool active_ = false;
    bool passThrough_ = false;  // the host runs at a rate the node cannot convert
    uint32_t hostRate_ = 48000;
    uint32_t latency_ = 0;
    std::vector<float> mono_;    // the guitar, one block of the host
    std::vector<float> stereo_;  // what the node plays, interleaved
    double scale_ = 1.0;
    uint32_t width_ = kUiWidth;
    uint32_t height_ = kUiHeight;
};

const clap_plugin_audio_ports_t kAudioPorts = {
    [](const clap_plugin_t*, bool) -> uint32_t { return 1; },
    [](const clap_plugin_t*, uint32_t index, bool input, clap_audio_port_info_t* info) {
        if (index != 0) return false;
        info->id = 0;
        std::snprintf(info->name, sizeof(info->name), "%s", input ? "Guitar" : "Output");
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->port_type = CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }};
const clap_plugin_latency_t kLatency = {[](const clap_plugin_t* p) -> uint32_t { return Plugin::self(p).latency_; }};
const clap_plugin_state_t kState = {
    [](const clap_plugin_t* p, const clap_ostream_t* stream) { return Plugin::self(p).saveState(stream); },
    [](const clap_plugin_t* p, const clap_istream_t* stream) { return Plugin::self(p).loadState(stream); }};
const clap_plugin_gui_t kGui = {
    [](const clap_plugin_t*, const char* api, bool floating) { return !floating && std::strcmp(api, kWindowApi) == 0; },
    [](const clap_plugin_t*, const char** api, bool* floating) {
        *api = kWindowApi;
        *floating = false;
        return true;
    },
    [](const clap_plugin_t* p, const char* api, bool floating) { return Plugin::self(p).createEditor(api, floating); },
    [](const clap_plugin_t* p) { Plugin::self(p).editor_.reset(); },
    [](const clap_plugin_t* p, double scale) {
        // Windows gives physical sizes and a scale; macOS gives points and never calls this
        Plugin::self(p).scale_ = std::clamp(scale, 0.5, 4.0);
        return true;
    },
    [](const clap_plugin_t* p, uint32_t* w, uint32_t* h) {
        *w = Plugin::self(p).width_;
        *h = Plugin::self(p).height_;
        return true;
    },
    [](const clap_plugin_t*) { return true; },
    [](const clap_plugin_t*, clap_gui_resize_hints_t* hints) {
        hints->can_resize_horizontally = true;
        hints->can_resize_vertically = true;
        hints->preserve_aspect_ratio = true;
        hints->aspect_ratio_width = kUiWidth;
        hints->aspect_ratio_height = kUiHeight;
        return true;
    },
    [](const clap_plugin_t*, uint32_t* w, uint32_t* h) {
        // The panel's aspect ratio, at least half its size
        const uint32_t width = std::max(*w, kUiWidth / 2);
        *w = width;
        *h = width * kUiHeight / kUiWidth;
        return true;
    },
    [](const clap_plugin_t* p, uint32_t w, uint32_t h) {
        Plugin& s = Plugin::self(p);
        s.width_ = w;
        s.height_ = h;
        if (s.editor_) s.editor_->embedded->setSize(w, h);
        return true;
    },
    [](const clap_plugin_t* p, const clap_window_t* window) { return Plugin::self(p).attachEditor(window); },
    [](const clap_plugin_t*, const clap_window_t*) { return false; },
    [](const clap_plugin_t*, const char*) {},
    [](const clap_plugin_t* p) {
        if (Plugin::self(p).editor_) Plugin::self(p).editor_->embedded->setVisible(true);
        return true;
    },
    [](const clap_plugin_t* p) {
        if (Plugin::self(p).editor_) Plugin::self(p).editor_->embedded->setVisible(false);
        return true;
    }};

const void* Plugin::extension(const char* id) {
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &kAudioPorts;
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) return &kLatency;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &kState;
    if (std::strcmp(id, CLAP_EXT_GUI) == 0) return &kGui;
    return nullptr;
}

const clap_plugin_factory_t kFactory = {
    [](const clap_plugin_factory_t*) -> uint32_t { return 1; },
    [](const clap_plugin_factory_t*, uint32_t index) -> const clap_plugin_descriptor_t* { return index == 0 ? &kDescriptor : nullptr; },
    [](const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t* {
        if (!clap_version_is_compatible(host->clap_version) || std::strcmp(id, kPluginId) != 0) return nullptr;
        return (new Plugin(host))->clap();
    }};

}  // namespace

}  // namespace jamzero::plugin

bool jamzeroClapInit(const char*) { return true; }

void jamzeroClapDeinit() {}

const void* jamzeroClapGetFactory(const char* factoryId) {
    return std::strcmp(factoryId, CLAP_PLUGIN_FACTORY_ID) == 0 ? &jamzero::plugin::kFactory : nullptr;
}
