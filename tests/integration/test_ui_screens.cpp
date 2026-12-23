#include <doctest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "jamzero/desktop/png_io.hpp"
#include "jamzero/ui/ui_view.hpp"
#include "ui_fixtures.hpp"

using namespace jamzero;
using namespace jamzero::ui;
using jamzero::testing::DeviceBackend;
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

// Compares the rendered screen with tests/fixtures/ui/<name>.png; JAMZERO_UPDATE_GOLDEN=1 rewrites the reference
void checkScreenshot(const UiView& view, const std::string& name) {
    const fs::path golden = fs::path(JAMZERO_UI_GOLDEN_DIR) / (name + ".png");
    const std::string actualPath = (fs::path(JAMZERO_UI_OUT_DIR) / (name + ".png")).string();
    fs::create_directories(JAMZERO_UI_OUT_DIR);

    if (std::getenv("JAMZERO_UPDATE_GOLDEN")) {
        fs::create_directories(JAMZERO_UI_GOLDEN_DIR);
        REQUIRE(desktop::writePng(golden.string(), view.pixels(), view.width(), view.height()));
        return;
    }
    std::vector<uint32_t> expected;
    uint32_t w = 0, h = 0;
    REQUIRE_MESSAGE(desktop::readPng(golden.string(), expected, w, h), "missing reference " << golden << " (run with JAMZERO_UPDATE_GOLDEN=1)");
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
    if (different > allowed) desktop::writePng(actualPath, view.pixels(), view.width(), view.height());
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
        h.step(static_cast<uint32_t>(UiPresenter::kHealthTickMs) + 600);  // the health texts move at the next 10 s tick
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

TEST_CASE("a tap released before the next update still clicks") {
    Harness h;
    int x = 0, y = 0;
    REQUIRE(h.center("nav_settings", x, y));
    // Down and up between two updates (a device whose redraw outlasts the tap)
    h.view.setPointer(x, y, true);
    h.view.setPointer(0, 0, false);
    h.step(100);
    CHECK(h.presenter.view().screen == Screen::Settings);
}

TEST_CASE("band rendering hands every pixel of the screen to the platform") {
    std::vector<uint16_t> band(640 * 16);
    std::vector<uint8_t> covered(640 * 480, 0);
    UiConfig config;
    config.bandBuffer = band.data();
    config.bandPixels = static_cast<uint32_t>(band.size());
    config.flushBand = [&](int x1, int y1, int x2, int y2, const uint16_t*) {
        REQUIRE((x2 - x1 + 1) * (y2 - y1 + 1) <= static_cast<int>(band.size()));
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x) covered[static_cast<size_t>(y) * 640 + static_cast<size_t>(x)] = 1;
    };
    Harness h(config);
    CHECK(h.view.pixels() == nullptr);
    CHECK(std::count(covered.begin(), covered.end(), 1) == 640 * 480);
    h.tap("nav_settings");
    CHECK(h.presenter.view().screen == Screen::Settings);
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

TEST_CASE("touching the active preset drops the choice and sends nothing") {
    Harness h;
    h.tap("nav_presets");
    h.tap("preset_row_3");
    CHECK(h.presenter.view().confirmVisible);
    h.tap("preset_row_0");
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

namespace {

// Moves the finger along a straight line and lifts it
void slide(Harness& h, int x0, int y0, int x1, int y1) {
    h.view.setPointer(x0, y0, true);
    h.step(60);
    for (int i = 1; i <= 12; ++i) {
        h.view.setPointer(x0 + (x1 - x0) * i / 12, y0 + (y1 - y0) * i / 12, true);
        h.step(20);
    }
    h.view.setPointer(x1, y1, false);
    h.step(60);
}

// Slides sideways on a fader by a fraction of its width, from its middle
void slideFader(Harness& h, const std::string& fader, float widths) {
    int x = 0, y = 0, w = 0, hh = 0;
    REQUIRE(h.view.widgetBounds(fader, x, y, w, hh));
    const int from = x + w / 2;
    slide(h, from, y + hh / 2, from + static_cast<int>(widths * static_cast<float>(w)), y + hh / 2);
}

}  // namespace

TEST_CASE("the gain slider sets the input gain and leaves the output volume alone") {
    Harness h;
    h.tap("nav_volume");
    slideFader(h, "gain_slider", 0.3f);  // 0.3 of 48 dB, less what the finger moves before the knob follows
    const auto state = h.backend.device().snapshot();
    CHECK(state->inputGainDb >= 9.0f);
    CHECK(state->inputGainDb <= 15.0f);
    CHECK(state->volumeDb == doctest::Approx(-12.0f));
    CHECK(h.presenter.view().inputGainText == "+" + std::to_string(static_cast<int>(state->inputGainDb)) + " dB");
}

TEST_CASE("the volume slider sets the output volume and the switch mutes") {
    Harness h;
    h.tap("nav_volume");
    slideFader(h, "volume_slider", -0.25f);  // a quarter of 66 dB down from -12 dB
    const float db = h.backend.device().snapshot()->volumeDb;
    CHECK(db <= -23.0f);
    CHECK(db >= -29.0f);
    CHECK(h.presenter.view().volumeText == std::to_string(static_cast<int>(db)) + " dB");

    h.tap("mute_switch");
    CHECK(h.backend.device().snapshot()->muted);
    h.tap("mute_switch");
    CHECK_FALSE(h.backend.device().snapshot()->muted);
}

TEST_CASE("touching a fader changes nothing and its buttons move it by one step") {
    Harness h;
    h.tap("nav_volume");
    int x = 0, y = 0, w = 0, hh = 0;
    REQUIRE(h.view.widgetBounds("volume_slider", x, y, w, hh));
    const int sent = h.backend.submitted;
    h.tapAt(x + 10, y + hh / 2);                                  // far from the knob
    slide(h, x + w / 2, y + hh / 2, x + w / 2 + 5, y + hh / 2);    // a finger that trembles
    slide(h, x + w / 2, y + hh / 2, x + w / 2 + 60, y + hh / 2 + 120);  // a slide down that drifts
    CHECK(h.backend.submitted == sent);

    h.tap("volume_slider_plus");
    CHECK(h.backend.device().snapshot()->volumeDb == -11.0f);
    h.tap("volume_slider_minus");
    h.tap("volume_slider_minus");
    CHECK(h.backend.device().snapshot()->volumeDb == -13.0f);
    CHECK(h.backend.submitted == sent + 3);

    // Held: it goes on by itself, and stops when the finger lifts
    REQUIRE(h.view.widgetBounds("volume_slider_plus", x, y, w, hh));
    h.view.setPointer(x + w / 2, y + hh / 2, true);
    h.step(1000);
    h.view.setPointer(x + w / 2, y + hh / 2, false);
    h.step(60);
    const float held = h.backend.device().snapshot()->volumeDb;
    CHECK(held >= -11.0f);
    h.step(500);
    CHECK(h.backend.device().snapshot()->volumeDb == held);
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

TEST_CASE("an unplugged cable hides the network status on the home screen") {
    Harness h;
    h.step(50);
    CHECK(h.view.widgetShown("home_network"));
    h.backend.device().setConnectionState(domain::ConnectionState::NoLink);
    h.step(600);
    CHECK_FALSE(h.view.widgetShown("home_network"));
    h.backend.device().setConnectionState(domain::ConnectionState::Connected);
    h.step(600);
    CHECK(h.view.widgetShown("home_network"));
}

TEST_CASE("a mode button changes the mode") {
    Harness h;
    h.tap("nav_settings");
    h.tap("mode_2");  // Monitor
    CHECK(h.backend.device().snapshot()->mode == domain::DeviceMode::Monitor);
    CHECK(h.presenter.view().modeText == "Monitor");
}

TEST_CASE("feedback is shown after a command and goes away by itself") {
    Harness h;
    h.tap("nav_volume");
    h.tap("mute_switch");
    CHECK(h.presenter.view().message == "Muted");
    h.step(3500);
    CHECK(h.presenter.view().message.empty());
}

TEST_CASE("many presets are shown page by page and every row can be reached") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.presets.clear();
    for (int i = 0; i < 20; ++i) s.presets.push_back({"p" + std::to_string(i), "Preset " + std::to_string(i + 1), ""});
    s.presetIndex = 9;
    Harness h({}, s);
    h.tap("nav_presets");
    h.step(50);
    checkScreenshot(h.view, "presets_pages");
    // Opens on the page of the active preset
    CHECK(h.view.widgetShown("preset_row_9"));
    CHECK_FALSE(h.view.widgetShown("preset_row_0"));

    // Every page down to the last row, each with whole rows on the list
    for (int i = 0; i < 10; ++i) h.tap("preset_list_down");
    CHECK(h.view.widgetShown("preset_row_19"));
    for (int i = 0; i < 10; ++i) h.tap("preset_list_up");
    CHECK(h.view.widgetShown("preset_row_0"));
    CHECK(h.backend.submitted == 0);
    CHECK_FALSE(h.presenter.view().confirmVisible);

    // A finger that slides up turns one page, however few frames the screen draws, and chooses nothing
    int x = 0, y = 0;
    REQUIRE(h.center("preset_row_2", x, y));
    h.view.setPointer(x, y, true);
    h.step(10);
    h.view.setPointer(x, y - 120, true);
    h.view.setPointer(x, y - 120, false);
    h.step(60);
    CHECK_FALSE(h.view.widgetShown("preset_row_4"));  // five on a page
    CHECK(h.view.widgetShown("preset_row_5"));
    CHECK(h.view.widgetShown("preset_row_9"));
    CHECK_FALSE(h.presenter.view().confirmVisible);

    // The page stays while a row is chosen, and the chosen one is applied
    h.tap("preset_row_6");
    CHECK(h.view.widgetShown("preset_row_5"));
    h.tap("preset_confirm");
    CHECK(h.backend.device().snapshot()->presetIndex == 6);
    CHECK(h.view.widgetShown("preset_row_5"));
}

TEST_CASE("a finger that slips still touches the row it landed on") {
    Harness h;
    h.tap("nav_presets");
    int x = 0, y = 0;
    REQUIRE(h.center("preset_row_1", x, y));
    h.view.setPointer(x, y, true);
    h.step(40);
    h.view.setPointer(x + 5, y + 22, true);
    h.step(40);
    h.view.setPointer(x + 5, y + 22, false);
    h.step(60);
    CHECK(h.presenter.view().confirmText == "Activate Crunch?");
}

TEST_CASE("the file line of an amp opens the library wherever it is touched") {
    Harness h({}, testing::makeUiLibraryState());
    h.tap("nav_effects");
    h.tap("block_3");
    int x = 0, y = 0, w = 0, hgt = 0;
    REQUIRE(h.view.widgetBounds("page_file_line", x, y, w, hgt));
    h.tapAt(x + 60, y + hgt / 2);
    CHECK(h.presenter.view().screen == Screen::Library);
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

    // A slide to the left on the first one lowers that stream only
    slideFader(h, "mix_slider_0", -0.8f);
    const auto state = h.backend.device().snapshot();
    CHECK(state->streams[0].gainDb < -30.0f);
    CHECK(state->streams[1].gainDb == 0.0f);
}

namespace {

// Turns the pages of an effect's settings until the named widget shows
void showSetting(Harness& h, const std::string& name) {
    for (int i = 0; i < 8 && !h.view.widgetShown(name); ++i) h.tap("page_list_down");
    for (int i = 0; i < 8 && !h.view.widgetShown(name); ++i) h.tap("page_list_up");
    REQUIRE_MESSAGE(h.view.widgetShown(name), "no setting named " << name);
}

// Taps a key of the on-screen keyboard
void key(Harness& h, const std::string& label) {
    int x = 0, y = 0, w = 0, hh = 0;
    REQUIRE_MESSAGE(h.view.keyboardKeyBounds(label, x, y, w, hh), "no key " << label);
    h.tapAt(x + w / 2, y + hh / 2);
}

void typeText(Harness& h, const std::string& text) {
    for (const char c : text) key(h, std::string(1, c));
}

constexpr int kGateRow = 1;

// Opens the page of a block of the chain (from any screen)
void openBlock(Harness& h, int row) {
    if (h.presenter.view().screen != Screen::Effects) h.tap("nav_effects");
    h.tap("block_" + std::to_string(row));
}

// A long touch on a block
void hold(Harness& h, const std::string& name) {
    int x = 0, y = 0, w = 0, hh = 0;
    REQUIRE_MESSAGE(h.view.widgetBounds(name, x, y, w, hh), "no widget named " << name);
    h.view.setPointer(x + w / 2, y + hh / 2, true);
    h.step(800);
    h.view.setPointer(x + w / 2, y + hh / 2, false);
    h.step(60);
}

}  // namespace

TEST_CASE("the rooms screen lists the streams heard in the room and mutes one locally") {
    domain::DeviceState state = testing::makeUiDeviceState();
    // The guitar is a local input and the track is the player's: neither is a peer
    state.streams = {{1, "Guitar", 0.0f, false, false}, {11, "Bass", -3.0f, false, true}, {12, "Drums", 0.0f, false, true},
                     {domain::kTrackStreamId, "Track", 0.0f, false, false}};
    Harness h({}, state);

    h.tap("nav_rooms");
    int x = 0, y = 0, w = 0, hh = 0;
    REQUIRE(h.view.widgetBounds("peer_mute_0", x, y, w, hh));
    REQUIRE(h.view.widgetBounds("peer_mute_1", x, y, w, hh));
    CHECK_FALSE(h.view.widgetBounds("peer_mute_2", x, y, w, hh));  // the local guitar and the track player are not peers
    checkScreenshot(h.view, "rooms_peers");

    h.tap("peer_mute_1");
    const auto after = h.backend.device().snapshot();
    CHECK(after->streams[2].muted);  // Drums
    CHECK_FALSE(after->streams[1].muted);
    CHECK_FALSE(after->streams[0].muted);
    checkScreenshot(h.view, "rooms_peers_muted");

    h.tap("peer_mute_1");
    CHECK_FALSE(h.backend.device().snapshot()->streams[2].muted);
}

TEST_CASE("the rooms screen has no peer section without remote streams") {
    Harness h;
    h.tap("nav_rooms");
    int x = 0, y = 0, w = 0, hh = 0;
    CHECK_FALSE(h.view.widgetBounds("peer_mute_0", x, y, w, hh));
}

TEST_CASE("a node that makes rooms shows the room's code, its members, and the dialogs to join and to name the player") {
    domain::DeviceState state = testing::makeUiDeviceState();
    state.roomsEditable = true;
    state.playerName = "Alice";
    state.rooms = {{"ab23cd45ef01", "Friday", "AB23CD45EF01", "Friday"}, {"7e1f2a9c11b0", "7E1F-2A9C-11B0", "7E1F2A9C11B0", ""}};
    state.roomIndex = 1;
    state.streams = {{1, "Guitar", 0.0f, false, false, true}, {100, "Bob", 0.0f, false, true, true},
                     {101, "Player 3", 0.0f, false, true, false}};
    Harness h({}, state);
    h.tap("nav_rooms");
    int x = 0, y = 0, w = 0, hh = 0;
    for (const char* n : {"room_create", "room_join", "room_leave", "room_rename", "room_forget", "room_code", "peer_mute_0"}) {
        CAPTURE(n);
        CHECK(h.view.widgetShown(n));
    }
    CHECK_FALSE(h.view.widgetBounds("peer_mute_1", x, y, w, hh));  // the slot still waiting for a member
    checkScreenshot(h.view, "rooms_code");

    h.tap("room_join");
    REQUIRE(h.presenter.view().saveDialog == SaveDialog::RoomCode);
    // The pad has the sixteen digits, Backspace and OK, and the field takes no more than a code
    typeText(h, "AB23CD45EF019");
    key(h, "<backspace>");
    typeText(h, "1");
    CHECK(h.presenter.view().cloneName == "AB23CD45EF01");
    CHECK(h.presenter.view().cloneNameValid);
    int gx = 0, gy = 0, gw = 0, gh = 0;
    CHECK_FALSE(h.view.keyboardKeyBounds("G", gx, gy, gw, gh));
    h.step(50);
    checkScreenshot(h.view, "rooms_join");
    h.tap("clone_save");
    CHECK(h.backend.last.type == domain::CommandType::JoinRoom);
    CHECK(h.backend.last.text == "AB23CD45EF01");
    h.step(3500);  // the bare device refuses the join: let its message go

    h.tap("nav_settings");
    REQUIRE(h.view.widgetShown("player_name"));
    checkScreenshot(h.view, "settings_player");
    h.tap("player_name");
    CHECK(h.presenter.view().saveDialog == SaveDialog::PlayerName);
}

TEST_CASE("a node that makes no rooms has no room actions and no player name") {
    Harness h;
    h.tap("nav_rooms");
    CHECK_FALSE(h.view.widgetShown("room_create"));
    CHECK_FALSE(h.view.widgetShown("room_rename"));
    CHECK(h.view.widgetShown("room_list"));
    h.tap("nav_settings");
    CHECK_FALSE(h.view.widgetShown("player_name"));
}

TEST_CASE("the effects screen shows the chain in two lines and a block opens its page") {
    Harness h;
    h.tap("nav_effects");
    REQUIRE(h.presenter.view().screen == Screen::Effects);
    checkScreenshot(h.view, "effects");

    // The gate's page: switch and threshold by touch, back to the chain
    h.tap("block_1");
    REQUIRE(h.presenter.view().screen == Screen::EffectPage);
    CHECK(h.presenter.view().pageEffect == kGateRow);
    h.tap("page_switch");
    CHECK(h.backend.last.type == domain::CommandType::SetEffectEnabled);
    CHECK(h.backend.last.index == kGateRow);
    CHECK(h.backend.device().snapshot()->effects[kGateRow].enabled);
    // A slide of a quarter of the noise gate threshold's range (-100..0 dB)
    const float before = h.backend.device().snapshot()->effects[kGateRow].params[0].value;
    slideFader(h, "page_slider_0", -0.25f);
    const float threshold = h.backend.device().snapshot()->effects[kGateRow].params[0].value;
    CHECK(threshold < before - 15.0f);
    CHECK(threshold > before - 30.0f);
    h.step(3100);
    checkScreenshot(h.view, "effects_page_gate");
    h.tap("page_back");
    CHECK(h.presenter.view().effectsTitle == "Clean *");
    checkScreenshot(h.view, "effects_modified");

    h.tap("effects_overwrite");
    REQUIRE(h.presenter.view().saveDialog == SaveDialog::ConfirmOverwrite);
    checkScreenshot(h.view, "effects_overwrite");
    h.tap("overwrite_cancel");

    h.tap("effects_clone");
    REQUIRE(h.presenter.view().saveDialog == SaveDialog::CloneName);
    checkScreenshot(h.view, "effects_clone");
}

TEST_CASE("an effect is added by category then model, its type changed and removed by touch") {
    Harness h;
    h.tap("nav_effects");
    h.tap("block_2");  // the empty place before the amp
    REQUIRE(h.presenter.view().screen == Screen::EffectPicker);
    CHECK(h.presenter.view().pickerTitle == "Add an effect before the amp");
    CHECK(h.presenter.view().pickerModels.empty());
    h.tap("picker_category_1");  // Delay
    REQUIRE(h.presenter.view().pickerModels.size() == 5);
    checkScreenshot(h.view, "effects_picker");
    h.tap("picker_model_1");  // Dual
    CHECK(h.backend.last.type == domain::CommandType::SetEffectType);
    CHECK(h.backend.last.text == "delay_dual");
    REQUIRE(h.presenter.view().screen == Screen::EffectPage);
    CHECK(h.presenter.view().pageTitle == "Delay - Dual");

    // Change type opens on the delay models; another category puts a fuzz in its place
    h.tap("page_type");
    REQUIRE(h.presenter.view().screen == Screen::EffectPicker);
    CHECK(h.presenter.view().pickerCategories[1].selected);
    h.tap("picker_category_0");  // Drive
    h.tap("picker_model_0");
    CHECK(h.backend.last.text == "fuzz_maker");
    CHECK(h.presenter.view().pageTitle == "Drive - Fuzz Maker");

    h.tap("page_back");
    CHECK(h.presenter.view().chainBeforeAmp[2].title == "Fuzz Maker");
    h.tap("block_2");
    h.tap("page_remove");
    CHECK(h.presenter.view().screen == Screen::Effects);
    CHECK(h.presenter.view().effects[2].type.empty());

    // The pool must keep a wide margin: an exhausted LVGL pool halts the UI
    size_t total = 0, peak = 0;
    UiView::poolUsage(total, peak);
    CHECK(peak < total / 2);
}

TEST_CASE("a long touch on a stage shows the move bar and moves it across the amp") {
    Harness h;
    h.tap("nav_effects");
    h.tap("block_2");
    h.tap("picker_category_1");
    h.tap("picker_model_0");  // a single delay before the amp
    h.tap("page_back");
    hold(h, "block_0");  // the input is not a stage: nothing to move
    CHECK_FALSE(h.presenter.view().moving);
    hold(h, "block_2");
    REQUIRE(h.presenter.view().moving);
    CHECK(h.presenter.view().screen == Screen::Effects);  // a long touch does not open the page
    CHECK(h.presenter.view().moveText == "Move Single delay");
    h.step(3100);
    checkScreenshot(h.view, "effects_move");

    h.tap("move_forward");  // past the amp
    CHECK(h.backend.last.type == domain::CommandType::MoveEffect);
    auto state = h.backend.device().snapshot();
    int row = -1;
    for (size_t i = 0; i < state->effects.size(); ++i) {
        if (state->effects[i].type == "delay_single") row = static_cast<int>(i);
    }
    REQUIRE(row >= 0);
    CHECK(state->effects[static_cast<size_t>(row)].zone == domain::EffectZone::AfterAmp);
    CHECK(h.presenter.view().moving);  // the bar follows the stage
    CHECK(h.presenter.view().chainAfterAmp[3].moving);

    h.tap("move_back");
    CHECK(h.presenter.view().chainBeforeAmp[2].title == "Single");
    h.tap("move_done");
    CHECK_FALSE(h.presenter.view().moving);
}

TEST_CASE("an amp with knobs shows six sliders on its page and opens the others with More settings") {
    Harness h({}, testing::makeUiKnobAmpState());
    openBlock(h, 3);
    int x = 0, y = 0, w = 0, hh = 0;
    REQUIRE(h.view.widgetBounds("page_slider_5", x, y, w, hh));
    CHECK_FALSE(h.view.widgetBounds("page_slider_6", x, y, w, hh));
    checkScreenshot(h.view, "effects_amp");

    // A slide down or up, wherever it starts, turns the page and changes no setting
    const int sent = h.backend.submitted;
    CHECK(h.view.widgetShown("page_slider_0"));
    for (const char* where : {"page_slider_2", "page_slider_2_minus", "page_slider_2_plus"}) {
        REQUIRE(h.view.widgetBounds(where, x, y, w, hh));
        const int cx = x + w / 2, cy = y + hh / 2;
        slide(h, cx, cy, cx + 20, cy - 90);
        CHECK_FALSE(h.view.widgetShown("page_slider_0"));
        CHECK(h.view.widgetShown("page_slider_5"));
        slide(h, cx, cy, cx - 20, cy + 90);
        CHECK(h.view.widgetShown("page_slider_0"));
    }
    REQUIRE(h.view.widgetBounds("page_slider_0", x, y, w, hh));
    h.tapAt(x + 5, y + hh / 2);
    CHECK(h.backend.submitted == sent);

    // One step of the gain, then a slide
    const float start = h.backend.device().snapshot()->effects[3].params[0].value;
    h.tap("page_slider_0_plus");
    CHECK(h.backend.last.type == domain::CommandType::SetEffectParam);
    CHECK(h.backend.last.index == 3);
    CHECK(h.backend.last.param == 0);
    CHECK(h.backend.device().snapshot()->effects[3].params[0].value == doctest::Approx(start + 0.1f));
    slideFader(h, "page_slider_0", -0.3f);
    const float gain = h.backend.device().snapshot()->effects[3].params[0].value;
    CHECK(gain < start - 1.5f);
    CHECK(gain > start - 3.5f);
    CHECK(h.presenter.view().effectsTitle == "Crunch *");

    // More settings: the fourteen others come on the next pages, the last one works
    const int edits = h.backend.submitted;
    showSetting(h, "page_more");
    REQUIRE(h.view.widgetBounds("page_more", x, y, w, hh));
    slide(h, x + w / 2, y + hh / 2, x + w / 2, y + hh / 2 + 90);  // sliding over the button does not press it
    CHECK(h.presenter.view().effects[3].params.size() == 6);
    showSetting(h, "page_more");
    h.tap("page_more");
    CHECK(h.backend.submitted == edits);
    REQUIRE(h.presenter.view().effects[3].params.size() == 20);
    CHECK(h.view.widgetShown("page_slider_6"));  // still on the page of the button
    showSetting(h, "page_slider_19");
    checkScreenshot(h.view, "effects_amp_more");
    slideFader(h, "page_slider_19", 1.2f);  // Cab character fully right
    CHECK(h.backend.last.param == 19);
    CHECK(h.backend.device().snapshot()->effects[3].params[19].value > 4.5f);

    // Fewer settings closes them again
    showSetting(h, "page_more");
    h.tap("page_more");
    CHECK(h.presenter.view().effects[3].params.size() == 6);
    CHECK_FALSE(h.view.widgetBounds("page_slider_6", x, y, w, hh));
    CHECK(h.backend.device().snapshot()->effects[3].params[19].value > 4.5f);
}

TEST_CASE("revert and overwrite stay disabled until something is edited") {
    Harness h;
    h.tap("nav_effects");
    h.tap("effects_revert");
    h.tap("effects_overwrite");
    CHECK(h.backend.submitted == 0);
    CHECK(h.presenter.view().saveDialog == SaveDialog::None);

    openBlock(h, kGateRow);
    h.tap("page_switch");
    h.tap("page_back");
    h.backend.submitted = 0;
    h.tap("effects_revert");
    CHECK(h.backend.last.type == domain::CommandType::SelectPreset);
    CHECK_FALSE(h.backend.device().snapshot()->presetModified);
}

TEST_CASE("overwrite needs a confirmation by touch") {
    Harness h;
    h.tap("nav_effects");
    openBlock(h, kGateRow);
    h.tap("page_switch");
    h.tap("page_back");
    h.backend.submitted = 0;
    h.tap("effects_overwrite");
    CHECK(h.presenter.view().saveDialog == SaveDialog::ConfirmOverwrite);
    CHECK(h.backend.submitted == 0);

    // The dialog covers the screen: a tap outside its buttons reaches nothing underneath
    h.tapAt(20, 100);
    CHECK(h.backend.submitted == 0);
    CHECK(h.presenter.view().saveDialog == SaveDialog::ConfirmOverwrite);

    h.tap("overwrite_cancel");
    CHECK(h.presenter.view().saveDialog == SaveDialog::None);
    CHECK(h.backend.submitted == 0);

    h.tap("effects_overwrite");
    h.tap("overwrite_confirm");
    CHECK(h.backend.last.type == domain::CommandType::SavePreset);
    CHECK(h.presenter.view().saveDialog == SaveDialog::None);
    CHECK_FALSE(h.backend.device().snapshot()->presetModified);
    CHECK(h.presenter.view().message == "Saved Clean");
}

TEST_CASE("a copy is named on the on-screen keyboard") {
    Harness h;
    h.tap("nav_effects");
    openBlock(h, kGateRow);
    h.tap("page_switch");
    h.tap("page_back");
    h.tap("effects_clone");
    REQUIRE(h.presenter.view().saveDialog == SaveDialog::CloneName);
    CHECK(h.presenter.view().cloneName == "Clean 2");

    // Empty the field: the name is invalid and the save button does nothing
    for (int i = 0; i < 7; ++i) key(h, "<backspace>");
    CHECK(h.presenter.view().cloneName.empty());
    CHECK_FALSE(h.presenter.view().cloneNameValid);
    h.backend.submitted = 0;
    h.tap("clone_save");
    CHECK(h.backend.submitted == 0);
    CHECK(h.presenter.view().saveDialog == SaveDialog::CloneName);

    // Shift for a capital, back to lower case, a space, then the rest
    key(h, "ABC");
    key(h, "M");
    key(h, "abc");
    typeText(h, "y lead");
    CHECK(h.presenter.view().cloneName == "My lead");
    CHECK(h.presenter.view().cloneNameValid);
    checkScreenshot(h.view, "effects_clone_typed");

    h.tap("clone_save");
    CHECK(h.backend.last.type == domain::CommandType::ClonePreset);
    CHECK(h.backend.last.text == "My lead");
    CHECK(h.presenter.view().saveDialog == SaveDialog::None);
    CHECK(h.presenter.view().effectsTitle == "My lead");
    CHECK(h.presenter.view().message == "Saved as My lead");
}

TEST_CASE("the keyboard's OK key saves and its close key cancels") {
    {
        Harness h;
        h.tap("nav_effects");
        h.tap("effects_clone");
        key(h, "<ok>");
        CHECK(h.backend.last.type == domain::CommandType::ClonePreset);
        CHECK(h.backend.last.text == "Clean 2");
    }
    {
        Harness h;
        h.tap("nav_effects");
        h.tap("effects_clone");
        key(h, "<close>");
        CHECK(h.presenter.view().saveDialog == SaveDialog::None);
        CHECK(h.backend.submitted == 0);
    }
}

TEST_CASE("the keyboard offers digits and symbols and stops at the name limit") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.presets[0].name = std::string(64, 'x');
    Harness h({}, s);
    h.tap("nav_effects");
    h.tap("effects_clone");
    const std::string proposed = h.presenter.view().cloneName;
    CHECK(proposed.size() == 58);  // 56 characters kept, " 2" added

    // More letters than the 64 characters a preset name can hold: the field refuses the rest
    for (int i = 0; i < 10; ++i) key(h, "a");
    CHECK(h.presenter.view().cloneName.size() == 64);
    CHECK(h.presenter.view().cloneNameValid);

    for (int i = 0; i < 64; ++i) key(h, "<backspace>");
    key(h, "1#");
    typeText(h, "12");
    key(h, "abc");
    typeText(h, "x");
    CHECK(h.presenter.view().cloneName == "12x");
}

TEST_CASE("a read-only card refuses saving with a message") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.presetsWritable = false;
    Harness h({}, s);
    h.tap("nav_effects");
    h.tap("effects_clone");
    CHECK(h.presenter.view().saveDialog == SaveDialog::None);
    CHECK(h.presenter.view().message == "The card is read-only");
    CHECK(h.backend.submitted == 0);
}

TEST_CASE("the effects tab only exists with a guitar chain") {
    int guitarWidth = 0, audioWidth = 0, x = 0, y = 0, h2 = 0;
    {
        Harness h;
        REQUIRE(h.view.widgetBounds("nav_rooms", x, y, guitarWidth, h2));
    }
    {
        Harness h({}, testing::makeUiAudioState());
        REQUIRE(h.view.widgetBounds("nav_rooms", x, y, audioWidth, h2));
        h.presenter.showScreen(Screen::Effects);  // refused: the screen stays where it was
        h.step(20);
        CHECK(h.presenter.view().screen != Screen::Effects);
    }
    CHECK(audioWidth > guitarWidth);  // five buttons share the bar instead of six
}

TEST_CASE("the player tab appears with tracks and plays them by touch") {
    {
        Harness none;
        none.view.update(10);
        CHECK_FALSE(none.presenter.view().playerTab);
        none.tap("nav_presets");  // the bar still works without a player
        CHECK(none.presenter.view().screen == Screen::Presets);
    }
    Harness h(UiConfig{}, testing::makeUiPlayerState());
    h.tap("nav_player");
    REQUIRE(h.presenter.view().screen == Screen::Player);
    checkScreenshot(h.view, "player");

    h.tap("track_row_1");
    {
        const auto state = h.backend.device().snapshot();
        CHECK(state->player.state == domain::PlaybackState::Playing);
        CHECK(state->player.trackIndex == 1);
    }
    domain::PlayerState playing = h.backend.device().snapshot()->player;
    playing.positionMs = 62300;
    h.backend.device().setPlayer(playing);
    h.step(100);
    CHECK(h.presenter.view().playerTimeText == "1:02 / 2:05");
    checkScreenshot(h.view, "player_playing");

    h.tap("player_button");  // Stop
    CHECK(h.backend.device().snapshot()->player.state == domain::PlaybackState::Stopped);
    h.tap("player_button");  // Play the same track again
    CHECK(h.backend.device().snapshot()->player.state == domain::PlaybackState::Playing);
    CHECK(h.backend.device().snapshot()->player.trackIndex == 1);

    // Tapping the seek bar jumps there when the finger lifts
    int x = 0, y = 0, w = 0, hgt = 0;
    REQUIRE(h.view.widgetBounds("player_bar", x, y, w, hgt));
    h.tapAt(x + w * 3 / 4, y + hgt / 2);
    CHECK(h.backend.last.type == domain::CommandType::SeekTrack);
    CHECK(h.backend.last.index > 125000 * 70 / 100);
    CHECK(h.backend.last.index < 125000 * 80 / 100);
    CHECK(h.presenter.view().playerProgressPermille > 700);

    // The level slider acts on the track stream only
    slideFader(h, "track_slider", -0.8f);
    const auto state = h.backend.device().snapshot();
    REQUIRE(state->findStream(domain::kTrackStreamId));
    CHECK(state->findStream(domain::kTrackStreamId)->gainDb < -30.0f);
    CHECK(state->volumeDb == -12.0f);
}

TEST_CASE("a track that fails to play is reported on the player screen") {
    Harness h(UiConfig{}, testing::makeUiPlayerState());
    h.backend.playFailsWith = "tracks/Blues in A.mp3: not an MP3 file";
    h.tap("nav_player");
    h.tap("track_row_0");
    CHECK_FALSE(h.presenter.view().playerSeekable);
    {
        // Nothing is loaded: the bar does not answer
        int x = 0, y = 0, w = 0, hgt = 0;
        REQUIRE(h.view.widgetBounds("player_bar", x, y, w, hgt));
        const int submitted = h.backend.submitted;
        h.tapAt(x + w / 2, y + hgt / 2);
        CHECK(h.backend.submitted == submitted);
    }
    CHECK(h.presenter.view().playerStatusSeverity == Severity::Error);
    checkScreenshot(h.view, "player_error");
}

TEST_CASE("the player shows folders, records, loops, renames and deletes recordings") {
    Harness h(UiConfig{}, testing::makeUiRecorderState());
    h.tap("nav_player");
    REQUIRE(h.presenter.view().screen == Screen::Player);
    REQUIRE(h.presenter.view().tracks.size() == 4);  // the recordings folder, then the three files of the root
    CHECK(h.presenter.view().tracks[0].text == "recordings");
    CHECK(h.presenter.view().tracks[0].detail == "2 files");
    CHECK(h.presenter.view().recordAvailable);
    CHECK_FALSE(h.presenter.view().trackEditable);  // a backing track cannot be renamed

    h.tap("track_loop");
    CHECK(h.backend.device().snapshot()->player.loop);
    h.tap("track_record");
    CHECK(h.backend.device().snapshot()->recorder.recording);
    domain::RecorderState rec = h.backend.device().snapshot()->recorder;
    rec.elapsedMs = 83400;
    h.backend.device().setRecorder(rec);
    h.step(100);
    CHECK(h.presenter.view().recordText == "Stop 1:23");
    checkScreenshot(h.view, "player_recording");
    h.tap("track_record");
    CHECK_FALSE(h.backend.device().snapshot()->recorder.recording);

    h.tap("track_row_0");  // into the recordings folder
    CHECK(h.presenter.view().trackFolderText == "Files / recordings");
    REQUIRE(h.presenter.view().tracks.size() == 4);  // Back and three recordings
    CHECK(h.presenter.view().tracks[0].text == "Back");
    h.presenter.playTrackRow(3);  // Riff idea, below the visible part of the list
    h.step(10);
    CHECK(h.presenter.view().trackEditable);
    CHECK(h.presenter.view().playerLoop);
    checkScreenshot(h.view, "player_recordings");

    h.tap("track_rename");
    REQUIRE(h.presenter.view().saveDialog == SaveDialog::RenameTrack);
    CHECK(h.presenter.view().cloneName == "Riff idea");
    for (int i = 0; i < 9; ++i) key(h, "<backspace>");
    CHECK_FALSE(h.presenter.view().cloneNameValid);  // empty
    key(h, "ABC");
    key(h, "R");
    key(h, "abc");
    typeText(h, "iff idea ");
    key(h, "1#");
    key(h, "2");
    CHECK(h.presenter.view().cloneName == "Riff idea 2");
    CHECK(h.presenter.view().cloneNameValid);
    checkScreenshot(h.view, "rename_dialog");
    h.tap("clone_save");
    CHECK(h.backend.last.type == domain::CommandType::RenameTrack);
    CHECK(h.backend.last.text == "Riff idea 2");
    CHECK(h.presenter.view().message == "Renamed to Riff idea 2");

    h.presenter.playTrackRow(3);
    h.step(10);
    h.tap("track_delete");
    REQUIRE(h.presenter.view().saveDialog == SaveDialog::ConfirmDelete);
    CHECK(h.presenter.view().saveDialogText == "Delete Riff idea 2?");
    checkScreenshot(h.view, "delete_dialog");
    h.tap("overwrite_confirm");
    CHECK(h.backend.last.type == domain::CommandType::DeleteTrack);
    CHECK(h.presenter.view().tracks.size() == 3);
}

TEST_CASE("the seven tabs fit the portrait panel") {
    UiConfig portrait;
    portrait.width = 480;
    portrait.height = 640;
    Harness h(portrait, testing::makeUiPlayerState());
    h.tap("nav_player");
    h.tap("track_row_2");
    checkScreenshot(h.view, "player_portrait");
    // Every tab is inside the panel
    for (const char* name : {"nav_home", "nav_presets", "nav_effects", "nav_player", "nav_rooms", "nav_volume", "nav_settings"}) {
        int x = 0, y = 0, w = 0, hgt = 0;
        REQUIRE_MESSAGE(h.view.widgetBounds(name, x, y, w, hgt), name);
        CHECK(x >= 0);
        CHECK(x + w <= 480);
        CHECK(w >= 55);
    }
}

namespace {

domain::TunerState heardNote(int note, int octave, float cents, float hz) {
    domain::TunerState t;
    t.voiced = true;
    t.note = note;
    t.octave = octave;
    t.cents = cents;
    t.frequencyHz = hz;
    return t;
}

}  // namespace

TEST_CASE("the tuner screen matches the references and its bubble follows the pitch") {
    Harness h;
    checkScreenshot(h.view, "home");  // the Tuner button is part of the home screen
    h.tap("home_tuner");
    REQUIRE(h.presenter.view().screen == Screen::Tuner);
    CHECK(h.backend.device().snapshot()->tuner.active);
    checkScreenshot(h.view, "tuner_idle");

    auto bubbleSize = [&] {
        int x = 0, y = 0, w = 0, hgt = 0;
        REQUIRE(h.view.widgetBounds("tuner_bubble", x, y, w, hgt));
        return w;
    };
    int ringW = 0;
    {
        int x = 0, y = 0, hgt = 0;
        REQUIRE(h.view.widgetBounds("tuner_ring", x, y, ringW, hgt));
    }
    CHECK(bubbleSize() == ringW);

    h.backend.device().setTunerReading(heardNote(4, 2, -30.0f, 80.9f));
    h.step(50);
    const int flat = bubbleSize();
    CHECK(flat < ringW);
    checkScreenshot(h.view, "tuner_flat");

    h.backend.device().setTunerReading(heardNote(4, 2, 0.0f, 82.41f));
    h.step(50);
    CHECK(bubbleSize() == ringW);
    checkScreenshot(h.view, "tuner_in_tune");

    h.backend.device().setTunerReading(heardNote(4, 2, 30.0f, 83.9f));
    h.step(50);
    CHECK(bubbleSize() > ringW);
    checkScreenshot(h.view, "tuner_sharp");

    // Any tab leaves the tuner and stops it
    h.tap("nav_volume");
    CHECK(h.presenter.view().screen == Screen::Volume);
    CHECK_FALSE(h.backend.device().snapshot()->tuner.active);
}

TEST_CASE("the tuner fits the portrait panel and has no button in the audio mode") {
    UiConfig portrait;
    portrait.width = 480;
    portrait.height = 640;
    {
        Harness h(portrait);
        h.tap("home_tuner");
        h.backend.device().setTunerReading(heardNote(11, 3, 12.0f, 249.0f));
        h.step(50);
        checkScreenshot(h.view, "tuner_portrait");
    }
    // A hidden button keeps its position; touching that spot must not open the tuner
    Harness audio({}, testing::makeUiAudioState());
    CHECK_FALSE(audio.presenter.view().tunerAvailable);
    int x = 0, y = 0, w = 0, hgt = 0;
    if (audio.view.widgetBounds("home_tuner", x, y, w, hgt)) audio.tapAt(x + w / 2, y + hgt / 2);
    CHECK(audio.presenter.view().screen == Screen::Home);
    CHECK(audio.backend.submitted == 0);
}

TEST_CASE("presets in folders and the library are browsed by touch") {
    Harness h({}, testing::makeUiLibraryState());
    h.backend.foldersOpenable = true;
    h.step(50);
    h.tap("nav_presets");
    // Starts in Blues/Live, where the active preset is; Back goes up to Blues
    h.tap("preset_row_0");
    h.step(50);
    checkScreenshot(h.view, "presets_folders");
    h.tap("presets_open_folder");
    REQUIRE(h.backend.openedFolders.size() == 1);
    CHECK(h.backend.openedFolders[0] == "presets");
    CHECK(h.backend.submitted == 0);

    h.tap("nav_effects");
    h.tap("block_3");
    h.tap("page_file");
    h.step(3100);  // the toast of the folder button is gone
    CHECK(h.presenter.view().screen == Screen::Library);
    checkScreenshot(h.view, "library");
    // Back to the root of the models, then the Fender folder and its model
    h.tap("library_row_0");
    h.tap("library_row_1");
    h.tap("library_row_1");
    CHECK(h.backend.last.type == domain::CommandType::SetModel);
    CHECK(h.backend.last.text == "models/Fender/Twin.nam");
    CHECK(h.presenter.view().screen == Screen::EffectPage);  // back on the amp's page
}

TEST_CASE("on a computer the player opens the folder of the audio files") {
    Harness h({}, testing::makeUiRecorderState());
    h.backend.foldersOpenable = true;
    h.step(50);
    h.tap("nav_player");
    CHECK(h.presenter.view().trackFolderText == "Files");
    h.tap("tracks_open_folder");
    h.tap("track_row_0");  // the recordings folder
    CHECK(h.presenter.view().trackFolderText == "Files / recordings");
    h.tap("tracks_open_folder");
    CHECK(h.backend.openedFolders == std::vector<std::string>{"tracks", "recordings"});
}

TEST_CASE("the empty player and rooms screens say what to do in their middle") {
    domain::DeviceState state = testing::makeUiRecorderState();
    state.tracks.clear();
    state.player = {};
    state.roomsEditable = true;
    state.rooms.clear();
    state.roomIndex = -1;
    state.connection = domain::ConnectionState::Disconnected;
    {
        Harness h({}, state);
        h.tap("nav_player");
        CHECK(h.view.widgetShown("player_empty"));
        CHECK_FALSE(h.view.widgetShown("player_empty_open"));  // no file browser on the device
        checkScreenshot(h.view, "player_empty");
        h.tap("nav_rooms");
        CHECK_FALSE(h.view.widgetShown("room_create"));
        checkScreenshot(h.view, "rooms_empty");
        h.tap("rooms_empty_join");
        CHECK(h.presenter.view().saveDialog == SaveDialog::RoomCode);
        h.tap("clone_cancel");
        h.tap("rooms_empty_create");
        CHECK(h.backend.last.type == domain::CommandType::CreateRoom);
    }
    Harness computer({}, state);
    computer.backend.foldersOpenable = true;
    computer.step(50);
    computer.tap("nav_player");
    checkScreenshot(computer.view, "player_empty_computer");
    computer.tap("player_empty_open");
    CHECK(computer.backend.openedFolders == std::vector<std::string>{"tracks"});
    // The lists come back with their first entry
    Harness filled({}, testing::makeUiRecorderState());
    filled.tap("nav_player");
    CHECK_FALSE(filled.view.widgetShown("player_empty"));
    CHECK(filled.view.widgetShown("track_list"));
}

TEST_CASE("without a card the player asks for one and has no controls") {
    domain::DeviceState state = testing::makeUiDeviceState();
    state.recorder.cardMissing = true;
    Harness h({}, state);
    h.tap("nav_player");
    REQUIRE(h.presenter.view().screen == Screen::Player);
    CHECK(h.view.widgetShown("player_empty"));
    CHECK_FALSE(h.view.widgetShown("player_card"));
    checkScreenshot(h.view, "player_no_card");
}

TEST_CASE("the folder buttons are hidden on the device") {
    Harness h({}, testing::makeUiLibraryState());
    h.tap("nav_presets");
    int x = 0, y = 0, w = 0, hh = 0;
    REQUIRE(h.view.widgetBounds("presets_open_folder", x, y, w, hh));
    h.tapAt(x + w / 2, y + hh / 2);
    CHECK(h.backend.openedFolders.empty());
}

TEST_CASE("the audio devices of a standalone node are chosen from Settings") {
    Harness h;
    h.backend.audioSelectable = true;
    h.tap("nav_settings");
    h.step(50);
    checkScreenshot(h.view, "settings_audio");
    h.tap("audio_settings");
    h.step(50);
    CHECK(h.presenter.view().screen == Screen::Audio);
    h.tap("audio_tab_input");
    h.tap("audio_row_3");  // the 4-channel interface
    h.step(3100);          // the toast is gone
    checkScreenshot(h.view, "audio_devices");
    h.tap("audio_channel_up");
    CHECK(h.backend.lastAudio.inputChannel == 1);
    CHECK(h.backend.lastAudio.input == "Interface 4x4");
    h.tap("audio_back");
    CHECK(h.presenter.view().screen == Screen::Settings);
}

TEST_CASE("Settings lists the open source licenses of the build and shows each text") {
    Harness h;
    h.tap("nav_settings");
    h.tap("licenses");
    h.step(50);
    CHECK(h.presenter.view().screen == Screen::Licenses);
    checkScreenshot(h.view, "licenses");
    h.tap("license_row_0");  // AoO: the first of every build
    h.step(50);
    CHECK(h.presenter.view().licenseText.find("Winfried Ritsch") != std::string::npos);
    checkScreenshot(h.view, "license_text");
    h.tap("licenses_back");
    CHECK(h.presenter.view().licenseText.empty());
    h.tap("licenses_back");
    CHECK(h.presenter.view().screen == Screen::Settings);
}

TEST_CASE("the device itself has no audio device button") {
    Harness h;
    h.tap("nav_settings");
    int x = 0, y = 0, w = 0, hh = 0;
    REQUIRE(h.view.widgetBounds("audio_settings", x, y, w, hh));
    h.tapAt(x + w / 2, y + hh / 2);
    CHECK(h.presenter.view().screen == Screen::Settings);
}

TEST_CASE("without rooms the header, Home and the tabs leave the network out") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.rooms.clear();
    s.roomIndex = -1;
    s.connection = domain::ConnectionState::Disconnected;
    Harness h({}, s);
    checkScreenshot(h.view, "home_no_rooms");
    int x = 0, y = 0, w = 0, hh = 0;
    REQUIRE(h.view.widgetBounds("nav_rooms", x, y, w, hh));
    h.tapAt(x + w / 2, y + hh / 2);
    CHECK(h.presenter.view().screen == Screen::Home);
}

TEST_CASE("a sequencer's steps are added by touch on its page") {
    Harness h({}, testing::makeUiSequencerState());
    h.tap("nav_effects");
    CHECK(h.presenter.view().chainBeforeAmp[2].title == "Sequencer");
    h.tap("block_2");
    REQUIRE(h.presenter.view().screen == Screen::EffectPage);
    checkScreenshot(h.view, "effects_sequencer");
    int x = 0, y = 0, w = 0, hh = 0;
    CHECK_FALSE(h.view.widgetBounds("page_slider_9", x, y, w, hh));  // four steps used: sliders 0 to 8
    h.tap("page_add_step");
    CHECK(h.backend.last.type == domain::CommandType::SetEffectParam);
    CHECK(h.backend.last.param == 2);
    CHECK(h.backend.device().snapshot()->effects[2].params[2].value == 5.0f);
    REQUIRE(h.view.widgetBounds("page_slider_9", x, y, w, hh));  // the fifth step is there
    h.tap("page_remove_step");
    CHECK(h.backend.device().snapshot()->effects[2].params[2].value == 4.0f);

    // Its tempo by taps
    h.tap("page_tap");
    h.step(400);
    h.tap("page_tap");
    CHECK(h.backend.last.param == 0);
    CHECK(h.backend.last.value > 100.0f);
    CHECK(h.backend.last.value < 160.0f);
}

TEST_CASE("a health counter that changes redraws its label, not the screen") {
    std::vector<uint16_t> band(640 * 16);
    long pixels = 0;
    UiConfig config;
    config.bandBuffer = band.data();
    config.bandPixels = static_cast<uint32_t>(band.size());
    config.flushBand = [&](int x1, int y1, int x2, int y2, const uint16_t*) { pixels += long(x2 - x1 + 1) * (y2 - y1 + 1); };
    Harness h(config);
    h.backend.health_.available = true;
    for (const char* nav : {"nav_home", "nav_effects", "nav_presets", "nav_settings"}) {
        CAPTURE(nav);
        h.tap(nav);
        h.step(1000);
        h.backend.health_.deadlineMisses += 7;  // Home's audio indicator: "Audio: 7 late blocks (10 s)"
        pixels = 0;
        h.step(600);
        // LVGL invalidates an object at every style set; the view used to restyle the nav bar and every list row (37k pixels
        // on Home, 166k on Presets), which on the P4 slowed the audio core through the shared L2 cache
        CHECK(pixels <= (std::string(nav) == "nav_home" ? 640 * 16 : 0));
    }
}

TEST_CASE("a pedal shows its firmware update in settings and asks before installing it") {
    Harness h;
    h.tap("nav_settings");
    CHECK_FALSE(h.view.widgetShown("update"));
    h.backend.update.supported = true;
    h.backend.update.state = UpdateInfo::State::Available;
    h.backend.update.version = "0.2.0";
    h.step(600);
    REQUIRE(h.view.widgetShown("update"));
    checkScreenshot(h.view, "settings_update");
    h.tap("update");
    CHECK(h.presenter.view().saveDialog == SaveDialog::ConfirmUpdate);
    CHECK(h.backend.updateInstalls == 0);
    checkScreenshot(h.view, "settings_update_confirm");
}

namespace {

UiConfig computerWindow(uint32_t width, uint32_t height, float density) {
    UiConfig c;
    c.width = static_cast<uint32_t>(static_cast<float>(width) * density);
    c.height = static_cast<uint32_t>(static_cast<float>(height) * density);
    c.density = density;
    c.scrollLists = true;
    return c;
}

// The widget is on screen, whole
void checkInside(const Harness& h, const std::string& name) {
    int x = 0, y = 0, w = 0, t = 0;
    REQUIRE_MESSAGE(h.view.widgetBounds(name, x, y, w, t), "no widget named " << name);
    CHECK_MESSAGE(h.view.widgetShown(name), name);
    CHECK_MESSAGE((x >= 0 && y >= 0 && x + w <= static_cast<int>(h.view.width()) && y + t <= static_cast<int>(h.view.height())), name << " at " << x << "," << y << " " << w << "x" << t);
}

}  // namespace

TEST_CASE("a large window keeps the chain above the page of the open block") {
    Harness h(computerWindow(1200, 700, 2.0f));
    h.tap("nav_effects");
    // The amp's page opens by itself, and there is nothing to go back to
    REQUIRE(h.presenter.view().screen == Screen::EffectPage);
    CHECK(h.presenter.view().pageTitle == "Amp");
    CHECK(h.view.widgetShown("block_0"));
    CHECK_FALSE(h.view.widgetShown("page_back"));
    checkScreenshot(h.view, "window_effects");

    // Another block is one touch away, an empty place opens the picker under the chain
    h.tap("block_1");
    CHECK(h.presenter.view().pageEffect == 1);
    h.tap("block_2");
    REQUIRE(h.presenter.view().screen == Screen::EffectPicker);
    CHECK(h.presenter.view().openBlock == 2);
    h.tap("picker_category_1");
    h.tap("picker_model_0");
    CHECK(h.presenter.view().pageTitle == "Delay - Single");
    h.step(4000);  // the message goes away

    // A long touch works with the page open; the page of the stage that moved comes back
    hold(h, "block_2");
    REQUIRE(h.presenter.view().moving);
    checkInside(h, "move_done");
    h.tap("move_forward");
    h.tap("move_done");
    CHECK_FALSE(h.presenter.view().moving);
    CHECK(h.presenter.view().screen == Screen::EffectPage);
    CHECK(h.presenter.view().pageTitle == "Delay - Single");
    h.tap("page_remove");
    CHECK(h.presenter.view().pageTitle == "Amp");
}

TEST_CASE("the longest chain fits in every wide layout") {
    for (const auto& size : {std::pair{1200u, 700u}, std::pair{1200u, 540u}, std::pair{900u, 640u}, std::pair{1600u, 1000u}}) {
        for (const float density : {1.0f, 1.25f, 2.0f}) {
            CAPTURE(size.first);
            CAPTURE(density);
            Harness h(computerWindow(size.first, size.second, density));
            h.presenter.showScreen(Screen::Effects);
            // 14 blocks, the node's most: the test device keeps a free place after the stages, so three and that place on each side
            for (int places = 0; places < 6; ++places) {
                int add = -1;
                for (const ChainBlock& b : places < 3 ? h.presenter.view().chainBeforeAmp : h.presenter.view().chainAfterAmp) {
                    if (b.add) add = b.effect;
                }
                REQUIRE(add >= 0);
                h.presenter.openEffectBlock(add);
                h.presenter.pickCategory(1);
                h.presenter.pickModel(0);
            }
            h.step(100);
            REQUIRE(h.presenter.view().chainBeforeAmp.size() + h.presenter.view().chainAfterAmp.size() == 14);
            for (int i = 0; i < 14; ++i) checkInside(h, "block_" + std::to_string(i));
            checkInside(h, "page_type");
            // The page starts under the chain
            int x = 0, y = 0, w = 0, t = 0, px = 0, py = 0, pw = 0, pt = 0;
            REQUIRE(h.view.widgetBounds("block_13", x, y, w, t));
            REQUIRE(h.view.widgetBounds("page_title", px, py, pw, pt));
            CHECK(y + t <= py);
        }
    }
}

TEST_CASE("a window that changes size keeps what it shows") {
    Harness h(computerWindow(1200, 700, 1.0f));
    h.tap("nav_effects");
    h.tap("block_1");
    const std::string title = h.presenter.view().pageTitle;
    for (const auto& c : {computerWindow(640, 480, 1.0f), computerWindow(640, 480, 2.0f), computerWindow(1000, 700, 1.5f), computerWindow(640, 480, 0.5f), computerWindow(1200, 700, 1.0f)}) {
        const uint64_t before = h.view.frames();
        h.view.resize(c.width, c.height, c.density);
        CHECK(h.view.frames() > before);  // drawn before it returns
        CHECK(h.view.width() == c.width);
        CHECK(h.presenter.view().pageTitle == title);
        h.step(50);
        checkInside(h, "page_title");
        checkInside(h, "nav_settings");
        // Back to the chain where the page has the whole screen
        CHECK(h.view.widgetShown("page_back") == (static_cast<float>(c.width) / c.density < 900.0f));
    }
    const uint64_t still = h.view.frames();
    h.view.resize(h.view.width(), h.view.height(), 1.0f);
    CHECK(h.view.frames() == still);

    // A name being typed survives too, and no size leaves memory behind in LVGL's pool
    h.tap("effects_clone");
    h.presenter.setCloneName("My copy");
    size_t total = 0, peakBefore = 0, peakAfter = 0;
    const auto cycle = [&] {
        for (const float density : {1.0f, 1.25f, 1.5f, 2.0f}) {
            h.view.resize(static_cast<uint32_t>(1200 * density), static_cast<uint32_t>(700 * density), density);
            h.step(20);
        }
    };
    cycle();
    cycle();
    UiView::poolUsage(total, peakBefore);
    for (int i = 0; i < 20; ++i) cycle();
    UiView::poolUsage(total, peakAfter);
    CHECK(h.presenter.view().cloneName == "My copy");
    CHECK(h.view.widgetShown("clone_save"));
    CHECK(peakAfter < peakBefore + 64 * 1024);
    CHECK(peakAfter < total / 2);
}

TEST_CASE("the lists of a computer's window scroll under a trackpad") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.presets.clear();
    for (int i = 0; i < 40; ++i) s.presets.push_back({"p" + std::to_string(i), "Preset " + std::to_string(i + 1), ""});
    s.presetIndex = 20;
    Harness h(computerWindow(1200, 700, 2.0f), s);
    h.tap("nav_presets");
    h.step(50);
    CHECK_FALSE(h.view.widgetShown("preset_list_down"));
    int lx = 0, ly = 0, lw = 0, lh = 0;
    REQUIRE(h.view.widgetBounds("preset_list", lx, ly, lw, lh));
    const int mx = lx + lw / 2, my = ly + lh / 2;
    const auto top = [&](int row) {
        int x = 0, y = 0, w = 0, t = 0;
        REQUIRE(h.view.widgetBounds("preset_row_" + std::to_string(row), x, y, w, t));
        return y;
    };
    // Opens on the active preset
    CHECK(top(20) >= ly);
    CHECK(top(20) < ly + lh);

    // Fractions of a pixel add up, and the first and last rows are the ends
    const int before = top(20);
    for (int i = 0; i < 10; ++i) h.view.scroll(mx, my, -2.5f);
    CHECK(top(20) == before - 25);
    h.view.scroll(mx, my, 100000.0f);
    CHECK(top(0) == ly);
    h.view.scroll(mx, my, -100000.0f);
    CHECK(top(39) < ly + lh);
    CHECK(top(39) > ly + lh / 2);
    const int end = top(39);
    h.step(3000);  // refreshes leave the list where it is
    CHECK(top(39) == end);

    // Elsewhere than on a list nothing moves; a row reached by scrolling is the one touched
    h.view.scroll(20, my, 500.0f);
    CHECK(top(39) == end);
    h.tap("preset_row_39");
    CHECK(h.presenter.view().presets[39].selected);
    CHECK(top(39) == end);

    // A drag scrolls too, and chooses nothing
    h.tap("preset_row_39");
    const int grabbed = top(39);
    slide(h, mx, my, mx, my + 300);
    h.step(1000);
    CHECK(top(39) > grabbed + 200);
}

TEST_CASE("the settings of an effect scroll in a low window and More settings keeps the place") {
    // Under the height of the wide layout: the page has the whole, low, screen
    Harness h(computerWindow(1000, 380, 1.0f), testing::makeUiKnobAmpState());
    openBlock(h, 3);
    int lx = 0, ly = 0, lw = 0, lh = 0, x = 0, y = 0, w = 0, t = 0;
    REQUIRE(h.view.widgetBounds("page_list", lx, ly, lw, lh));
    const int mx = lx + lw / 2, my = ly + lh / 2;
    const int sent = h.backend.submitted;
    h.view.scroll(mx, my, -100000.0f);
    REQUIRE(h.view.widgetBounds("page_slider_0", x, y, w, t));
    const int scrolled = y;
    CHECK(scrolled < ly);
    h.tap("page_more");
    REQUIRE(h.view.widgetBounds("page_slider_6", x, y, w, t));  // the others are there
    REQUIRE(h.view.widgetBounds("page_slider_0", x, y, w, t));
    CHECK(y == scrolled);
    h.view.scroll(mx, my, -100000.0f);
    REQUIRE(h.view.widgetBounds("page_slider_0", x, y, w, t));
    CHECK(y < scrolled);
    CHECK(h.backend.submitted == sent);  // scrolling over the sliders changed no setting
    // Another effect starts at its top
    h.tap("page_back");
    h.tap("block_1");
    REQUIRE(h.view.widgetBounds("page_list", lx, ly, lw, lh));
    REQUIRE(h.view.widgetBounds("page_slider_0", x, y, w, t));
    CHECK(y >= ly);
}

TEST_CASE("a long effect name is not cut in two in its block") {
    for (const bool computer : {false, true}) {
        CAPTURE(computer);
        domain::DeviceState s = testing::makeUiDeviceState();
        s.effectTypes.push_back({"screamer", "Screamer", "drive", "Drive", "Screamer"});
        Harness h(computer ? computerWindow(1200, 700, 1.25f) : UiConfig{}, s);
        h.presenter.showScreen(Screen::Effects);
        int x = 0, y = 0, narrow = 0, wide = 0, t = 0;
        const float density = computer ? 1.25f : 1.0f;
        for (int stages = 0; stages < 6; ++stages) {
            int add = -1;
            for (const ChainBlock& b : stages < 3 ? h.presenter.view().chainBeforeAmp : h.presenter.view().chainAfterAmp) {
                if (b.add) add = b.effect;
            }
            REQUIRE(h.backend.submit(domain::Command::setEffectType(add, "screamer")) == domain::CommandStatus::Ok);
            h.step(600);
            REQUIRE(h.view.widgetBounds("block_title_2", x, y, narrow, t));
            CHECK(static_cast<float>(t) < 22.0f * density);  // one line
            if (stages == 0) wide = narrow;
        }
        // In a large window a short chain has wider blocks than a full one; the pedal's never change
        CHECK((wide > narrow) == computer);
    }
}

TEST_CASE("The code of a preset is typed on a pad of ten digits") {
    Harness h;
    h.backend.download.supported = true;
    h.step(600);
    h.tap("nav_presets");
    REQUIRE(h.view.widgetShown("presets_get"));
    checkScreenshot(h.view, "presets_get");
    h.tap("presets_get");
    REQUIRE(h.presenter.view().saveDialog == SaveDialog::PresetCode);
    typeText(h, "4829137");
    key(h, "<backspace>");
    typeText(h, "3");
    CHECK(h.presenter.view().cloneName == "482913");
    int x = 0, y = 0, w = 0, hh = 0;
    CHECK_FALSE(h.view.keyboardKeyBounds("A", x, y, w, hh));
    h.step(50);
    checkScreenshot(h.view, "presets_code");
    h.tap("clone_save");
    CHECK(h.backend.downloadCode == "482913");
}
