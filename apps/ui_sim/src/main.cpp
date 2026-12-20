#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <unistd.h>

#include "jamzero/desktop/png_io.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/sim/live_pump.hpp"
#include "jamzero/sim/scenario.hpp"
#include "jamzero/sim/simulator.hpp"
#include "jamzero/ui/ui_view.hpp"
#include "sim_backend.hpp"

#ifdef JAMZERO_HAVE_WINDOW
#include "jamzero/desktop/window.hpp"
#include "jamzero/desktop/duplex_audio.hpp"
#include "sim_audio.hpp"
#endif

using namespace jamzero;

namespace {

void printUsage() {
    std::fprintf(stderr,
                 "usage: ui-sim [options]\n"
                 "  --scenario <file>    scenario with packaged nodes (default tests/scenarios/package-modes.json)\n"
                 "  --node <name>        node the touchscreen controls (default guitarist)\n"
                 "  --portrait           480x640 instead of 640x480\n"
                 "  --light              light theme\n"
                 "  --edit-in-place      save presets into the scenario's package folders (default: a temporary copy)\n"
                 "  --size <w>x<h>       a computer's window of this size, in points (the screens follow the window)\n"
                 "  --density <f>        with --size and --screenshot: pixels per point (default 1.0)\n"
                 "  --scale <f>          window scale (default 1.0)\n"
                 "  --input-wav <file>   the node's input is this WAV (48 kHz, looped) instead of the scenario's capture\n"
                 "real audio (window mode only; the audio device clock drives the node):\n"
                 "  --audio              play the node's output on the speakers\n"
                 "  --audio-in           also use a live capture device as the node's input (audio interface or microphone)\n"
                 "  --audio-peers        keep the other simulated nodes' own inputs (default with audio: they are silent, e.g. the bass sine)\n"
                 "  --audio-list         list the audio devices and exit\n"
                 "  --audio-out-device <name>, --audio-in-device <name>  pick devices by name (default: system defaults)\n"
                 "  --audio-in-channel <n>  first device channel used as the capture (default 0)\n"
                 "  --audio-buffer <frames> device buffer in frames (default 64)\n"
                 "  --audio-margin <frames> input ring margin above one block (default 0; raise it if the input crackles)\n"
                 "headless mode (no window, needs no display):\n"
                 "  --tap <widget>       touch a widget, repeatable (e.g. nav_presets, preset_row_1, preset_confirm, nav_player, track_row_0)\n"
                 "  --wait <ms>          let the node and the UI run, in order with the taps\n"
                 "  --screenshot <file>  write the final screen as PNG and exit\n"
                 "  --exit-after-ms <n>  close the window by itself (smoke tests)\n"
                 "window keys: S saves a screenshot\n");
}

// The simulated node and the UI advance together; one step is 10 ms of node time.
// With real audio the device callback runs the node, so the session only advances the UI.
struct Session {
    sim::Simulator& simulator;
    ui::UiView& view;
    bool runNode = true;

    void advance(uint32_t ms) {
        for (uint32_t done = 0; done < ms;) {
            const uint32_t step = std::min<uint32_t>(10, ms - done);
            if (runNode) simulator.runFor(step / 1000.0);
            view.update(step);
            done += step;
        }
    }

    bool tap(const std::string& widget) {
        int x = 0, y = 0, w = 0, h = 0;
        if (!view.widgetBounds(widget, x, y, w, h)) return false;
        view.setPointer(x + w / 2, y + h / 2, true);
        advance(60);
        view.setPointer(x + w / 2, y + h / 2, false);
        advance(60);
        return true;
    }
};

bool saveScreenshot(const ui::UiView& view, const std::string& path) {
    std::error_code ec;
    const std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);  // a fresh build has no output folder yet
    if (!desktop::writePng(path, view.pixels(), view.width(), view.height())) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        return false;
    }
    std::printf("screenshot written to %s\n", path.c_str());
    size_t total = 0, peak = 0;
    ui::UiView::poolUsage(total, peak);
    std::printf("LVGL pool: peak %zu of %zu KiB\n", peak / 1024, total / 1024);
    return true;
}

#ifdef JAMZERO_HAVE_WINDOW
// The window of the UI simulator; with real audio a level line every two seconds shows whether the capture and the output carry a signal
int runUiWindow(Session& session, ui::UiView& view, float scale, unsigned width, unsigned height, uint32_t exitAfterMs, sim::LivePump* pump) {
    desktop::WindowOptions options;
    options.title = "JamZero UI simulator";
    options.scale = scale;
    options.exitAfterMs = exitAfterMs;
    options.screenshotPrefix = "ui-sim";
    options.responsive = width > 0;
    if (options.responsive) options.width = width, options.height = height;
    auto lastLevels = std::chrono::steady_clock::now();
    return desktop::runWindow(view, options, [&](uint32_t dt) {
        // The node runs at the speed of the wall clock (or of the audio device when there is one)
        session.advance(dt);
        const auto now = std::chrono::steady_clock::now();
        if (pump && now - lastLevels >= std::chrono::seconds(2)) {
            lastLevels = now;
            const auto db = [](float peak) { return peak > 1e-6f ? 20.0f * std::log10(peak) : -120.0f; };
            if (pump->hasLiveInput()) std::printf("levels: input %.1f dBFS, ", static_cast<double>(db(pump->takeInputPeak())));
            else std::printf("levels: ");
            std::printf("output %.1f dBFS\n", static_cast<double>(db(pump->takeOutputPeak())));
            std::fflush(stdout);
        }
    });
}
#endif

}  // namespace

int main(int argc, char** argv) {
    std::string scenarioPath = "tests/scenarios/package-modes.json";
    std::string nodeName = "guitarist";
    std::string screenshot;
    // Taps and waits run in the order given
    struct Step {
        std::string widget;  // empty = wait
        uint32_t waitMs = 0;
    };
    std::vector<Step> taps;
    ui::UiConfig config;
    float scale = 1.0f;
    float density = 1.0f;
    unsigned windowWidth = 0, windowHeight = 0;
    uint32_t exitAfterMs = 0;
    bool editInPlace = false;
    std::string inputWav;
    bool audio = false;
    bool audioIn = false;
    bool audioList = false;
    bool audioPeers = false;
    uint32_t audioMargin = 0;
#ifdef JAMZERO_HAVE_WINDOW
    desktop::DuplexConfig audioConfig;
#endif

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", name);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--scenario") scenarioPath = next("--scenario");
        else if (arg == "--node") nodeName = next("--node");
        else if (arg == "--size") {
            const std::string size = next("--size");
            if (std::sscanf(size.c_str(), "%ux%u", &windowWidth, &windowHeight) != 2 || windowWidth < 320 || windowHeight < 240 || windowWidth > 8192 || windowHeight > 8192) {
                std::fprintf(stderr, "--size takes <width>x<height>\n");
                return 1;
            }
        }
        else if (arg == "--density") density = std::clamp(std::strtof(next("--density"), nullptr), 0.5f, 4.0f);
        else if (arg == "--portrait") config.width = 480, config.height = 640;
        else if (arg == "--edit-in-place") editInPlace = true;
        else if (arg == "--light") config.theme = ui::Theme::Light;
        else if (arg == "--scale") scale = std::strtof(next("--scale"), nullptr);
        else if (arg == "--input-wav") inputWav = next("--input-wav");
        else if (arg == "--audio") audio = true;
        else if (arg == "--audio-in") audio = audioIn = true;
        else if (arg == "--audio-list") audioList = true;
        else if (arg == "--audio-peers") audioPeers = true;
        else if (arg == "--audio-margin") audioMargin = static_cast<uint32_t>(std::strtoul(next("--audio-margin"), nullptr, 10));
#ifdef JAMZERO_HAVE_WINDOW
        else if (arg == "--audio-out-device") audioConfig.outputDevice = next("--audio-out-device");
        else if (arg == "--audio-in-device") audioConfig.inputDevice = next("--audio-in-device");
        else if (arg == "--audio-in-channel") audioConfig.inputChannel = static_cast<uint32_t>(std::strtoul(next("--audio-in-channel"), nullptr, 10));
        else if (arg == "--audio-buffer") audioConfig.periodFrames = static_cast<uint32_t>(std::strtoul(next("--audio-buffer"), nullptr, 10));
#else
        else if (arg == "--audio-out-device" || arg == "--audio-in-device" || arg == "--audio-in-channel" || arg == "--audio-buffer") next(arg.c_str());
#endif
        else if (arg == "--tap") taps.push_back({next("--tap"), 0});
        else if (arg == "--wait") taps.push_back({"", static_cast<uint32_t>(std::strtoul(next("--wait"), nullptr, 10))});
        else if (arg == "--screenshot") screenshot = next("--screenshot");
        else if (arg == "--exit-after-ms") exitAfterMs = static_cast<uint32_t>(std::strtoul(next("--exit-after-ms"), nullptr, 10));
        else if (arg == "--help" || arg == "-h") { printUsage(); return 0; }
        else { std::fprintf(stderr, "unknown option %s\n", arg.c_str()); printUsage(); return 2; }
    }

    if (audioList) {
#ifdef JAMZERO_HAVE_WINDOW
        std::vector<desktop::AudioDeviceInfo> ins, outs;
        std::string listError;
        if (!desktop::DuplexAudio::list(ins, outs, &listError)) {
            std::fprintf(stderr, "%s\n", listError.c_str());
            return 1;
        }
        std::puts("input devices:");
        for (const auto& d : ins) std::printf("  %s%s\n", d.name.c_str(), d.isDefault ? "  (default)" : "");
        std::puts("output devices:");
        for (const auto& d : outs) std::printf("  %s%s\n", d.name.c_str(), d.isDefault ? "  (default)" : "");
        return 0;
#else
        std::fprintf(stderr, "built without the window: no audio\n");
        return 1;
#endif
    }
    if (audio && (!screenshot.empty() || !taps.empty())) {
        std::fprintf(stderr, "--audio needs the window: it cannot be combined with --tap, --wait or --screenshot\n");
        return 2;
    }
#ifndef JAMZERO_HAVE_WINDOW
    if (audio) {
        std::fprintf(stderr, "built without the window: no audio\n");
        return 1;
    }
#endif

    sim::ScenarioSpec spec;
    std::string error;
    if (!sim::loadScenarioFile(scenarioPath, spec, &error)) {
        std::fprintf(stderr, "scenario: %s\n", error.c_str());
        return 1;
    }
    // The person at the touchscreen is the only one giving commands, and the node runs for the simulator's longest scenario (one hour)
    spec.commands.clear();
    spec.shieldEvents.clear();
    spec.durationSeconds = 3600.0;  // the longest duration the simulator accepts
    // The other nodes of the scenario play synthetic signals (the bass is a 110 Hz sine); with real audio they stay quiet
    if (audio && !audioPeers) {
        for (auto& node : spec.nodes) {
            if (node.name != nodeName) node.capture.type = "silence";
        }
    }
    if (!inputWav.empty()) {
        for (auto& node : spec.nodes) {
            if (node.name != nodeName) continue;
            node.capture.type = "wav";
            node.capture.wavPath = inputWav;
            node.capture.loop = true;
        }
    }

    // Saving a preset writes files: the session works on a copy so that the fixtures stay as they are
    const std::filesystem::path scratch = std::filesystem::temp_directory_path() / ("jamzero-ui-sim-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } cleanup{scratch};
    if (!editInPlace) {
        for (auto& node : spec.nodes) {
            if (node.packageDir.empty()) continue;
            const std::filesystem::path copy = scratch / node.name;
            std::error_code ec;
            std::filesystem::create_directories(copy, ec);
            std::filesystem::copy(node.packageDir, copy, std::filesystem::copy_options::recursive, ec);
            if (ec) {
                std::fprintf(stderr, "cannot copy the package %s: %s\n", node.packageDir.c_str(), ec.message().c_str());
                return 1;
            }
            node.packageDir = copy.string();
        }
    }

    bool known = false;
    for (const auto& n : spec.nodes) known = known || n.name == nodeName;
    if (!known) {
        std::fprintf(stderr, "no node named %s in %s\n", nodeName.c_str(), scenarioPath.c_str());
        return 1;
    }

    network::initAooRuntime(64u << 20);
    sim::Simulator simulator(spec);
    // The pump has to hook the node's audio in before the simulator is built
    std::unique_ptr<sim::LivePump> pump;
    if (audio) pump = std::make_unique<sim::LivePump>(simulator, nodeName, audioIn, audioMargin);
    if (!simulator.build(&error)) {
        std::fprintf(stderr, "simulator: %s\n", error.c_str());
        return 1;
    }

    std::string controlledPackage;
    for (const auto& n : spec.nodes) {
        if (n.name == nodeName) controlledPackage = n.packageDir;
    }
    uisim::SimBackend backend(simulator, nodeName, controlledPackage);
    ui::UiPresenter presenter(backend);
    config.scrollLists = windowWidth > 0;  // as in the real window of a computer
    ui::UiView view(presenter, config);
    Session session{simulator, view};

    const bool headless = !screenshot.empty() || !taps.empty();
    if (headless) {
        if (windowWidth > 0) {
            view.resize(static_cast<uint32_t>(std::lround(static_cast<float>(windowWidth) * density)),
                        static_cast<uint32_t>(std::lround(static_cast<float>(windowHeight) * density)), density);
        }
        session.advance(1500);  // lets the node connect to its peers
        for (const auto& step : taps) {
            if (step.widget.empty()) {
                session.advance(step.waitMs);
            } else if (!session.tap(step.widget)) {
                std::fprintf(stderr, "no widget named %s on the current screen\n", step.widget.c_str());
                return 1;
            }
        }
        session.advance(300);
        if (!screenshot.empty() && !saveScreenshot(view, screenshot)) return 1;
        const auto state = simulator.node(nodeName).device().snapshot();
        std::printf("node %s: mode %s, preset %d, room %d, volume %.0f dB%s\n", nodeName.c_str(), domain::deviceModeName(state->mode),
                    state->presetIndex, state->roomIndex, static_cast<double>(state->volumeDb), state->muted ? " (muted)" : "");
        if (!state->tracks.empty()) {
            std::printf("player: %s, track %d, %u ms of %u ms\n", domain::playbackStateName(state->player.state), state->player.trackIndex,
                        state->player.positionMs, state->player.durationMs);
        }
        return 0;
    }

#ifdef JAMZERO_HAVE_WINDOW
    if (!pump) return runUiWindow(session, view, scale, windowWidth, windowHeight, exitAfterMs, nullptr);

    // Real audio: let the node connect to its peers at once, then hand the clock to the audio device
    simulator.runFor(1.5);
    pump->resetCounters();
    session.runNode = false;
    uisim::SimAudio simAudio(*pump);
    if (!simAudio.open(audioConfig, &error) || !simAudio.start(&error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    std::fputs(simAudio.describe().c_str(), stdout);
    const int rc = runUiWindow(session, view, scale, windowWidth, windowHeight, exitAfterMs, pump.get());
    simAudio.stop();
    const sim::LivePumpStats stats = pump->stats();
    const desktop::LiveInputStats in = pump->inputStats();
    std::printf("audio: %llu callbacks, %llu late (mean %.0f us, worst %.0f us), %llu frames starved, input: %llu underruns, %llu frames dropped\n",
                static_cast<unsigned long long>(stats.callbacks), static_cast<unsigned long long>(stats.lateCallbacks), stats.meanMicros, stats.worstMicros,
                static_cast<unsigned long long>(stats.starvedFrames), static_cast<unsigned long long>(in.underruns),
                static_cast<unsigned long long>(in.droppedFrames));
    return rc;
#else
    (void)scale;
    (void)exitAfterMs;
    std::fprintf(stderr, "built without the window: use --screenshot and --tap for headless runs\n");
    return 1;
#endif
}
