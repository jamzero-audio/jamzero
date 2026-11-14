#include "audionode/ui/ui_view.hpp"

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

#include "lvgl.h"

namespace audionode::ui {

namespace {

struct Palette {
    uint32_t background, surface, surfaceRaised, text, textDim, accent, accentText, ok, warning, error;
};

constexpr Palette kDark = {0x0E1116, 0x1A1F27, 0x2A323E, 0xE8ECF1, 0x8A94A3, 0x3DA5FF, 0x06121F, 0x39C26A, 0xF2B233, 0xE5534B};
constexpr Palette kLight = {0xF2F4F7, 0xFFFFFF, 0xDDE3EA, 0x14181F, 0x5C6675, 0x1F7AE0, 0xFFFFFF, 0x1E9E52, 0xC98A00, 0xCC3B33};

enum class IntentType : uint8_t { Screen, PresetRow, PresetConfirm, PresetCancel, Room, Volume, Gain, Mute, Mode, StreamGain, StreamMute };

// `value` is the row or screen it applies to, `arg` the level or state for the stream controls
struct Intent {
    IntentType type;
    int value;
    int arg = 0;
};

}  // namespace

struct UiView::Impl {
    // What a callback does when LVGL calls it; lives as long as the widget it belongs to
    struct Hook {
        Impl* impl;
        IntentType type;
        int value;
    };

    struct RowWidgets {
        lv_obj_t* box = nullptr;
        lv_obj_t* text = nullptr;
        lv_obj_t* detail = nullptr;
    };

    // A scrollable list that is rebuilt only when its row texts change; other changes restyle the rows in place
    struct List {
        lv_obj_t* container = nullptr;
        std::string signature;
        std::vector<RowWidgets> rows;
        std::vector<std::unique_ptr<Hook>> hooks;
    };

    UiPresenter& presenter;
    UiConfig config;
    Palette colors;

    std::vector<uint32_t> frame;
    lv_display_t* display = nullptr;
    lv_indev_t* pointerDevice = nullptr;
    uint32_t nowMs = 0;
    bool flushed = false;
    int pointerX = 0;
    int pointerY = 0;
    bool pointerDown = false;

    std::vector<Intent> intents;
    std::vector<std::unique_ptr<Hook>> staticHooks;
    std::map<std::string, lv_obj_t*> named;
    uint64_t appliedVersion = 0;
    bool applied = false;

    lv_obj_t* screens[kScreenCount] = {};
    lv_obj_t* navButtons[kNavCount] = {};
    lv_obj_t* navLabels[kNavCount] = {};

    // Header
    lv_obj_t* deviceLabel = nullptr;
    lv_obj_t* modeLabel = nullptr;
    lv_obj_t* connectionDot = nullptr;
    lv_obj_t* connectionLabel = nullptr;
    // Home
    lv_obj_t* presetNumberLabel = nullptr;
    lv_obj_t* presetNameLabel = nullptr;
    lv_obj_t* roomLabel = nullptr;
    lv_obj_t* volumeLabel = nullptr;
    lv_obj_t* homeGainLabel = nullptr;
    lv_obj_t* volumeBar = nullptr;
    lv_obj_t* audioDot = nullptr;
    lv_obj_t* audioLabel = nullptr;
    lv_obj_t* networkDot = nullptr;
    lv_obj_t* networkLabel = nullptr;
    // Presets / Rooms
    List presetList;
    lv_obj_t* confirmBar = nullptr;
    lv_obj_t* confirmLabel = nullptr;
    List roomList;
    lv_obj_t* roomStatusLabel = nullptr;
    // Volume
    lv_obj_t* gainValueLabel = nullptr;
    lv_obj_t* gainSlider = nullptr;
    lv_obj_t* gainMinLabel = nullptr;
    lv_obj_t* gainMaxLabel = nullptr;
    lv_obj_t* volumeBigLabel = nullptr;
    lv_obj_t* volumeSlider = nullptr;
    lv_obj_t* volumeMinLabel = nullptr;
    lv_obj_t* volumeMaxLabel = nullptr;
    lv_obj_t* muteSwitch = nullptr;
    // Mix
    List mixList;
    struct StreamWidgets {
        lv_obj_t* gainLabel = nullptr;
        lv_obj_t* slider = nullptr;
        lv_obj_t* mute = nullptr;
        lv_obj_t* muteLabel = nullptr;
    };
    lv_obj_t* mixStatusLabel = nullptr;
    std::string mixSignature;
    std::vector<StreamWidgets> streamWidgets;
    // Settings
    List modeList;
    lv_obj_t* infoBox = nullptr;
    std::string infoSignature;
    // Feedback
    lv_obj_t* toast = nullptr;
    lv_obj_t* toastLabel = nullptr;

    static constexpr int32_t kNavHeight = 72;
    static Impl* active;

    Impl(UiPresenter& p, UiConfig c) : presenter(p), config(c), colors(c.theme == Theme::Dark ? kDark : kLight) {}

    // --- LVGL callbacks ---
    static uint32_t tickCallback() { return active ? active->nowMs : 0; }

    static void flushCallback(lv_display_t* disp, const lv_area_t*, uint8_t*) {
        if (active) active->flushed = true;
        lv_display_flush_ready(disp);
    }

    static void readCallback(lv_indev_t*, lv_indev_data_t* data) {
        data->point.x = active ? active->pointerX : 0;
        data->point.y = active ? active->pointerY : 0;
        data->state = active && active->pointerDown ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    }

    static void clickCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(hook->type, hook->value);
    }

    static void sliderCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(hook->type, static_cast<int>(lv_slider_get_value(lv_event_get_target_obj(e))));
    }

    static void streamSliderCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(hook->type, hook->value, static_cast<int>(lv_slider_get_value(lv_event_get_target_obj(e))));
    }

    static void switchCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(IntentType::Mute, lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED) ? 1 : 0);
    }

    // Callbacks only record what happened; the presenter is called after LVGL returned, so widgets can be rebuilt safely
    void queue(IntentType type, int value, int arg = 0) {
        if (type == IntentType::Volume || type == IntentType::Gain || type == IntentType::Mute) {
            for (Intent& i : intents) {
                if (i.type == type) {
                    i.value = value;
                    return;
                }
            }
        }
        if (type == IntentType::StreamGain) {
            for (Intent& i : intents) {
                if (i.type == type && i.value == value) {
                    i.arg = arg;
                    return;
                }
            }
        }
        intents.push_back({type, value, arg});
    }

    Hook* makeStaticHook(IntentType type, int value) {
        staticHooks.push_back(std::make_unique<Hook>(Hook{this, type, value}));
        return staticHooks.back().get();
    }

    // --- Widget helpers ---
    lv_color_t color(uint32_t hex) const { return lv_color_hex(hex); }

    uint32_t severityColor(Severity s) const {
        switch (s) {
            case Severity::Ok: return colors.ok;
            case Severity::Warning: return colors.warning;
            case Severity::Error: return colors.error;
            case Severity::Neutral: break;
        }
        return colors.textDim;
    }

    static void setText(lv_obj_t* label, const std::string& text) {
        if (std::strcmp(lv_label_get_text(label), text.c_str()) != 0) lv_label_set_text(label, text.c_str());
    }

    void setDot(lv_obj_t* dot, Severity s) { lv_obj_set_style_bg_color(dot, color(severityColor(s)), 0); }

    // Transparent flex container without the theme's border, padding or scrolling
    lv_obj_t* box(lv_obj_t* parent, lv_flex_flow_t flow, int32_t gap = 0) {
        lv_obj_t* o = lv_obj_create(parent);
        lv_obj_remove_style_all(o);
        lv_obj_set_scrollable(o, false);
        lv_obj_set_flex_flow(o, flow);
        lv_obj_set_style_pad_gap(o, gap, 0);
        return o;
    }

    lv_obj_t* label(lv_obj_t* parent, const lv_font_t* font, uint32_t hex, const char* text = "") {
        lv_obj_t* l = lv_label_create(parent);
        lv_obj_set_style_text_font(l, font, 0);
        lv_obj_set_style_text_color(l, color(hex), 0);
        lv_label_set_text(l, text);
        return l;
    }

    lv_obj_t* dot(lv_obj_t* parent, int32_t size) {
        lv_obj_t* d = lv_obj_create(parent);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, size, size);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(d, color(colors.textDim), 0);
        return d;
    }

    lv_obj_t* card(lv_obj_t* parent) {
        lv_obj_t* c = box(parent, LV_FLEX_FLOW_ROW, 10);
        lv_obj_set_height(c, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(c, color(colors.surface), 0);
        lv_obj_set_style_radius(c, 12, 0);
        lv_obj_set_style_pad_all(c, 14, 0);
        lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        return c;
    }

    // Small caption above a value
    lv_obj_t* field(lv_obj_t* parent, const char* caption, const lv_font_t* valueFont, lv_obj_t** value) {
        lv_obj_t* col = box(parent, LV_FLEX_FLOW_COLUMN, 2);
        lv_obj_set_size(col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        label(col, &lv_font_montserrat_12, colors.textDim, caption);
        *value = label(col, valueFont, colors.text);
        return col;
    }

    lv_obj_t* button(lv_obj_t* parent, const char* text, bool primary, Hook* hook, lv_obj_t** textOut = nullptr) {
        lv_obj_t* b = lv_button_create(parent);
        lv_obj_remove_style_all(b);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(b, color(primary ? colors.accent : colors.surfaceRaised), 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_70, LV_STATE_PRESSED);
        lv_obj_set_style_radius(b, 10, 0);
        lv_obj_set_style_pad_hor(b, 18, 0);
        lv_obj_set_style_pad_ver(b, 12, 0);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t* l = label(b, &lv_font_montserrat_16, primary ? colors.accentText : colors.text, text);
        if (textOut) *textOut = l;
        lv_obj_add_event_cb(b, clickCallback, LV_EVENT_CLICKED, hook);
        return b;
    }

    void name(const std::string& n, lv_obj_t* o) { named[n] = o; }

    // --- Build ---
    void build() {
        const int32_t w = static_cast<int32_t>(config.width);
        const int32_t h = static_cast<int32_t>(config.height);
        const int32_t headerH = 56;
        const int32_t navH = kNavHeight;
        const int32_t contentH = h - headerH - navH;

        lv_obj_t* root = lv_screen_active();
        lv_obj_set_scrollable(root, false);
        lv_obj_set_style_bg_color(root, color(colors.background), 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);

        buildHeader(root, w, headerH);
        for (int i = 0; i < kScreenCount; ++i) {
            lv_obj_t* s = box(root, LV_FLEX_FLOW_COLUMN, 12);
            lv_obj_set_pos(s, 0, headerH);
            lv_obj_set_size(s, w, contentH);
            lv_obj_set_style_pad_all(s, 16, 0);
            screens[i] = s;
        }
        buildHome(screens[static_cast<int>(Screen::Home)]);
        buildPresets(screens[static_cast<int>(Screen::Presets)]);
        buildRooms(screens[static_cast<int>(Screen::Rooms)]);
        buildVolume(screens[static_cast<int>(Screen::Volume)]);
        buildSettings(screens[static_cast<int>(Screen::Settings)]);
        buildMix(screens[static_cast<int>(Screen::Mix)]);
        buildNav(root, w, h - navH, navH);
        buildToast(root);
    }

    void buildHeader(lv_obj_t* root, int32_t w, int32_t h) {
        lv_obj_t* bar = box(root, LV_FLEX_FLOW_ROW, 12);
        lv_obj_set_size(bar, w, h);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(bar, color(colors.surface), 0);
        lv_obj_set_style_pad_hor(bar, 16, 0);
        lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        deviceLabel = label(bar, &lv_font_montserrat_20, colors.text);
        lv_obj_set_flex_grow(deviceLabel, 1);
        lv_label_set_long_mode(deviceLabel, LV_LABEL_LONG_MODE_DOTS);

        lv_obj_t* chip = box(bar, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(chip, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(chip, color(colors.surfaceRaised), 0);
        lv_obj_set_style_radius(chip, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_pad_hor(chip, 14, 0);
        lv_obj_set_style_pad_ver(chip, 5, 0);
        modeLabel = label(chip, &lv_font_montserrat_14, colors.accent);

        connectionDot = dot(bar, 12);
        connectionLabel = label(bar, &lv_font_montserrat_14, colors.text);
        name("header_mode", modeLabel);
        name("header_connection", connectionLabel);
    }

    void buildHome(lv_obj_t* s) {
        lv_obj_t* top = box(s, LV_FLEX_FLOW_ROW, 18);
        lv_obj_set_size(top, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        presetNumberLabel = label(top, &lv_font_montserrat_40, colors.accent);
        presetNameLabel = label(top, &lv_font_montserrat_28, colors.text);
        lv_obj_set_flex_grow(presetNameLabel, 1);
        lv_label_set_long_mode(presetNameLabel, LV_LABEL_LONG_MODE_DOTS);

        lv_obj_t* fields = box(s, LV_FLEX_FLOW_ROW, 24);
        lv_obj_set_size(fields, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_t* roomField = field(fields, "ROOM", &lv_font_montserrat_20, &roomLabel);
        lv_obj_set_flex_grow(roomField, 1);
        lv_obj_set_style_pad_gap(fields, 28, 0);
        field(fields, "INPUT GAIN", &lv_font_montserrat_20, &homeGainLabel);
        field(fields, "OUTPUT VOLUME", &lv_font_montserrat_20, &volumeLabel);

        volumeBar = lv_bar_create(s);
        lv_obj_set_size(volumeBar, lv_pct(100), 14);
        lv_bar_set_range(volumeBar, 0, 100);
        lv_obj_set_style_bg_color(volumeBar, color(colors.surfaceRaised), LV_PART_MAIN);
        lv_obj_set_style_bg_color(volumeBar, color(colors.accent), LV_PART_INDICATOR);
        lv_obj_set_style_radius(volumeBar, 7, LV_PART_MAIN);
        lv_obj_set_style_radius(volumeBar, 7, LV_PART_INDICATOR);

        // Pushes the health cards to the bottom of the screen
        lv_obj_t* spacer = box(s, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(spacer, 1, 1);
        lv_obj_set_flex_grow(spacer, 1);

        lv_obj_t* health = box(s, LV_FLEX_FLOW_ROW, 12);
        lv_obj_set_size(health, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_t* audioCard = card(health);
        lv_obj_set_flex_grow(audioCard, 1);
        audioDot = dot(audioCard, 12);
        audioLabel = label(audioCard, &lv_font_montserrat_14, colors.text);
        lv_obj_t* networkCard = card(health);
        lv_obj_set_flex_grow(networkCard, 2);
        networkDot = dot(networkCard, 12);
        networkLabel = label(networkCard, &lv_font_montserrat_14, colors.text);

        name("home_preset", presetNameLabel);
        name("home_audio", audioLabel);
        name("home_network", networkLabel);
    }

    // A column that holds a list and whatever sits under it
    void buildListScreen(lv_obj_t* s, List& list, const char* listName) {
        lv_obj_set_style_pad_all(s, 12, 0);
        list.container = box(s, LV_FLEX_FLOW_COLUMN, 8);
        lv_obj_set_size(list.container, lv_pct(100), 10);
        lv_obj_set_flex_grow(list.container, 1);
        lv_obj_set_scrollable(list.container, true);
        lv_obj_set_scroll_dir(list.container, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(list.container, LV_SCROLLBAR_MODE_OFF);
        name(listName, list.container);
    }

    void buildPresets(lv_obj_t* s) {
        buildListScreen(s, presetList, "preset_list");
        confirmBar = card(s);
        lv_obj_set_size(confirmBar, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(confirmBar, color(colors.surfaceRaised), 0);
        confirmLabel = label(confirmBar, &lv_font_montserrat_20, colors.text);
        lv_obj_set_flex_grow(confirmLabel, 1);
        lv_label_set_long_mode(confirmLabel, LV_LABEL_LONG_MODE_DOTS);
        name("preset_confirm_text", confirmLabel);
        name("preset_cancel", button(confirmBar, "Cancel", false, makeStaticHook(IntentType::PresetCancel, 0)));
        name("preset_confirm", button(confirmBar, "Activate", true, makeStaticHook(IntentType::PresetConfirm, 0)));
    }

    void buildRooms(lv_obj_t* s) {
        buildListScreen(s, roomList, "room_list");
        lv_obj_t* status = card(s);
        lv_obj_set_size(status, lv_pct(100), LV_SIZE_CONTENT);
        roomStatusLabel = label(status, &lv_font_montserrat_16, colors.text);
        name("room_status", roomStatusLabel);
    }

    // Caption and value on one line, the slider under it, the range under the slider
    lv_obj_t* sliderSection(lv_obj_t* parent, const char* caption, const char* sliderName, IntentType type, lv_obj_t** value,
                            lv_obj_t** slider, lv_obj_t** minLabel, lv_obj_t** maxLabel) {
        lv_obj_t* sec = box(parent, LV_FLEX_FLOW_COLUMN, 6);
        lv_obj_set_size(sec, lv_pct(100), LV_SIZE_CONTENT);

        lv_obj_t* head = box(sec, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
        label(head, &lv_font_montserrat_12, colors.textDim, caption);
        *value = label(head, &lv_font_montserrat_28, colors.text);

        *slider = lv_slider_create(sec);
        lv_obj_set_size(*slider, lv_pct(100), 18);
        lv_obj_set_style_bg_color(*slider, color(colors.surfaceRaised), LV_PART_MAIN);
        lv_obj_set_style_bg_color(*slider, color(colors.accent), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(*slider, color(colors.text), LV_PART_KNOB);
        lv_obj_set_style_pad_all(*slider, 8, LV_PART_KNOB);
        lv_obj_add_event_cb(*slider, sliderCallback, LV_EVENT_VALUE_CHANGED, makeStaticHook(type, 0));
        name(sliderName, *slider);

        lv_obj_t* scale = box(sec, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(scale, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(scale, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        *minLabel = label(scale, &lv_font_montserrat_12, colors.textDim);
        *maxLabel = label(scale, &lv_font_montserrat_12, colors.textDim);
        return sec;
    }

    void buildVolume(lv_obj_t* s) {
        lv_obj_set_style_pad_gap(s, 14, 0);
        sliderSection(s, "INPUT GAIN", "gain_slider", IntentType::Gain, &gainValueLabel, &gainSlider, &gainMinLabel, &gainMaxLabel);
        sliderSection(s, "OUTPUT VOLUME", "volume_slider", IntentType::Volume, &volumeBigLabel, &volumeSlider, &volumeMinLabel,
                      &volumeMaxLabel);
        name("gain_value", gainValueLabel);
        name("volume_value", volumeBigLabel);

        lv_obj_t* muteRow = card(s);
        lv_obj_set_size(muteRow, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(muteRow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        label(muteRow, &lv_font_montserrat_20, colors.text, "Mute output");
        muteSwitch = lv_switch_create(muteRow);
        lv_obj_set_style_anim_duration(muteSwitch, 0, 0);
        lv_obj_set_style_bg_color(muteSwitch, color(colors.surfaceRaised), LV_PART_MAIN);
        lv_obj_set_style_bg_color(muteSwitch, color(colors.error), LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(muteSwitch, color(colors.text), LV_PART_KNOB);
        lv_obj_add_event_cb(muteSwitch, switchCallback, LV_EVENT_VALUE_CHANGED, makeStaticHook(IntentType::Mute, 0));
        name("mute_switch", muteSwitch);
    }

    void buildMix(lv_obj_t* s) {
        buildListScreen(s, mixList, "mix_list");
        lv_obj_t* status = card(s);
        lv_obj_set_size(status, lv_pct(100), LV_SIZE_CONTENT);
        mixStatusLabel = label(status, &lv_font_montserrat_16, colors.text);
        name("mix_status", mixStatusLabel);
    }

    void buildSettings(lv_obj_t* s) {
        lv_obj_set_scrollable(s, true);
        lv_obj_set_scroll_dir(s, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(s, LV_SCROLLBAR_MODE_OFF);
        label(s, &lv_font_montserrat_12, colors.textDim, "OPERATING MODE");
        modeList.container = box(s, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(modeList.container, lv_pct(100), LV_SIZE_CONTENT);
        name("mode_list", modeList.container);

        label(s, &lv_font_montserrat_12, colors.textDim, "DEVICE");
        infoBox = card(s);
        lv_obj_set_flex_flow(infoBox, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(infoBox, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_gap(infoBox, 8, 0);
        lv_obj_set_size(infoBox, lv_pct(100), LV_SIZE_CONTENT);
    }

    void buildNav(lv_obj_t* root, int32_t w, int32_t y, int32_t h) {
        lv_obj_t* bar = box(root, LV_FLEX_FLOW_ROW, 6);
        lv_obj_set_pos(bar, 0, y);
        lv_obj_set_size(bar, w, h);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(bar, color(colors.surface), 0);
        lv_obj_set_style_pad_all(bar, 8, 0);
        const char* labels[kNavCount] = {"Home", "Presets", "Rooms", "Volume", "Settings"};
        for (int i = 0; i < kNavCount; ++i) {
            lv_obj_t* b = button(bar, labels[i], false, makeStaticHook(IntentType::Screen, i), &navLabels[i]);
            lv_obj_set_flex_grow(b, 1);
            lv_obj_set_height(b, lv_pct(100));
            navButtons[i] = b;
            name(std::string("nav_") + (i == 0 ? "home" : i == 1 ? "presets" : i == 2 ? "rooms" : i == 3 ? "volume" : "settings"), b);
            if (i == 1) name("nav_mix", b);  // the second tab shows Mix when there is no guitar chain
        }
    }

    // Centered just above the navigation bar
    void alignToast() { lv_obj_align(toast, LV_ALIGN_BOTTOM_MID, 0, -(kNavHeight + 12)); }

    void buildToast(lv_obj_t* root) {
        toast = box(root, LV_FLEX_FLOW_ROW);
        lv_obj_set_floating(toast, true);
        lv_obj_set_clickable(toast, false);
        lv_obj_set_size(toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(toast, 10, 0);
        lv_obj_set_style_pad_hor(toast, 18, 0);
        lv_obj_set_style_pad_ver(toast, 10, 0);
        alignToast();
        toastLabel = label(toast, &lv_font_montserrat_16, colors.accentText);
        lv_obj_set_hidden(toast, true);
        name("toast", toast);
    }

    // --- Apply the view model ---
    void styleRow(RowWidgets& r, const Row& row) {
        const uint32_t bg = row.selected ? colors.surfaceRaised : colors.surface;
        lv_obj_set_style_bg_color(r.box, color(bg), 0);
        // The marker keeps its width when hidden so the text does not move
        lv_obj_set_style_border_width(r.box, 3, 0);
        lv_obj_set_style_border_opa(r.box, row.active || row.selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_side(r.box, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_color(r.box, color(row.selected ? colors.warning : colors.accent), 0);
        const uint32_t textColor = !row.enabled ? colors.textDim : row.active ? colors.accent : colors.text;
        lv_obj_set_style_text_color(r.text, color(textColor), 0);
        lv_obj_set_style_text_color(r.detail, color(row.active ? colors.accent : colors.textDim), 0);
        lv_obj_set_clickable(r.box, row.enabled);
        setText(r.text, row.text);
        setText(r.detail, row.detail);
    }

    // `horizontal` lays the rows out as equal buttons (modes), otherwise as full-width list lines
    void applyList(List& list, const std::vector<Row>& rows, IntentType type, const std::string& prefix, bool horizontal) {
        std::string signature;
        for (const Row& r : rows) signature += r.text + "\n" + r.detail + "\n" + (r.enabled ? "1" : "0") + "\n";
        if (signature != list.signature || list.rows.size() != rows.size()) {
            for (auto it = named.begin(); it != named.end();) it = it->first.compare(0, prefix.size(), prefix) == 0 ? named.erase(it) : std::next(it);
            lv_obj_clean(list.container);
            list.rows.clear();
            list.hooks.clear();
            for (size_t i = 0; i < rows.size(); ++i) {
                list.hooks.push_back(std::make_unique<Hook>(Hook{this, type, static_cast<int>(i)}));
                RowWidgets r;
                r.box = box(list.container, LV_FLEX_FLOW_ROW, 8);
                lv_obj_set_style_bg_opa(r.box, LV_OPA_COVER, 0);
                lv_obj_set_style_radius(r.box, 10, 0);
                lv_obj_set_style_pad_hor(r.box, 16, 0);
                lv_obj_set_style_pad_ver(r.box, horizontal ? 14 : 16, 0);
                lv_obj_set_clickable(r.box, true);
                lv_obj_set_flex_align(r.box, horizontal ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                                      LV_FLEX_ALIGN_CENTER);
                if (horizontal) {
                    lv_obj_set_flex_grow(r.box, 1);
                    lv_obj_set_height(r.box, LV_SIZE_CONTENT);
                } else {
                    lv_obj_set_size(r.box, lv_pct(100), LV_SIZE_CONTENT);
                }
                r.text = label(r.box, &lv_font_montserrat_20, colors.text);
                r.detail = label(r.box, &lv_font_montserrat_16, colors.textDim);
                if (!horizontal) lv_obj_set_flex_grow(r.text, 1);
                lv_obj_add_event_cb(r.box, clickCallback, LV_EVENT_CLICKED, list.hooks.back().get());
                named[prefix + std::to_string(i)] = r.box;
                list.rows.push_back(r);
            }
            list.signature = signature;
        }
        for (size_t i = 0; i < rows.size(); ++i) styleRow(list.rows[i], rows[i]);
    }

    // One card per remote stream: name, level, a slider and a mute button; rebuilt only when the stream names change
    void applyMix(const ViewModel& v) {
        std::string signature;
        for (const StreamRow& r : v.streams) signature += r.name + "\n";
        if (signature != mixSignature || streamWidgets.size() != v.streams.size()) {
            for (auto it = named.begin(); it != named.end();) it = it->first.compare(0, 4, "mix_") == 0 && it->first != "mix_list" && it->first != "mix_status" ? named.erase(it) : std::next(it);
            lv_obj_clean(mixList.container);
            streamWidgets.clear();
            mixList.hooks.clear();
            for (size_t i = 0; i < v.streams.size(); ++i) {
                const int idx = static_cast<int>(i);
                mixList.hooks.push_back(std::make_unique<Hook>(Hook{this, IntentType::StreamGain, idx}));
                Hook* sliderHook = mixList.hooks.back().get();
                mixList.hooks.push_back(std::make_unique<Hook>(Hook{this, IntentType::StreamMute, idx}));
                Hook* muteHook = mixList.hooks.back().get();

                StreamWidgets w;
                lv_obj_t* c = box(mixList.container, LV_FLEX_FLOW_COLUMN, 8);
                lv_obj_set_size(c, lv_pct(100), LV_SIZE_CONTENT);
                lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
                lv_obj_set_style_bg_color(c, color(colors.surface), 0);
                lv_obj_set_style_radius(c, 12, 0);
                lv_obj_set_style_pad_all(c, 14, 0);

                lv_obj_t* head = box(c, LV_FLEX_FLOW_ROW, 10);
                lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
                lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
                lv_obj_t* title = label(head, &lv_font_montserrat_20, colors.text, v.streams[i].name.c_str());
                lv_obj_set_flex_grow(title, 1);
                lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
                w.gainLabel = label(head, &lv_font_montserrat_20, colors.text);
                w.mute = button(head, "Mute", false, muteHook, &w.muteLabel);

                w.slider = lv_slider_create(c);
                lv_obj_set_size(w.slider, lv_pct(100), 18);
                lv_obj_set_style_bg_color(w.slider, color(colors.surfaceRaised), LV_PART_MAIN);
                lv_obj_set_style_bg_color(w.slider, color(colors.accent), LV_PART_INDICATOR);
                lv_obj_set_style_bg_color(w.slider, color(colors.text), LV_PART_KNOB);
                lv_obj_set_style_pad_all(w.slider, 8, LV_PART_KNOB);
                lv_obj_add_event_cb(w.slider, streamSliderCallback, LV_EVENT_VALUE_CHANGED, sliderHook);

                named["mix_slider_" + std::to_string(i)] = w.slider;
                named["mix_mute_" + std::to_string(i)] = w.mute;
                streamWidgets.push_back(w);
            }
            mixSignature = signature;
        }
        for (size_t i = 0; i < v.streams.size(); ++i) {
            const StreamRow& r = v.streams[i];
            StreamWidgets& w = streamWidgets[i];
            setText(w.gainLabel, r.gainText);
            lv_obj_set_style_text_color(w.gainLabel, color(r.muted ? colors.error : colors.text), 0);
            lv_slider_set_range(w.slider, static_cast<int32_t>(v.minStreamGainDb), static_cast<int32_t>(v.maxStreamGainDb));
            if (!lv_slider_is_dragged(w.slider)) lv_slider_set_value(w.slider, static_cast<int32_t>(r.gainDb), LV_ANIM_OFF);
            lv_obj_set_style_bg_color(w.mute, color(r.muted ? colors.error : colors.surfaceRaised), 0);
            lv_obj_set_style_text_color(w.muteLabel, color(r.muted ? colors.accentText : colors.text), 0);
        }
        setText(mixStatusLabel, v.mixStatus);
    }

    void applyInfo(const ViewModel& v) {
        std::string signature;
        for (const auto& kv : v.info) signature += kv.first + "\n" + kv.second + "\n";
        if (signature == infoSignature) return;
        infoSignature = signature;
        lv_obj_clean(infoBox);
        for (const auto& kv : v.info) {
            lv_obj_t* line = box(infoBox, LV_FLEX_FLOW_ROW, 8);
            lv_obj_set_size(line, lv_pct(100), LV_SIZE_CONTENT);
            lv_obj_set_flex_align(line, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            label(line, &lv_font_montserrat_14, colors.textDim, kv.first.c_str());
            label(line, &lv_font_montserrat_14, colors.text, kv.second.c_str());
        }
    }

    void apply(const ViewModel& v) {
        for (int i = 0; i < kScreenCount; ++i) lv_obj_set_hidden(screens[i], i != static_cast<int>(v.screen));
        const int slot = v.screen == Screen::Mix ? static_cast<int>(Screen::Presets) : static_cast<int>(v.screen);
        for (int i = 0; i < kNavCount; ++i) {
            const bool current = i == slot;
            lv_obj_set_style_bg_color(navButtons[i], color(current ? colors.accent : colors.surfaceRaised), 0);
            lv_obj_set_style_text_color(navLabels[i], color(current ? colors.accentText : colors.text), 0);
        }
        setText(navLabels[static_cast<int>(Screen::Presets)], v.secondTabText);

        setText(deviceLabel, v.deviceName);
        setText(modeLabel, v.modeText);
        setText(connectionLabel, v.connectionText);
        setDot(connectionDot, v.connectionSeverity);

        setText(presetNumberLabel, v.presetNumber);
        lv_obj_set_hidden(presetNumberLabel, v.presetNumber.empty());
        setText(presetNameLabel, v.presetName);
        setText(roomLabel, v.roomName);
        setText(volumeLabel, v.volumeText);
        setText(homeGainLabel, v.inputGainText);
        lv_bar_set_value(volumeBar, v.muted ? 0 : v.volumePercent, LV_ANIM_OFF);
        setText(audioLabel, v.audioHealthText);
        setDot(audioDot, v.audioHealthSeverity);
        setText(networkLabel, v.networkHealthText);
        setDot(networkDot, v.networkHealthSeverity);

        applyList(presetList, v.presets, IntentType::PresetRow, "preset_row_", false);
        lv_obj_set_hidden(confirmBar, !v.confirmVisible);
        setText(confirmLabel, v.confirmText);

        applyMix(v);
        applyList(roomList, v.rooms, IntentType::Room, "room_row_", false);
        setText(roomStatusLabel, v.roomStatus);

        setText(gainValueLabel, v.inputGainText);
        lv_slider_set_range(gainSlider, static_cast<int32_t>(v.minGainDb), static_cast<int32_t>(v.maxGainDb));
        if (!lv_slider_is_dragged(gainSlider)) lv_slider_set_value(gainSlider, static_cast<int32_t>(v.inputGainDb), LV_ANIM_OFF);
        setText(gainMinLabel, std::to_string(static_cast<int>(v.minGainDb)) + " dB");
        setText(gainMaxLabel, "+" + std::to_string(static_cast<int>(v.maxGainDb)) + " dB");

        setText(volumeBigLabel, v.volumeText);
        lv_slider_set_range(volumeSlider, static_cast<int32_t>(v.minVolumeDb), static_cast<int32_t>(v.maxVolumeDb));
        if (!lv_slider_is_dragged(volumeSlider)) lv_slider_set_value(volumeSlider, static_cast<int32_t>(v.volumeDb), LV_ANIM_OFF);
        setText(volumeMinLabel, std::to_string(static_cast<int>(v.minVolumeDb)) + " dB");
        setText(volumeMaxLabel, "+" + std::to_string(static_cast<int>(v.maxVolumeDb)) + " dB");
        if (v.muted) lv_obj_add_state(muteSwitch, LV_STATE_CHECKED);
        else lv_obj_remove_state(muteSwitch, LV_STATE_CHECKED);

        applyList(modeList, v.modes, IntentType::Mode, "mode_", true);
        applyInfo(v);

        if (v.message.empty()) {
            lv_obj_set_hidden(toast, true);
        } else {
            lv_obj_set_style_bg_color(toast, color(severityColor(v.messageSeverity == Severity::Neutral ? Severity::Ok : v.messageSeverity)), 0);
            setText(toastLabel, v.message);
            lv_obj_set_hidden(toast, false);
            alignToast();
        }
    }

    // --- Frame ---
    void dispatch(const Intent& i) {
        switch (i.type) {
            case IntentType::Screen: presenter.showScreen(static_cast<Screen>(i.value)); break;
            case IntentType::PresetRow: presenter.selectPresetRow(i.value); break;
            case IntentType::PresetConfirm: presenter.confirmPreset(); break;
            case IntentType::PresetCancel: presenter.cancelPreset(); break;
            case IntentType::Room: presenter.joinRoom(i.value); break;
            case IntentType::Volume: presenter.setVolumeDb(static_cast<float>(i.value)); break;
            case IntentType::Gain: presenter.setInputGainDb(static_cast<float>(i.value)); break;
            case IntentType::Mute: presenter.setMuted(i.value != 0); break;
            case IntentType::StreamGain: presenter.setStreamGainDb(i.value, static_cast<float>(i.arg)); break;
            case IntentType::StreamMute: presenter.toggleStreamMute(i.value); break;
            case IntentType::Mode: {
                constexpr domain::DeviceMode modes[] = {domain::DeviceMode::Guitar, domain::DeviceMode::Audio,
                                                        domain::DeviceMode::Monitor, domain::DeviceMode::Jam};
                if (i.value >= 0 && i.value < 4) presenter.changeMode(modes[i.value]);
                break;
            }
        }
    }

    bool update(uint32_t elapsedMs) {
        nowMs += elapsedMs;
        flushed = false;
        lv_timer_handler();  // input: callbacks queue intents
        std::vector<Intent> pending;
        pending.swap(intents);
        for (const Intent& i : pending) dispatch(i);
        presenter.refresh(nowMs);
        if (!applied || presenter.version() != appliedVersion) {
            apply(presenter.view());
            appliedVersion = presenter.version();
            applied = true;
        }
        lv_timer_handler();  // render
        return flushed;
    }
};

UiView::Impl* UiView::Impl::active = nullptr;

UiView::UiView(UiPresenter& presenter, UiConfig config) : impl_(std::make_unique<Impl>(presenter, config)) {
    Impl& s = *impl_;
    LV_ASSERT_MSG(Impl::active == nullptr, "only one UiView can exist at a time");
    Impl::active = &s;
    s.frame.assign(static_cast<size_t>(config.width) * config.height, 0);

    lv_init();
    lv_tick_set_cb(Impl::tickCallback);
    s.display = lv_display_create(static_cast<int32_t>(config.width), static_cast<int32_t>(config.height));
    lv_display_set_color_format(s.display, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(s.display, s.frame.data(), nullptr, static_cast<uint32_t>(s.frame.size() * sizeof(uint32_t)),
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(s.display, Impl::flushCallback);
    lv_timer_set_period(lv_display_get_refr_timer(s.display), 16);

    s.pointerDevice = lv_indev_create();
    lv_indev_set_type(s.pointerDevice, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s.pointerDevice, Impl::readCallback);
    lv_timer_set_period(lv_indev_get_read_timer(s.pointerDevice), 10);

    s.build();
}

UiView::~UiView() {
    lv_deinit();
    Impl::active = nullptr;
}

void UiView::setPointer(int x, int y, bool pressed) {
    impl_->pointerX = x;
    impl_->pointerY = y;
    impl_->pointerDown = pressed;
}

bool UiView::update(uint32_t elapsedMs) { return impl_->update(elapsedMs); }

uint32_t UiView::width() const { return impl_->config.width; }
uint32_t UiView::height() const { return impl_->config.height; }
const uint32_t* UiView::pixels() const { return impl_->frame.data(); }

bool UiView::widgetBounds(const std::string& name, int& x, int& y, int& w, int& h) const {
    const auto it = impl_->named.find(name);
    if (it == impl_->named.end()) return false;
    lv_obj_update_layout(it->second);
    lv_area_t a;
    lv_obj_get_coords(it->second, &a);
    x = a.x1;
    y = a.y1;
    w = a.x2 - a.x1 + 1;
    h = a.y2 - a.y1 + 1;
    return true;
}

}  // namespace audionode::ui
