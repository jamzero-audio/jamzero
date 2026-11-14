#include <doctest.h>

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "audionode/host/png_io.hpp"
#include "audionode/ui/ui_view.hpp"
#include "ui_fixtures.hpp"

using namespace audionode;
using namespace audionode::ui;
using audionode::testing::DeviceBackend;
namespace fs = std::filesystem;

namespace {

// A presenter, a view and a virtual finger; time only moves when the test says so
struct Harness {
    DeviceBackend backend;
    UiPresenter presenter;
    UiView view;

    explicit Harness(UiConfig config = {}, domain::DeviceState state = testing::makeUiDeviceState())
        : backend(std::move(state)), presenter(backend), view(presenter, config) {
        step(100);
    }

    void step(uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 10) view.update(10);
    }

    bool center(const std::string& name, int& x, int& y) {
        int w = 0, h = 0, left = 0, top = 0;
        if (!view.widgetBounds(name, left, top, w, h)) return false;
        x = left + w / 2;
        y = top + h / 2;
        return true;
    }

    // Finger down, a short pause, finger up
    void tapAt(int x, int y) {
        view.setPointer(x, y, true);
        step(60);
        view.setPointer(x, y, false);
        step(60);
    }

    void tap(const std::string& name) {
        int x = 0, y = 0;
        REQUIRE_MESSAGE(center(name, x, y), "no widget named " << name);
        tapAt(x, y);
    }
};

// Compares the rendered screen with tests/fixtures/ui/<name>.png; AUDIONODE_UPDATE_GOLDEN=1 rewrites the reference
void checkScreenshot(const UiView& view, const std::string& name) {
    const fs::path golden = fs::path(AUDIONODE_UI_GOLDEN_DIR) / (name + ".png");
    const std::string actualPath = (fs::path(AUDIONODE_UI_OUT_DIR) / (name + ".png")).string();
    fs::create_directories(AUDIONODE_UI_OUT_DIR);

    if (std::getenv("AUDIONODE_UPDATE_GOLDEN")) {
        fs::create_directories(AUDIONODE_UI_GOLDEN_DIR);
        REQUIRE(host::writePng(golden.string(), view.pixels(), view.width(), view.height()));
        return;
    }
    std::vector<uint32_t> expected;
    uint32_t w = 0, h = 0;
    REQUIRE_MESSAGE(host::readPng(golden.string(), expected, w, h), "missing reference " << golden << " (run with AUDIONODE_UPDATE_GOLDEN=1)");
    REQUIRE(w == view.width());
    REQUIRE(h == view.height());

    // Anti-aliased text may differ by a few levels between machines; a changed layout or color differs a lot more
    size_t different = 0;
    for (size_t i = 0; i < expected.size(); ++i) {
        const uint32_t a = expected[i], b = view.pixels()[i];
        for (int shift = 0; shift <= 16; shift += 8) {
            const int da = static_cast<int>((a >> shift) & 0xFF) - static_cast<int>((b >> shift) & 0xFF);
            if (da > 8 || da < -8) {
                ++different;
                break;
            }
        }
    }
    const size_t allowed = expected.size() / 1000;  // 0.1 %
    if (different > allowed) host::writePng(actualPath, view.pixels(), view.width(), view.height());
    CHECK_MESSAGE(different <= allowed, name << ": " << different << " pixels differ from the reference (actual image in " << actualPath << ")");
}

}  // namespace

TEST_CASE("screenshots of every screen match the references") {
    Harness h;
    checkScreenshot(h.view, "home");

    h.tap("nav_presets");
    REQUIRE(h.presenter.view().screen == Screen::Presets);
    checkScreenshot(h.view, "presets");

    h.tap("preset_row_2");
    CHECK(h.presenter.view().confirmVisible);
    checkScreenshot(h.view, "presets_confirm");

    h.tap("nav_rooms");
    checkScreenshot(h.view, "rooms");

    h.tap("nav_volume");
    checkScreenshot(h.view, "volume");

    h.tap("nav_settings");
    checkScreenshot(h.view, "settings");
}

TEST_CASE("screenshots show muted audio, degraded health and the portrait layout") {
    {
        Harness h;
        h.backend.health_.deadlineMisses = 4;
        h.backend.health_.blocksDropped = 9;
        h.backend.health_.packetLossPercent = 3.2;
        h.backend.device().apply(domain::Command::setMute(true));
        h.step(100);
        checkScreenshot(h.view, "home_degraded_muted");
    }
    {
        UiConfig portrait;
        portrait.width = 480;
        portrait.height = 640;
        Harness h(portrait);
        checkScreenshot(h.view, "home_portrait");
    }
}

TEST_CASE("a screenshot is stable: nothing is redrawn while nothing changes") {
    Harness h;
    h.step(200);
    int redraws = 0;
    for (int i = 0; i < 50; ++i) redraws += h.view.update(10) ? 1 : 0;
    CHECK(redraws == 0);
}

TEST_CASE("the navigation bar switches screens") {
    Harness h;
    for (const auto& [name, screen] : {std::pair<const char*, Screen>{"nav_presets", Screen::Presets},
                                       {"nav_rooms", Screen::Rooms},
                                       {"nav_volume", Screen::Volume},
                                       {"nav_settings", Screen::Settings},
                                       {"nav_home", Screen::Home}}) {
        h.tap(name);
        CHECK(h.presenter.view().screen == screen);
    }
}

TEST_CASE("touching a preset selects it and the Activate button applies it") {
    Harness h;
    h.tap("nav_presets");
    h.tap("preset_row_1");
    CHECK(h.backend.submitted == 0);
    CHECK(h.presenter.view().confirmText == "Activate Crunch?");

    h.tap("preset_confirm");
    CHECK(h.backend.submitted == 1);
    CHECK(h.backend.device().snapshot()->presetIndex == 1);

    h.tap("nav_home");
    CHECK(h.presenter.view().presetName == "Crunch");
}

TEST_CASE("Cancel drops the choice and sends nothing") {
    Harness h;
    h.tap("nav_presets");
    h.tap("preset_row_3");
    h.tap("preset_cancel");
    CHECK_FALSE(h.presenter.view().confirmVisible);
    CHECK(h.backend.submitted == 0);
}

TEST_CASE("touching a room joins it") {
    Harness h;
    h.tap("nav_rooms");
    h.tap("room_row_1");
    CHECK(h.backend.device().snapshot()->roomIndex == 1);
    CHECK(h.presenter.view().roomStatus == "Garage: Connected");
}

TEST_CASE("the gain slider sets the input gain and leaves the output volume alone") {
    Harness h;
    h.tap("nav_volume");
    int x = 0, y = 0, w = 0, hgt = 0;
    REQUIRE(h.view.widgetBounds("gain_slider", x, y, w, hgt));
    h.tapAt(x + w * 3 / 4, y + hgt / 2);  // three quarters of -24..+24 dB is about +12 dB
    const auto state = h.backend.device().snapshot();
    CHECK(state->inputGainDb >= 9.0f);
    CHECK(state->inputGainDb <= 15.0f);
    CHECK(state->volumeDb == doctest::Approx(-12.0f));
    CHECK(h.presenter.view().inputGainText == "+" + std::to_string(static_cast<int>(state->inputGainDb)) + " dB");
}

TEST_CASE("the volume slider sets the output volume and the switch mutes") {
    Harness h;
    h.tap("nav_volume");
    int x = 0, y = 0, w = 0, hgt = 0;
    REQUIRE(h.view.widgetBounds("volume_slider", x, y, w, hgt));
    h.tapAt(x + w / 2, y + hgt / 2);  // middle of -60..+6 dB is about -27 dB
    const float db = h.backend.device().snapshot()->volumeDb;
    CHECK(db <= -24.0f);
    CHECK(db >= -30.0f);
    CHECK(h.presenter.view().volumeText == std::to_string(static_cast<int>(db)) + " dB");

    h.tap("mute_switch");
    CHECK(h.backend.device().snapshot()->muted);
    h.tap("mute_switch");
    CHECK_FALSE(h.backend.device().snapshot()->muted);
}

TEST_CASE("dragging the slider to its ends reaches the limits") {
    Harness h;
    h.tap("nav_volume");
    int x = 0, y = 0, w = 0, hgt = 0;
    REQUIRE(h.view.widgetBounds("volume_slider", x, y, w, hgt));
    const int cy = y + hgt / 2;
    h.view.setPointer(x + w / 2, cy, true);
    h.step(60);
    for (int px = x + w / 2; px <= x + w + 40; px += 20) {  // past the end of the track
        h.view.setPointer(px, cy, true);
        h.step(20);
    }
    h.view.setPointer(x + w + 40, cy, false);
    h.step(60);
    CHECK(h.backend.device().snapshot()->volumeDb == doctest::Approx(6.0f));
}

TEST_CASE("a mode button changes the mode") {
    Harness h;
    h.tap("nav_settings");
    h.tap("mode_3");  // Jam
    CHECK(h.backend.device().snapshot()->mode == domain::DeviceMode::Jam);
    CHECK(h.presenter.view().modeText == "Jam");
}

TEST_CASE("feedback is shown after a command and goes away by itself") {
    Harness h;
    h.tap("nav_volume");
    h.tap("mute_switch");
    CHECK(h.presenter.view().message == "Muted");
    h.step(3500);
    CHECK(h.presenter.view().message.empty());
}

TEST_CASE("many presets scroll and every row can still be reached") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.presets.clear();
    for (int i = 0; i < 20; ++i) s.presets.push_back({"p" + std::to_string(i), "Preset " + std::to_string(i + 1)});
    Harness h({}, s);
    h.tap("nav_presets");
    int x = 0, y = 0, w = 0, hgt = 0;
    REQUIRE(h.view.widgetBounds("preset_list", x, y, w, hgt));

    // Drag the list up like a finger would
    const int cx = x + w / 2;
    h.view.setPointer(cx, y + hgt - 20, true);
    h.step(60);
    for (int py = y + hgt - 20; py > y + 20; py -= 15) {
        h.view.setPointer(cx, py, true);
        h.step(20);
    }
    h.view.setPointer(cx, y + 20, false);
    h.step(300);
    CHECK(h.backend.submitted == 0);  // scrolling is not a tap

    int rx = 0, ry = 0, rw = 0, rh = 0;
    REQUIRE(h.view.widgetBounds("preset_row_0", rx, ry, rw, rh));
    CHECK(ry < y);  // the first rows moved out of view
}

TEST_CASE("the audio mode shows the mix tab and its controls work by touch") {
    Harness h({}, testing::makeUiAudioState());
    checkScreenshot(h.view, "home_audio");

    h.tap("nav_mix");
    REQUIRE(h.presenter.view().screen == Screen::Mix);
    checkScreenshot(h.view, "mix");

    h.tap("mix_mute_1");
    CHECK(h.backend.device().snapshot()->streams[1].muted);
    checkScreenshot(h.view, "mix_muted");

    h.tap("mix_mute_1");
    CHECK_FALSE(h.backend.device().snapshot()->streams[1].muted);

    // A tap on the left part of the first slider lowers that stream only
    int x = 0, y = 0, w = 0, hh = 0;
    REQUIRE(h.view.widgetBounds("mix_slider_0", x, y, w, hh));
    h.tapAt(x + w / 10, y + hh / 2);
    const auto state = h.backend.device().snapshot();
    CHECK(state->streams[0].gainDb < -30.0f);
    CHECK(state->streams[1].gainDb == 0.0f);
}
