// Standalone desktop node: the firmware's node runtime on a real audio device, a real UDP socket and a real clock.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include "jamzero/desktop/audio_session.hpp"
#include "jamzero/desktop/desktop_node.hpp"
#include "jamzero/desktop/duplex_audio.hpp"
#include "jamzero/desktop/user_package.hpp"

#if defined(_WIN32)
#include "jamzero/windows_api.hpp"
#endif

#ifdef JAMZERO_DESKTOP_CONTROL
#include "jamzero/control/tcp_server.hpp"
#include "jamzero/desktop/mcp.hpp"
#include "jamzero/desktop/remote_backend.hpp"
#endif

#ifdef JAMZERO_DESKTOP_WINDOW
#include "jamzero/desktop/window.hpp"
#include "jamzero/ui/ui_view.hpp"
#include "jamzero/desktop/desktop_backend.hpp"
#endif

using namespace jamzero;

namespace {

std::atomic<bool> gStop{false};

void printUsage() {
    std::fprintf(stderr,
                 "usage: jamzero [--package <dir>] [options]\n"
                 "  --package <dir>        the node's package (config.json, presets, models, tracks); presets are saved in it\n"
                 "                         (default: ~/Library/Application Support/JamZero, created on the first run;\n"
                 "                         Windows: %%APPDATA%%\\JamZero, where the settings files below go too)\n"
                 "  --port <n>             UDP port of the AoO socket (default 9000; the peers' configuration points at it)\n"
                 "  --room-server <host[:port]>  where rooms also meet across networks (default relay.jamzero.audio:7078;\n"
                 "                         \"\" = local network only; a package's aoo.server wins)\n"
                 "  --settings <file>      last mode, preset and room (default: ~/.config/jamzero/<package folder>.settings)\n"
                 "  --list-devices         list the audio devices and exit\n"
                 "  --input-device <name>  capture device, name or part of it (default: system default)\n"
                 "  --output-device <name> playback device (default: system default)\n"
                 "  --input-channel <n>    first device channel used as the capture (default 0)\n"
                 "  --input-channels <n>   channels the node reads (default 1)\n"
                 "  --no-input             playback only: the capture is silence\n"
                 "  --audio-settings <file> devices chosen on the screen (default: ~/.config/jamzero/audio-devices.settings);\n"
                 "                         the device options above win over it\n"
                 "  --no-audio             no audio device at all (network and UI only)\n"
                 "  --buffer <frames>      device buffer (default: the package's block size)\n"
                 "  --device-rate <hz>     ask the device for this rate (default: its own rate; the node converts to and from the package rate)\n"
                 "  --margin <frames>      extra capture frames kept against device jitter (default 0)\n"
                 "  --control-port <n>     TCP port of the remote control (default: the package's control.port, 9001; 0 = none)\n"
                 "  --mcp-port <n>         port of the MCP server for AI assistants on this computer (default 9002; 0 = none)\n"
                 "  --remote <host[:port]> no node here: the window drives the node at that address (a pedal on the network),\n"
                 "                         or on a serial device (/dev/cu.usbmodem...: a board on its USB cable, 921600 baud)\n"
                 "  --password <text>      with --remote, when that node asks for one\n"
                 "  --headless             no window: run until Ctrl-C (or --exit-after-ms)\n"
                 "  --no-update-check      do not look for a later version at start (Settings still can)\n"
                 "  --portrait --light --scale <f>   window layout\n"
                 "  --exit-after-ms <n>    stop by itself (smoke tests)\n");
}

#if defined(_WIN32)
// The program has no console of its own (a double click must not open one): its messages go to the one it was started from
void useParentConsole() {
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out && out != INVALID_HANDLE_VALUE) return;  // redirected to a file or a pipe
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    std::FILE* ignored = nullptr;
    freopen_s(&ignored, "CONOUT$", "w", stdout);
    freopen_s(&ignored, "CONOUT$", "w", stderr);
}
#endif

// Says why the program stops; `box`: also in a message box on Windows, where nobody may see the console
void reportFailure(const std::string& why, bool box) {
    std::fprintf(stderr, "%s\n", why.c_str());
#if defined(_WIN32)
    if (box) MessageBoxA(nullptr, why.c_str(), "JamZero", MB_OK | MB_ICONERROR);
#else
    (void)box;
#endif
}

// ~/.config/jamzero/<package folder>.settings (Windows: %APPDATA%\JamZero)
std::string defaultSettingsPath(const std::string& packageDir) {
    namespace fs = std::filesystem;
#if defined(_WIN32)
    const char* appData = std::getenv("APPDATA");
    if (!appData) return {};
    const fs::path dir = fs::path(appData) / "JamZero";
#else
    const char* home = std::getenv("HOME");
    if (!home) return {};
    const fs::path dir = fs::path(home) / ".config" / "jamzero";
#endif
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::string name = fs::path(packageDir).lexically_normal().filename().string();
    if (name.empty() || name == ".") name = fs::path(packageDir).parent_path().filename().string();
    return (dir / (name + ".settings")).string();
}

#ifdef JAMZERO_DESKTOP_WINDOW
const char* hardwareName() {
#if defined(__APPLE__)
    return "Desktop (macOS)";
#elif defined(_WIN32)
    return "Desktop (Windows)";
#else
    return "Desktop (Linux)";
#endif
}
#endif

float toDb(float peak) { return peak > 1e-6f ? 20.0f * std::log10(peak) : -120.0f; }

// One line with the peaks since the last call: tells whether the capture and the output carry a signal
void printLevels(desktop::DesktopNode& node, bool hasInput) {
    if (hasInput) std::printf("levels: input %.1f dBFS, ", static_cast<double>(toDb(node.takeInputPeak())));
    else std::printf("levels: ");
    std::printf("output %.1f dBFS\n", static_cast<double>(toDb(node.takeOutputPeak())));
    std::fflush(stdout);
}

#ifdef JAMZERO_DESKTOP_CONTROL
// The MCP server of this app, on this computer only; without its port (another JamZero has it) the app runs all the same
std::unique_ptr<desktop::McpServer> startMcp(control::Api& api, uint16_t port, const std::string& password) {
    if (port == 0) return nullptr;
    auto server = std::make_unique<desktop::McpServer>(api, desktop::McpConfig{JAMZERO_VERSION, password});
    std::string error;
    if (!server->start(port, &error)) {
        std::fprintf(stderr, "MCP: no server (%s)\n", error.c_str());
        return nullptr;
    }
    std::printf("MCP: %s\n", server->url().c_str());
    return server;
}
#endif

#if defined(JAMZERO_DESKTOP_CONTROL) && defined(JAMZERO_DESKTOP_WINDOW)
// The window alone, driving a node elsewhere through the control protocol
int runRemote(const std::string& target, const std::string& password, bool portrait, bool light, float scale, uint32_t exitAfterMs, uint16_t mcpPort) {
    desktop::RemoteConfig remote;
    remote.host = target;
    const size_t colon = target.rfind(':');
    if (colon != std::string::npos && target.rfind("/dev/", 0) != 0) {
        remote.host = target.substr(0, colon);
        remote.port = static_cast<uint16_t>(std::strtoul(target.c_str() + colon + 1, nullptr, 10));
    }
    remote.password = password;
    remote.onLog = [](const std::string& line) {
        if (!line.empty()) std::printf("node| %s\n", line.c_str());
        std::fflush(stdout);
    };
    desktop::RemoteBackend backend(remote);
    std::string error;
    if (!backend.start(&error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    std::printf("remote: driving %s\n", backend.info().address.c_str());
    // The assistant drives the same node as the window
    desktop::BackendTarget controlTarget(backend);
    control::Api api(controlTarget);
    const auto mcp = startMcp(api, mcpPort, password);
    if (mcp) backend.setMcp(mcp->url());
    ui::UiPresenter presenter(backend);
    ui::UiConfig uiConfig;
    if (portrait) uiConfig.width = 480, uiConfig.height = 640;
    if (light) uiConfig.theme = ui::Theme::Light;
    uiConfig.scrollLists = true;
    ui::UiView view(presenter, uiConfig);
    desktop::WindowOptions options;
    options.title = "JamZero (remote)";
    options.scale = scale;
    options.exitAfterMs = exitAfterMs;
    options.responsive = true;
    if (portrait) options.width = uiConfig.width, options.height = uiConfig.height;
    return desktop::runWindow(view, options, [&](uint32_t dt) { view.update(dt); });
}
#endif

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    useParentConsole();
#endif
    desktop::DesktopNodeConfig config;
    config.roomServer = "relay.jamzero.audio:7078";
    desktop::DuplexConfig audio;
    bool listDevices = false, noAudio = false, headless = false, portrait = false, light = false, updateCheck = true;
    float scale = 1.0f;
    uint32_t exitAfterMs = 0;
    uint32_t buffer = 0;
    long controlPort = -1;  // -1: the package's
    uint16_t mcpPort = 9002;
    std::string remoteTarget, password;
    // Devices: the choice saved by the screen, then whatever the command line names on top of it
    std::string audioChoiceFile;
    bool cliOutput = false, cliInput = false, cliChannel = false, cliNoInput = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto next = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", arg.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        const auto number = [&]() { return static_cast<uint32_t>(std::strtoul(next(), nullptr, 10)); };
        if (arg == "--package") config.packageDir = next();
        else if (arg == "--port") config.port = static_cast<uint16_t>(number());
        else if (arg == "--settings") config.settingsFile = next();
        else if (arg == "--room-server") config.roomServer = next();
        else if (arg == "--list-devices") listDevices = true;
        else if (arg == "--input-device") audio.inputDevice = next(), cliInput = true;
        else if (arg == "--output-device") audio.outputDevice = next(), cliOutput = true;
        else if (arg == "--input-channel") audio.inputChannel = number(), cliChannel = true;
        else if (arg == "--audio-settings") audioChoiceFile = next();
        else if (arg == "--input-channels") config.inputChannels = number();
        else if (arg == "--no-input") audio.capture = false, cliNoInput = true;
        else if (arg == "--no-audio") noAudio = true;
        else if (arg == "--buffer") buffer = number();
        else if (arg == "--device-rate") audio.sampleRate = number();
        else if (arg == "--margin") config.marginFrames = number();
        else if (arg == "--control-port") controlPort = static_cast<long>(number());
        else if (arg == "--mcp-port") mcpPort = static_cast<uint16_t>(number());
        else if (arg == "--remote") remoteTarget = next();
        else if (arg == "--password") password = next();
        else if (arg == "--headless") headless = true;
        else if (arg == "--no-update-check") updateCheck = false;
        else if (arg == "--portrait") portrait = true;
        else if (arg == "--light") light = true;
        else if (arg == "--scale") scale = std::strtof(next(), nullptr);
        else if (arg == "--exit-after-ms") exitAfterMs = number();
        else if (arg == "--help" || arg == "-h") { printUsage(); return 0; }
        else { std::fprintf(stderr, "unknown option %s\n", arg.c_str()); printUsage(); return 2; }
    }

    if (listDevices) {
        std::vector<desktop::AudioDeviceInfo> inputs, outputs;
        std::string error;
        if (!desktop::DuplexAudio::list(inputs, outputs, &error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        std::printf("input devices:\n");
        for (const auto& d : inputs) std::printf("  %s%s\n", d.name.c_str(), d.isDefault ? "  (default)" : "");
        std::printf("output devices:\n");
        for (const auto& d : outputs) std::printf("  %s%s\n", d.name.c_str(), d.isDefault ? "  (default)" : "");
        return 0;
    }
    if (!remoteTarget.empty()) {
#if defined(JAMZERO_DESKTOP_CONTROL) && defined(JAMZERO_DESKTOP_WINDOW)
        if (headless) {
            std::fprintf(stderr, "--remote needs the window\n");
            return 2;
        }
        return runRemote(remoteTarget, password, portrait, light, scale, exitAfterMs, mcpPort);
#else
        std::fprintf(stderr, "--remote is not built in this version\n");
        return 2;
#endif
    }
#ifdef JAMZERO_DESKTOP_WINDOW
    const bool window = !headless;
#else
    const bool window = false;
#endif
    const bool box = window && exitAfterMs == 0;  // a run that stops by itself has nobody to close the box
    if (config.packageDir.empty()) {
        // No package named: the user's own, created on the first run (shared with the plugin)
        config.packageDir = desktop::defaultUserPackageDir();
        config.factoryAmps = true;
        std::string err;
        if (!desktop::ensureUserPackage(config.packageDir, &err)) {
            reportFailure(err, box);
            return 1;
        }
    }
    if (config.settingsFile.empty()) config.settingsFile = defaultSettingsPath(config.packageDir);
    std::signal(SIGINT, [](int) { gStop = true; });
    std::signal(SIGTERM, [](int) { gStop = true; });

    desktop::DesktopNode node(config);
    std::string error;
    if (!node.start(&error)) {
        reportFailure(error, box);
        return 1;
    }
    std::printf("node: package %s, UDP port %u, %u Hz, block %u frames\n", config.packageDir.c_str(), static_cast<unsigned>(node.port()),
                node.sampleRate(), node.blockFrames());

#ifdef JAMZERO_DESKTOP_CONTROL
    // Remote control: a failure to listen leaves the node playing
    control::NodeTarget controlTarget(node.host(), node.controller());
    control::Api controlApi(controlTarget);
    std::unique_ptr<control::ControlServer> controlServer;
    {
        const config::ControlSettings settings = node.controller().controlSettings();
        const uint16_t port = controlPort >= 0 ? static_cast<uint16_t>(controlPort) : settings.port;
        if (port != 0) {
            control::SessionConfig sc;
            sc.password = settings.password;
            sc.device = "JamZero";
            sc.firmware = JAMZERO_VERSION " (desktop)";
            controlServer = std::make_unique<control::ControlServer>(controlApi, sc);
            if (controlServer->start(port, &error)) {
                std::printf("control: TCP port %u, %s\n", static_cast<unsigned>(controlServer->port()),
                            sc.password.empty() ? "open to the local network" : "password required");
            } else {
                std::fprintf(stderr, "control: no server (%s)\n", error.c_str());
                controlServer.reset();
            }
        }
    }
    auto mcpServer = startMcp(controlApi, mcpPort, node.controller().controlSettings().password);
#else
    (void)controlPort;
    (void)mcpPort;
#endif

    // The device runs the node from its callback; stop it before the node
    if (audioChoiceFile.empty()) audioChoiceFile = desktop::defaultAudioDeviceChoicePath();
    audio.periodFrames = buffer ? buffer : node.blockFrames();
    desktop::AudioSession session(node, audio);
    if (!noAudio) {
        desktop::AudioDeviceChoice choice;
        const bool saved = desktop::loadAudioDeviceChoice(audioChoiceFile, choice);
        if (cliOutput) choice.output = audio.outputDevice;
        if (cliInput) choice.input = audio.inputDevice;
        if (cliChannel) choice.inputChannel = audio.inputChannel;
        if (cliNoInput) choice.capture = false;
        // The device runs at its own rate unless asked otherwise; the node converts what differs from the package rate
        bool running = session.start(choice, &error);
        if (!running && (cliOutput || cliInput || cliChannel)) {
            reportFailure(error + " (--list-devices shows the names)", box);
            node.stop();
            return 1;
        }
        if (!running && saved) {
            // A device saved last time may be unplugged: the system defaults then
            std::fprintf(stderr, "saved audio devices unavailable (%s): using the system defaults\n", error.c_str());
            desktop::AudioDeviceChoice defaults;
            defaults.capture = !cliNoInput;
            running = session.start(defaults, &error);
        }
        if (!running) {
            // A computer may have no microphone: play without an input
            std::fprintf(stderr, "%s: trying without an input\n", error.c_str());
            desktop::AudioDeviceChoice outputOnly;
            outputOnly.capture = false;
            running = session.start(outputOnly, &error);
        }
        if (!running && !window) {
            reportFailure(error, false);
            node.stop();
            return 1;
        }
        // With a window the app opens anyway: Settings, Audio devices is where another device is chosen
        if (!running) std::fprintf(stderr, "no audio: %s\n", error.c_str());
        std::fputs(session.describe().c_str(), stdout);
        if (running && node.deviceRate() != node.sampleRate()) {
            std::printf("rate conversion: device %u Hz <-> node %u Hz, adds %.2f ms to the round trip (filters and FIFO, computed)\n", node.deviceRate(),
                        node.sampleRate(), node.conversionLatencySeconds() * 1e3);
        }
    } else {
        std::printf("no audio device\n");
    }
    const auto hasInput = [&] { return session.running() && session.choice().capture; };
    // The packets the driver delivers, once measured and again when they change (another device chosen)
    desktop::DevicePackets shownPackets;
    const auto printPackets = [&] {
        const desktop::DevicePackets p = session.packets();
        if (!session.running() || p.output == 0 || (hasInput() && p.input == 0)) return;
        if (p.output == shownPackets.output && p.input == shownPackets.input) return;
        shownPackets = p;
        const double ms = 1000.0 / std::max(1u, session.sampleRate());
        std::printf("audio packets: out %u frames (%.2f ms)", p.output, p.output * ms);
        if (p.input) std::printf(", in %u frames (%.2f ms)", p.input, p.input * ms);
        std::printf(" (measured from the callback times)\n");
    };

    int rc = 0;
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    auto lastLevels = started;
    const auto expired = [&] { return exitAfterMs > 0 && Clock::now() - started >= std::chrono::milliseconds(exitAfterMs); };

#ifdef JAMZERO_DESKTOP_WINDOW
    if (!headless) {
        desktop::DesktopBackend backend(node, "UDP port " + std::to_string(node.port()), hardwareName(), noAudio ? nullptr : &session,
                                        audioChoiceFile);
        // Looks for a later release once at start (never in a run that stops by itself: the smoke tests); Settings says it
        desktop::AppUpdate appUpdate(JAMZERO_UPDATE_URL, JAMZERO_VERSION);
        backend.setAppUpdate(&appUpdate);
#ifdef JAMZERO_DESKTOP_CONTROL
        if (mcpServer) backend.setMcp(mcpServer->url());
#endif
        if (updateCheck && exitAfterMs == 0) appUpdate.check();
        // "Open in JamZero" on a preset's page of jamzero.audio
        desktop::onPresetLink([&](const std::string& code) { backend.downloadPreset(code); });
        ui::UiPresenter presenter(backend);
        ui::UiConfig uiConfig;
        if (portrait) uiConfig.width = 480, uiConfig.height = 640;
        if (light) uiConfig.theme = ui::Theme::Light;
        uiConfig.scrollLists = true;
        ui::UiView view(presenter, uiConfig);
        desktop::WindowOptions options;
        options.title = "JamZero";
        options.scale = scale;
        options.exitAfterMs = exitAfterMs;
        options.responsive = true;
        if (portrait) options.width = uiConfig.width, options.height = uiConfig.height;
        rc = desktop::runWindow(view, options, [&](uint32_t dt) {
            view.update(dt);
            if (Clock::now() - lastLevels >= std::chrono::seconds(2)) {
                lastLevels = Clock::now();
                printPackets();
                printLevels(node, hasInput());
            }
        });
        desktop::onPresetLink(nullptr);
    } else
#else
    (void)portrait;
    (void)light;
    (void)scale;
    (void)headless;
    (void)updateCheck;
#endif
    {
        std::printf("headless: running until Ctrl-C\n");
        while (!gStop.load() && !expired()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (Clock::now() - lastLevels >= std::chrono::seconds(2)) {
                lastLevels = Clock::now();
                printPackets();
                printLevels(node, hasInput());
            }
        }
    }

#ifdef JAMZERO_DESKTOP_CONTROL
    mcpServer.reset();
    controlServer.reset();
#endif
    const uint64_t inputGaps = session.inputGaps();
    session.stop();
    node.stop();
    const desktop::DesktopAudioStats stats = node.audioStats();
    std::printf("audio: %llu callbacks, %llu late (mean %.0f us, worst %.0f us), %llu frames starved, input: %llu underruns, %llu frames dropped, %llu gaps\n",
                static_cast<unsigned long long>(stats.callbacks), static_cast<unsigned long long>(stats.lateCallbacks), stats.meanMicros,
                stats.worstMicros, static_cast<unsigned long long>(stats.starvedFrames), static_cast<unsigned long long>(stats.input.underruns),
                static_cast<unsigned long long>(stats.input.droppedFrames), static_cast<unsigned long long>(inputGaps));
    return rc;
}
