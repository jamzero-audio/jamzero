#include "jamzero/domain/preset_name.hpp"
#include "jamzero/domain/room_code.hpp"
#include "jamzero/ui/ui_view.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "lvgl.h"
#include "src/widgets/buttonmatrix/lv_buttonmatrix_private.h"
#if LV_USE_TINY_TTF
#include "jamzero_ui_fonts.h"
#endif

namespace jamzero::ui {

namespace {

struct Palette {
    uint32_t background, surface, surfaceRaised, text, textDim, accent, accentText, ok, warning, error;
};

constexpr Palette kDark = {0x0E1116, 0x1A1F27, 0x2A323E, 0xE8ECF1, 0x8A94A3, 0x3DA5FF, 0x06121F, 0x39C26A, 0xF2B233, 0xE5534B};
constexpr Palette kLight = {0xF2F4F7, 0xFFFFFF, 0xDDE3EA, 0x14181F, 0x5C6675, 0x1F7AE0, 0xFFFFFF, 0x1E9E52, 0xC98A00, 0xCC3B33};

enum class IntentType : uint8_t {
    Screen, PresetRow, PresetConfirm, Room, Volume, Gain, Mute, Mode, StreamGain, StreamMute,
    EffectToggle, EffectParam, EffectType, EffectDetails, PresetRevert, SaveOverwriteAsk, SaveCloneAsk, SaveConfirm, SaveCancel, CloneText,
    TrackRow, TrackToggle, TrackGain, TrackSeek, TrackLoop, TrackRecord, TrackRename, TrackDelete, TrackFolderOpen, PresetFolderOpen, PresetCodeAsk, LibraryOpen, LibraryRow, LibraryClose, LibraryFolderOpen,
    AudioOpen, AudioTab, AudioRow, AudioChannel, AudioClose,
    BlockOpen, BlockHold, MoveStep, MoveDone, PageBack, PageType, PageRemove, PickerCategory, PickerModel, PickerBack, StepAdd, StepRemove, TempoTap,
    RoomCreate, RoomJoinAsk, RoomLeave, RoomRenameAsk, RoomForgetAsk, PlayerNameAsk, ScreenTurn, UpdateTouch,
    LicensesOpen, LicenseRow, LicensePage, LicensesBack
};

// `value` is the row or screen it applies to (effect * 32 + parameter for EffectParam, effect * 32 + type + 1 for EffectType, 0 = remove), `arg` the level or state for the
// sliders and switches, `text` what was typed on the keyboard
struct Intent {
    IntentType type;
    int value;
    int arg = 0;
    std::string text;
};

}  // namespace

// A font at a size the bitmap fonts do not have: the letters, then the icons as its fallback
struct ScaledFont {
    lv_font_t* text = nullptr;
    lv_font_t* icons = nullptr;
    int users = 0;
};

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
        lv_obj_t* action = nullptr;  // the Activate button of a preset, shown in the chosen row
    };

    // A scrollable list that is rebuilt only when its row texts change; other changes restyle the rows in place
    struct EmptyState {
        lv_obj_t* container = nullptr;
        lv_obj_t* title = nullptr;
        lv_obj_t* text = nullptr;
        lv_obj_t* actions = nullptr;
    };

    struct List {
        lv_obj_t* container = nullptr;
        std::string signature;
        std::vector<RowWidgets> rows;
        std::vector<std::unique_ptr<Hook>> hooks;
        // A paged list shows whole pages instead of scrolling: one redraw per page, where a scroll on the pedal redraws the
        // list at every frame (slow, and slower still in a room)
        Impl* impl = nullptr;
        lv_obj_t* pager = nullptr;
        lv_obj_t* pageUp = nullptr;
        lv_obj_t* pageDown = nullptr;
        lv_obj_t* pageLabel = nullptr;
        std::string pageKey;  // what the list shows; another one opens on the page of the row in use
        int columns = 1;      // rows side by side (the wide layout)
        int page = 0;
        int32_t scrollTo = -1;  // scrolling lists: where a list that was made again goes back to
        int rowHeight = kTallRow;
    };

    // A level: minus and plus buttons (one step a touch, repeated while held) around a slider that follows how far the finger
    // moves. The knob never jumps to the finger, so touching it, or scrolling over it, changes nothing
    struct Fader {
        Impl* impl = nullptr;
        IntentType type{};
        int index = -1;  // row of a stream or a parameter: the value is then the intent's `arg`
        lv_obj_t* row = nullptr;
        lv_obj_t* slider = nullptr;  // only drawn: the pad around it takes the touches
        lv_obj_t* pad = nullptr;
        lv_obj_t* minus = nullptr;
        lv_obj_t* plus = nullptr;
        List* list = nullptr;  // the pages it is on: a finger that slides up or down turns them
        bool moving = false;
        bool vertical = false;  // this touch went up or down first: it no longer moves the knob
        lv_point_t from = {};  // where the finger landed, then where the move began
        int start = 0;         // the value then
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
    float scrollRest = 0.0f;  // part of a pixel not scrolled yet
    int pointerY = 0;
    bool pointerDown = false;
    bool pressLatched = false;  // a press LVGL has not read yet
    int pressX = 0, pressY = 0;

    std::vector<Intent> intents;
    std::vector<std::unique_ptr<Hook>> staticHooks;
    std::map<std::string, lv_obj_t*> named;
    uint64_t appliedVersion = 0;
    bool applied = false;

    lv_obj_t* screens[kScreenCount] = {};
    lv_obj_t* navButtons[kNavCount] = {};
    lv_obj_t* navLabels[kNavCount] = {};

    // Header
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
    lv_obj_t* roomField = nullptr;
    lv_obj_t* networkCard = nullptr;
    lv_obj_t* tunerButton = nullptr;
    // Tuner
    int32_t tunerRingSize = 0;
    lv_obj_t* tunerRing = nullptr;
    lv_obj_t* tunerBubble = nullptr;
    lv_obj_t* tunerNoteLabel = nullptr;
    lv_obj_t* tunerOctaveLabel = nullptr;
    lv_obj_t* tunerHintLabel = nullptr;
    lv_obj_t* tunerCentsLabel = nullptr;
    lv_obj_t* tunerFrequencyLabel = nullptr;
    lv_obj_t* tunerReferenceLabel = nullptr;
    // Presets / Rooms
    lv_obj_t* presetFolderLabel = nullptr;
    lv_obj_t* presetFolderButton = nullptr;
    lv_obj_t* presetCodeButton = nullptr;
    List presetList;
    std::unique_ptr<Hook> confirmHook;  // of every Activate button
    List roomList;
    EmptyState roomsEmpty;
    lv_obj_t* roomCard = nullptr;
    lv_obj_t* roomStatusLabel = nullptr;
    SaveDialog keyboardDialog = SaveDialog::None;  // the text dialog the keyboard is set up for
    lv_obj_t* roomBar = nullptr;       // the bar of actions, hidden on a node that cannot make rooms
    lv_obj_t* roomActions = nullptr;   // Create, Join
    lv_obj_t* roomLeaveButton = nullptr;
    lv_obj_t* roomCodeLabel = nullptr;
    lv_obj_t* roomManage = nullptr;    // Rename, Forget
    lv_obj_t* playerSection = nullptr;
    lv_obj_t* playerNameLabel = nullptr;
    lv_obj_t* screenSection = nullptr;
    lv_obj_t* screenTurnLabel = nullptr;
    lv_obj_t* updateSection = nullptr;
    lv_obj_t* updateLabel = nullptr;
    // Volume
    lv_obj_t* gainValueLabel = nullptr;
    std::unique_ptr<Fader> gainFader;
    lv_obj_t* gainMinLabel = nullptr;
    lv_obj_t* gainMaxLabel = nullptr;
    lv_obj_t* volumeBigLabel = nullptr;
    std::unique_ptr<Fader> volumeFader;
    lv_obj_t* volumeMinLabel = nullptr;
    lv_obj_t* volumeMaxLabel = nullptr;
    lv_obj_t* muteSwitch = nullptr;
    // Player
    List trackList;
    lv_obj_t* playerTitleLabel = nullptr;
    lv_obj_t* playerTimeLabel = nullptr;
    lv_obj_t* playerBar = nullptr;
    lv_obj_t* playerButton = nullptr;
    lv_obj_t* playerButtonLabel = nullptr;
    lv_obj_t* playerStatusLabel = nullptr;
    EmptyState playerEmpty;
    lv_obj_t* playerCard = nullptr;
    lv_obj_t* trackFolderBar = nullptr;
    lv_obj_t* trackFolderLabel = nullptr;
    lv_obj_t* trackFolderButton = nullptr;
    lv_obj_t* loopButton = nullptr;
    lv_obj_t* loopLabel = nullptr;
    lv_obj_t* recordButton = nullptr;
    lv_obj_t* recordLabel = nullptr;
    lv_obj_t* renameButton = nullptr;
    lv_obj_t* deleteButton = nullptr;
    lv_obj_t* overwriteDetailLabel = nullptr;
    lv_obj_t* overwriteConfirmLabel = nullptr;
    lv_obj_t* cloneCaptionLabel = nullptr;
    lv_obj_t* cloneSaveLabel = nullptr;
    std::unique_ptr<Fader> trackFader;
    lv_obj_t* trackGainLabel = nullptr;
    // Mix
    List mixList;
    struct StreamWidgets {
        lv_obj_t* gainLabel = nullptr;
        Fader* fader = nullptr;
        lv_obj_t* mute = nullptr;
        lv_obj_t* muteLabel = nullptr;
    };
    lv_obj_t* mixStatusLabel = nullptr;
    // Rooms screen: the remote streams heard in the room, one compact row each (name, level, Mute)
    struct PeerWidgets {
        lv_obj_t* gainLabel = nullptr;
        lv_obj_t* mute = nullptr;
        lv_obj_t* muteLabel = nullptr;
    };
    lv_obj_t* peerSection = nullptr;
    lv_obj_t* peerBox = nullptr;
    std::string peerSignature;
    std::vector<PeerWidgets> peerWidgets;
    std::vector<std::unique_ptr<Hook>> peerHooks;
    std::string mixSignature;
    std::vector<StreamWidgets> streamWidgets;
    std::vector<std::unique_ptr<Fader>> mixFaders;
    // Effects
    struct ParamWidgets {
        lv_obj_t* value = nullptr;
        Fader* fader = nullptr;
    };
    struct EffectWidgets {
        lv_obj_t* title = nullptr;
        lv_obj_t* toggle = nullptr;
        lv_obj_t* file = nullptr;  // name of the model or impulse response file
        std::vector<ParamWidgets> params;
    };
    // Library
    lv_obj_t* libraryTitleLabel = nullptr;
    lv_obj_t* libraryPathLabel = nullptr;
    lv_obj_t* libraryFolderButton = nullptr;
    lv_obj_t* libraryHintLabel = nullptr;
    List libraryList;
    // The chain: two lines of blocks, and the move bar
    lv_obj_t* chainLines[2] = {};
    std::string chainSignature;
    std::vector<std::unique_ptr<Hook>> chainHooks;
    lv_obj_t* moveBar = nullptr;
    lv_obj_t* moveLabel = nullptr;
    lv_obj_t* moveBackButton = nullptr;
    lv_obj_t* moveForwardButton = nullptr;
    // The page of one block
    lv_obj_t* pageTitleLabel = nullptr;
    lv_obj_t* pageSwitch = nullptr;
    lv_obj_t* pageFileLine = nullptr;
    lv_obj_t* pageFileLabel = nullptr;
    List pageList;  // the settings, one row each
    lv_obj_t* pageStepsBar = nullptr;
    lv_obj_t* pageStepsLabel = nullptr;
    lv_obj_t* pageAddStep = nullptr;
    lv_obj_t* pageRemoveStep = nullptr;
    std::unique_ptr<Hook> pageAddStepHook;
    std::unique_ptr<Hook> pageRemoveStepHook;
    lv_obj_t* pageTypeButton = nullptr;
    lv_obj_t* pageRemoveButton = nullptr;
    std::string pageSignature;
    std::vector<ParamWidgets> pageParams;
    std::vector<std::unique_ptr<Fader>> pageFaders;
    std::vector<std::unique_ptr<Hook>> pageHooks;
    std::unique_ptr<Hook> pageSwitchHook;
    std::unique_ptr<Hook> pageFileHook;
    // The type picker
    lv_obj_t* pickerTitleLabel = nullptr;
    lv_obj_t* pickerCategoryLine = nullptr;
    std::string pickerSignature;
    std::vector<std::unique_ptr<Hook>> pickerHooks;
    List pickerList;
    lv_obj_t* effectsTitleLabel = nullptr;
    lv_obj_t* revertButton = nullptr;
    lv_obj_t* cloneButton = nullptr;
    lv_obj_t* overwriteButton = nullptr;
    // Save dialogs
    lv_obj_t* overwriteDialog = nullptr;
    lv_obj_t* overwriteLabel = nullptr;
    lv_obj_t* cloneDialog = nullptr;
    lv_obj_t* cloneTextArea = nullptr;
    lv_obj_t* cloneSaveButton = nullptr;
    lv_obj_t* keyboard = nullptr;
    // Audio devices
    lv_obj_t* audioButton = nullptr;
    lv_obj_t* audioSummaryLabel = nullptr;
    lv_obj_t* audioSection = nullptr;
    lv_obj_t* audioOutputsButton = nullptr;
    lv_obj_t* audioInputsButton = nullptr;
    lv_obj_t* audioStatusLabel = nullptr;
    lv_obj_t* audioChannelBar = nullptr;
    lv_obj_t* audioChannelLabel = nullptr;
    List audioList;
    // Licenses
    lv_obj_t* licenseTitleLabel = nullptr;
    lv_obj_t* licenseTextBox = nullptr;
    lv_obj_t* licenseTextLabel = nullptr;
    lv_obj_t* licensePageBar = nullptr;
    lv_obj_t* licensePrevButton = nullptr;
    lv_obj_t* licenseNextButton = nullptr;
    lv_obj_t* licensePageLabel = nullptr;
    std::string licenseShown;  // the page the label points at (set_text_static: no copy into the LVGL pool)
    List licenseList;
    // Settings
    List modeList;
    lv_obj_t* infoBox = nullptr;
    std::string infoSignature;
    // Feedback
    lv_obj_t* toast = nullptr;
    lv_obj_t* toastLabel = nullptr;

    // Every length of the screens is in units: pixels of the pedal's panel, multiplied by UiConfig::density (px())
    static constexpr int32_t kNavHeight = 72;
    // Large windows (a computer): the tabs stand in a rail on the left, and the chain stays above the page of its open block
    static constexpr int32_t kRailFrom = 900;       // window width from which the rail replaces the bottom tabs
    static constexpr int32_t kRailWidth = 112;
    static constexpr int32_t kContentMax = 820;     // the screens without a wide layout stay readable: centred, at most this wide
    static constexpr int32_t kChainBlocks = 14;     // the longest chain: 6 fixed blocks, 4 places on each side of the amp
    static constexpr int32_t kBlockGap = 6;
    static constexpr int32_t kBlockWidth = 70, kBlockWidthMax = 92;
    static constexpr int32_t kWideBlockHeight = 84;
    static constexpr int32_t kOneLineWidth = kChainBlocks * kBlockWidth + (kChainBlocks - 1) * kBlockGap + 24;  // the chain on one line
    static constexpr int32_t kChainOneLine = 180, kChainTwoLines = 290;  // height of the chain's part of the screen
    static constexpr int32_t kPanelMin = 340;       // least height left to the page under it
    // The panel has 11 pixels per millimetre: the rows of the paged lists are 5.5 mm high, five on the Presets screen
    static constexpr int32_t kTallRow = 62;
    static constexpr int32_t kRowGap = 6;
    static constexpr int32_t kBarReach = 10;  // how far around a small control of a title line a touch still counts
    static constexpr int kSwipe = 40;
    static constexpr int32_t kFaderHeight = 44;
    static constexpr int32_t kSideButton = 52;  // width of the minus, plus, page up and page down buttons
    static constexpr int32_t kFaderStart = 10;  // how far a finger moves sideways before the knob follows
    static constexpr int32_t kScrollLimit = 24;  // how far a finger moves before a touch becomes a scroll (LVGL's 10 is under 1 mm)
    // LVGL is one per process: views share it, each with its own display and pointer (several plugin editors in one host)
    static int instances;
    static std::map<int, ScaledFont> scaledFonts;  // by size in pixels, shared by the views
    std::vector<int> fontSizes;                           // the ones this view holds
    uint64_t frames = 0;
    // Set by build() from the size and the density
    int32_t contentX = 0, contentW = 0, contentH = 0;
    bool rail = false, wide = false, oneLine = false;
    int32_t chainHeight = 0, blockWidth = kBlockWidth;
    static uint32_t tickMs;  // LVGL's clock: advanced by update() (one view), or the wall clock (UiConfig::realTimeClock)

    Impl(UiPresenter& p, UiConfig c) : presenter(p), config(c), colors(c.theme == Theme::Dark ? kDark : kLight) {}

    // --- LVGL callbacks ---
    static uint32_t tickCallback() { return tickMs; }

    static void flushCallback(lv_display_t* disp, const lv_area_t* area, uint8_t* pixels) {
        if (auto* self = static_cast<Impl*>(lv_display_get_user_data(disp))) {
            if (self->config.flushBand) {
                self->config.flushBand(area->x1, area->y1, area->x2, area->y2, reinterpret_cast<const uint16_t*>(pixels));
            }
            self->flushed = true;
            ++self->frames;
        }
        lv_display_flush_ready(disp);
    }

    static void readCallback(lv_indev_t* indev, lv_indev_data_t* data) {
        auto* self = static_cast<Impl*>(lv_indev_get_user_data(indev));
        if (!self) {
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
        // A press released before LVGL read the pointer is still reported once, where it happened (a short tap)
        const bool latched = self->pressLatched && !self->pointerDown;
        self->pressLatched = false;
        data->point.x = latched ? self->pressX : self->pointerX;
        data->point.y = latched ? self->pressY : self->pointerY;
        data->state = self->pointerDown || latched ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    }

    static void clickCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(hook->type, hook->value);
    }

    // A touch on a row of a paged list; a finger that slid up or down turns the page instead
    static void pagedRowCallback(lv_event_t* e) {
        Impl* self = static_cast<Hook*>(lv_event_get_user_data(e))->impl;
        const int moved = self->pointerY - self->pressY;
        if (self->config.scrollLists || std::abs(moved) < self->px(kSwipe)) {
            clickCallback(e);
            return;
        }
        for (List* list : {&self->presetList, &self->libraryList, &self->pickerList, &self->pageList}) {
            if (lv_obj_get_parent(lv_event_get_target_obj(e)) == list->container) self->turnPage(*list, moved < 0 ? 1 : -1);
        }
    }

    static void pageUpCallback(lv_event_t* e) {
        auto* list = static_cast<List*>(lv_event_get_user_data(e));
        list->impl->turnPage(*list, -1);
    }

    static void pageDownCallback(lv_event_t* e) {
        auto* list = static_cast<List*>(lv_event_get_user_data(e));
        list->impl->turnPage(*list, 1);
    }

    // Moves a fader to `value` and tells the presenter when that changes it
    static void setFader(Fader& f, int value) {
        value = std::clamp<int>(value, lv_slider_get_min_value(f.slider), lv_slider_get_max_value(f.slider));
        if (value == lv_slider_get_value(f.slider)) return;
        lv_slider_set_value(f.slider, value, LV_ANIM_OFF);
        if (f.index < 0) f.impl->queue(f.type, value);
        else f.impl->queue(f.type, f.index, value);
    }

    // A touch that slid up or down is no touch of the control under it: it turns the page when it ends
    static bool faderSlid(const Fader& f, lv_event_t* e) {
        const int moved = f.impl->pointerY - f.impl->pressY;
        if (std::abs(moved) < f.impl->px(kScrollLimit)) return false;
        const lv_event_code_t code = lv_event_get_code(e);
        if (f.list && std::abs(moved) >= f.impl->px(kSwipe) && (code == LV_EVENT_CLICKED || code == LV_EVENT_RELEASED)) f.impl->turnPage(*f.list, moved < 0 ? 1 : -1);
        return true;
    }

    static void faderStep(lv_event_t* e, int by) {
        auto* f = static_cast<Fader*>(lv_event_get_user_data(e));
        const bool slid = faderSlid(*f, e);
        if (!slid && lv_event_get_code(e) != LV_EVENT_CLICKED) setFader(*f, lv_slider_get_value(f->slider) + by);
    }
    static void faderMinusCallback(lv_event_t* e) { faderStep(e, -1); }
    static void faderPlusCallback(lv_event_t* e) { faderStep(e, 1); }

    static void faderPadCallback(lv_event_t* e) {
        auto* f = static_cast<Fader*>(lv_event_get_user_data(e));
        const lv_event_code_t code = lv_event_get_code(e);
        if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
            if (f->vertical) faderSlid(*f, e);
            f->moving = f->vertical = false;
            lv_obj_set_scroll_chain_ver(f->pad, true);
            return;
        }
        if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING) return;
        lv_indev_t* indev = lv_event_get_indev(e);
        if (!indev) return;
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        if (code == LV_EVENT_PRESSED) {
            f->moving = f->vertical = false;
            f->from = p;
            return;
        }
        if (f->vertical) return;
        if (!f->moving) {
            // The first direction decides for the whole touch: sideways moves the knob, up or down is for the list or the pages
            const int32_t dx = std::abs(p.x - f->from.x), dy = std::abs(p.y - f->from.y);
            if (std::max(dx, dy) < f->impl->px(kFaderStart)) return;
            if (lv_indev_get_scroll_obj(indev) || dx <= dy) {
                f->vertical = true;
                return;
            }
            f->moving = true;
            f->from = p;
            f->start = lv_slider_get_value(f->slider);
            lv_obj_set_scroll_chain_ver(f->pad, false);
            return;
        }
        const int range = lv_slider_get_max_value(f->slider) - lv_slider_get_min_value(f->slider);
        const int width = std::max<int>(1, lv_obj_get_width(f->slider));
        setFader(*f, f->start + static_cast<int>(std::lround(static_cast<float>(p.x - f->from.x) * static_cast<float>(range) / static_cast<float>(width))));
    }

    // A slide that starts beside the controls of a settings row
    static void pageSwipeCallback(lv_event_t* e) {
        auto* list = static_cast<List*>(lv_event_get_user_data(e));
        const int moved = list->impl->pointerY - list->impl->pressY;
        if (std::abs(moved) >= list->impl->px(kSwipe)) list->impl->turnPage(*list, moved < 0 ? 1 : -1);
    }

    static void seekCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(hook->type, static_cast<int>(lv_slider_get_value(lv_event_get_target_obj(e))));
    }

    static void holdCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(IntentType::BlockHold, hook->value);
    }

    static void effectSwitchCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(hook->type, hook->value, lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED) ? 1 : 0);
    }

    static void textCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(hook->type, 0, 0, lv_textarea_get_text(lv_event_get_target_obj(e)));
    }

    // The keyboard's own OK and close keys
    static void keyCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(hook->type, hook->value);
    }

    static void switchCallback(lv_event_t* e) {
        auto* hook = static_cast<Hook*>(lv_event_get_user_data(e));
        hook->impl->queue(IntentType::Mute, lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED) ? 1 : 0);
    }

    // Callbacks only record what happened; the presenter is called after LVGL returned, so widgets can be rebuilt safely
    void queue(IntentType type, int value, int arg = 0, const char* text = nullptr) {
        if (type == IntentType::CloneText) {
            for (Intent& i : intents) {
                if (i.type == type) {
                    i.text = text ? text : "";
                    return;
                }
            }
        }
        if (type == IntentType::Volume || type == IntentType::Gain || type == IntentType::Mute || type == IntentType::TrackGain) {
            for (Intent& i : intents) {
                if (i.type == type) {
                    i.value = value;
                    return;
                }
            }
        }
        if (type == IntentType::StreamGain || type == IntentType::EffectParam) {
            for (Intent& i : intents) {
                if (i.type == type && i.value == value) {
                    i.arg = arg;
                    return;
                }
            }
        }
        intents.push_back({type, value, arg, text ? text : ""});
    }

    Hook* makeStaticHook(IntentType type, int value) {
        staticHooks.push_back(std::make_unique<Hook>(Hook{this, type, value}));
        return staticHooks.back().get();
    }

    // --- Widget helpers ---
    // Units to pixels: a length that is not zero keeps at least one pixel
    int32_t px(int32_t units) const {
        if (config.density == 1.0f) return units;
        const auto v = static_cast<int32_t>(std::lround(static_cast<float>(units) * config.density));
        return v == 0 && units != 0 ? (units > 0 ? 1 : -1) : v;
    }
    int32_t units(uint32_t pixels) const { return static_cast<int32_t>(static_cast<float>(pixels) / config.density); }

    static const lv_font_t* panelFont(int size) {
        switch (size) {
            case 12: return &lv_font_montserrat_12;
            case 14: return &lv_font_montserrat_14;
            case 20: return &lv_font_montserrat_20;
            case 28: return &lv_font_montserrat_28;
            case 40: return &lv_font_montserrat_40;
            default: return &lv_font_montserrat_16;
        }
    }

    // The panel's bitmap fonts at density 1, the same letters drawn from their outlines at any other
    const lv_font_t* font(int size) {
        const lv_font_t* panel = panelFont(size);
#if LV_USE_TINY_TTF
        if (config.density == 1.0f) return panel;
        const int pixels = px(size);
        ScaledFont& f = scaledFonts[pixels];
        if (!f.text) {
            f.text = lv_tiny_ttf_create_data(kMontserratTtf, sizeof(kMontserratTtf), pixels);
            f.icons = lv_tiny_ttf_create_data(kFontAwesomeTtf, sizeof(kFontAwesomeTtf), pixels);
            LV_ASSERT_MALLOC(f.text);
            LV_ASSERT_MALLOC(f.icons);
            f.text->fallback = f.icons;
            // The panel font's own line, scaled: the layout keeps its proportions
            f.text->line_height = px(panel->line_height);
            f.text->base_line = px(panel->base_line);
        }
        if (std::find(fontSizes.begin(), fontSizes.end(), pixels) == fontSizes.end()) {
            fontSizes.push_back(pixels);
            ++f.users;
        }
        return f.text;
#else
        return panel;
#endif
    }

    // After the widgets that use them are gone
    void releaseFonts() {
#if LV_USE_TINY_TTF
        for (const int pixels : fontSizes) {
            const auto it = scaledFonts.find(pixels);
            if (--it->second.users > 0) continue;
            lv_tiny_ttf_destroy(it->second.text);
            lv_tiny_ttf_destroy(it->second.icons);
            scaledFonts.erase(it);
        }
#endif
        fontSizes.clear();
    }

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

    void setDot(lv_obj_t* dot, Severity s) { setStyle(LV_STYLE_BG_COLOR, dot, color(severityColor(s)), 0); }

    // Sets a local style property only when it changes: LVGL invalidates the object at every set, and the apply functions run
    // at every change of the view model (a whole nav bar or list redrawn for a counter's text, about 37k pixels instead of 6k)
    static void setStyle(lv_style_prop_t prop, lv_obj_t* obj, lv_color_t value, lv_style_selector_t selector) {
        lv_style_value_t now;
        if (lv_obj_get_local_style_prop(obj, prop, &now, selector) == LV_STYLE_RES_FOUND && lv_color_eq(now.color, value)) return;
        lv_style_value_t v{};
        v.color = value;
        lv_obj_set_local_style_prop(obj, prop, v, selector);
    }
    static void setStyle(lv_style_prop_t prop, lv_obj_t* obj, int32_t value, lv_style_selector_t selector) {
        lv_style_value_t now;
        if (lv_obj_get_local_style_prop(obj, prop, &now, selector) == LV_STYLE_RES_FOUND && now.num == value) return;
        lv_style_value_t v{};
        v.num = value;
        lv_obj_set_local_style_prop(obj, prop, v, selector);
    }

    // Transparent flex container without the theme's border, padding or scrolling
    lv_obj_t* box(lv_obj_t* parent, lv_flex_flow_t flow, int32_t gap = 0) {
        lv_obj_t* o = lv_obj_create(parent);
        lv_obj_remove_style_all(o);
        lv_obj_set_scrollable(o, false);
        lv_obj_set_flex_flow(o, flow);
        lv_obj_set_style_pad_gap(o, px(gap), 0);
        return o;
    }

    // A thin bar where the lists scroll, none on the pedal
    void scrollbar(lv_obj_t* o) {
        lv_obj_set_scrollbar_mode(o, config.scrollLists ? LV_SCROLLBAR_MODE_AUTO : LV_SCROLLBAR_MODE_OFF);
        if (!config.scrollLists) return;
        lv_obj_set_style_width(o, px(4), LV_PART_SCROLLBAR);
        lv_obj_set_style_radius(o, px(2), LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_color(o, color(colors.textDim), LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_opa(o, LV_OPA_60, LV_PART_SCROLLBAR);
    }

    // The topmost widget at this point that takes touches or scrolls
    static lv_obj_t* widgetAt(lv_obj_t* o, const lv_point_t& p) {
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        if (lv_obj_is_hidden(o) || p.x < a.x1 || p.x > a.x2 || p.y < a.y1 || p.y > a.y2) return nullptr;
        for (int32_t i = static_cast<int32_t>(lv_obj_get_child_count(o)) - 1; i >= 0; --i) {
            if (lv_obj_t* hit = widgetAt(lv_obj_get_child(o, i), p)) return hit;
        }
        return lv_obj_is_clickable(o) || lv_obj_is_scrollable(o) ? o : nullptr;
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
        lv_obj_set_size(d, px(size), px(size));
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
        lv_obj_set_style_radius(c, px(12), 0);
        lv_obj_set_style_pad_all(c, px(14), 0);
        lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        return c;
    }

    // Small caption above a value
    lv_obj_t* field(lv_obj_t* parent, const char* caption, const lv_font_t* valueFont, lv_obj_t** value) {
        lv_obj_t* col = box(parent, LV_FLEX_FLOW_COLUMN, 2);
        lv_obj_set_size(col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        label(col, font(12), colors.textDim, caption);
        *value = label(col, valueFont, colors.text);
        return col;
    }

    lv_obj_t* button(lv_obj_t* parent, const char* text, bool primary, Hook* hook, lv_obj_t** textOut = nullptr) {
        lv_obj_t* b = lv_button_create(parent);
        lv_obj_remove_style_all(b);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(b, color(primary ? colors.accent : colors.surfaceRaised), 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_70, LV_STATE_PRESSED);
        lv_obj_set_style_opa(b, LV_OPA_40, LV_STATE_DISABLED);
        lv_obj_set_style_radius(b, px(10), 0);
        lv_obj_set_style_pad_hor(b, px(18), 0);
        lv_obj_set_style_pad_ver(b, px(12), 0);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t* l = label(b, font(16), primary ? colors.accentText : colors.text, text);
        if (textOut) *textOut = l;
        lv_obj_add_event_cb(b, clickCallback, LV_EVENT_CLICKED, hook);
        return b;
    }

    void name(const std::string& n, lv_obj_t* o) { named[n] = o; }

    // A fader in a row of its own (the caller sizes it); names: `faderName`, `faderName`_minus and _plus
    std::unique_ptr<Fader> makeFader(lv_obj_t* parent, IntentType type, int index, const std::string& faderName) {
        auto f = std::make_unique<Fader>();
        f->impl = this;
        f->type = type;
        f->index = index;
        f->row = box(parent, LV_FLEX_FLOW_ROW, 6);
        lv_obj_set_size(f->row, lv_pct(100), px(kFaderHeight));
        const auto step = [&](const char* symbol, lv_event_cb_t callback) {
            lv_obj_t* b = button(f->row, symbol, false, nullptr);
            lv_obj_remove_event_cb(b, clickCallback);
            for (const lv_event_code_t code : {LV_EVENT_SHORT_CLICKED, LV_EVENT_LONG_PRESSED, LV_EVENT_LONG_PRESSED_REPEAT, LV_EVENT_CLICKED}) {
                lv_obj_add_event_cb(b, callback, code, f.get());
            }
            lv_obj_set_style_pad_hor(b, 0, 0);
            lv_obj_set_size(b, px(kSideButton), lv_pct(100));
            return b;
        };
        f->minus = step(LV_SYMBOL_MINUS, faderMinusCallback);
        f->pad = box(f->row, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(f->pad, px(10), lv_pct(100));
        lv_obj_set_flex_grow(f->pad, 1);
        lv_obj_set_style_pad_hor(f->pad, px(18), 0);  // the knob stays whole at both ends
        lv_obj_set_flex_align(f->pad, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_clickable(f->pad, true);
        lv_obj_add_event_cb(f->pad, faderPadCallback, LV_EVENT_ALL, f.get());
        f->slider = lv_slider_create(f->pad);
        lv_obj_set_clickable(f->slider, false);
        lv_obj_set_size(f->slider, lv_pct(100), px(18));
        setStyle(LV_STYLE_BG_COLOR, f->slider, color(colors.surfaceRaised), LV_PART_MAIN);
        setStyle(LV_STYLE_BG_COLOR, f->slider, color(colors.accent), LV_PART_INDICATOR);
        setStyle(LV_STYLE_BG_COLOR, f->slider, color(colors.text), LV_PART_KNOB);
        lv_obj_set_style_pad_all(f->slider, px(8), LV_PART_KNOB);
        f->plus = step(LV_SYMBOL_PLUS, faderPlusCallback);
        name(faderName, f->slider);
        name(faderName + "_minus", f->minus);
        name(faderName + "_plus", f->plus);
        return f;
    }

    // Shows the device's value, except under a finger that moves the knob
    static void applyFader(Fader& f, int min, int max, int value) {
        lv_slider_set_range(f.slider, min, max);
        if (!f.moving) lv_slider_set_value(f.slider, value, LV_ANIM_OFF);
    }

    // The Back button at the start of a title line
    lv_obj_t* backButton(lv_obj_t* bar, IntentType type) {
        lv_obj_t* b = button(bar, LV_SYMBOL_LEFT, false, makeStaticHook(type, 0));
        lv_obj_set_ext_click_area(b, px(kBarReach));
        return b;
    }

    // --- Build ---
    void build() {
        const int32_t w = static_cast<int32_t>(config.width);
        const int32_t h = static_cast<int32_t>(config.height);
        const int32_t navH = px(kNavHeight);
        const int32_t unitsW = units(config.width), unitsH = units(config.height);
        rail = unitsW >= kRailFrom;
        contentX = rail ? px(kRailWidth) : 0;
        contentW = w - contentX;
        contentH = rail ? h : h - navH;
        const int32_t roomForChain = unitsW - kRailWidth;
        oneLine = rail && roomForChain >= kOneLineWidth;
        wide = rail && unitsH >= (oneLine ? kChainOneLine : kChainTwoLines) + kPanelMin;
        if (!wide) oneLine = false;
        chainHeight = px(oneLine ? kChainOneLine : kChainTwoLines);
        presenter.setSideBySide(wide);

        lv_obj_t* root = lv_screen_active();
        lv_obj_set_scrollable(root, false);
        lv_obj_set_style_bg_color(root, color(colors.background), 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);

        for (int i = 0; i < kScreenCount; ++i) {
            lv_obj_t* s = box(root, LV_FLEX_FLOW_COLUMN, 12);
            lv_obj_set_style_pad_all(s, px(16), 0);
            screens[i] = s;
            const auto screen = static_cast<Screen>(i);
            const bool panel = screen == Screen::EffectPage || screen == Screen::EffectPicker || screen == Screen::Library;
            if (wide && (panel || screen == Screen::Effects)) {
                lv_obj_set_pos(s, contentX, panel ? chainHeight : 0);
                lv_obj_set_size(s, contentW, panel ? contentH - chainHeight : chainHeight);
                if (!panel) continue;
                setStyle(LV_STYLE_BORDER_WIDTH, s, px(1), 0);
                setStyle(LV_STYLE_BORDER_SIDE, s, LV_BORDER_SIDE_TOP, 0);
                setStyle(LV_STYLE_BORDER_COLOR, s, color(colors.surfaceRaised), 0);
                continue;
            }
            const int32_t screenW = rail && screen != Screen::Effects ? std::min(contentW, px(kContentMax)) : contentW;
            lv_obj_set_pos(s, contentX + (contentW - screenW) / 2, 0);
            lv_obj_set_size(s, screenW, contentH);
        }
        if (wide) libraryList.columns = pickerList.columns = pageList.columns = 2;
        buildHome(screens[static_cast<int>(Screen::Home)]);
        buildPresets(screens[static_cast<int>(Screen::Presets)]);
        buildEffects(screens[static_cast<int>(Screen::Effects)]);
        buildPlayer(screens[static_cast<int>(Screen::Player)]);
        buildRooms(screens[static_cast<int>(Screen::Rooms)]);
        buildVolume(screens[static_cast<int>(Screen::Volume)]);
        buildSettings(screens[static_cast<int>(Screen::Settings)]);
        buildMix(screens[static_cast<int>(Screen::Mix)]);
        buildTuner(screens[static_cast<int>(Screen::Tuner)], std::min(contentW, rail ? px(kContentMax) : contentW) - px(32), contentH - px(32));
        buildLibrary(screens[static_cast<int>(Screen::Library)]);
        buildAudio(screens[static_cast<int>(Screen::Audio)]);
        buildEffectPage(screens[static_cast<int>(Screen::EffectPage)]);
        buildEffectPicker(screens[static_cast<int>(Screen::EffectPicker)]);
        buildLicenses(screens[static_cast<int>(Screen::Licenses)]);
        buildNav(root, w, h, navH);
        buildDialogs(root, w, h);
        buildToast(root);
    }

    void buildHome(lv_obj_t* s) {
        lv_obj_t* top = box(s, LV_FLEX_FLOW_ROW, 18);
        lv_obj_set_size(top, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        presetNumberLabel = label(top, font(40), colors.accent);
        presetNameLabel = label(top, font(28), colors.text);
        lv_obj_set_flex_grow(presetNameLabel, 1);
        lv_label_set_long_mode(presetNameLabel, LV_LABEL_LONG_MODE_DOTS);

        lv_obj_t* fields = box(s, LV_FLEX_FLOW_ROW, 24);
        lv_obj_set_size(fields, lv_pct(100), LV_SIZE_CONTENT);
        roomField = field(fields, "ROOM", font(20), &roomLabel);
        lv_obj_set_flex_grow(roomField, 1);
        lv_obj_set_style_pad_gap(fields, px(28), 0);
        field(fields, "INPUT GAIN", font(20), &homeGainLabel);
        field(fields, "OUTPUT VOLUME", font(20), &volumeLabel);

        volumeBar = lv_bar_create(s);
        lv_obj_set_size(volumeBar, lv_pct(100), px(14));
        lv_bar_set_range(volumeBar, 0, 100);
        lv_obj_set_style_bg_color(volumeBar, color(colors.surfaceRaised), LV_PART_MAIN);
        lv_obj_set_style_bg_color(volumeBar, color(colors.accent), LV_PART_INDICATOR);
        lv_obj_set_style_radius(volumeBar, px(7), LV_PART_MAIN);
        lv_obj_set_style_radius(volumeBar, px(7), LV_PART_INDICATOR);

        tunerButton = button(s, "Tuner", false, makeStaticHook(IntentType::Screen, static_cast<int>(Screen::Tuner)));
        lv_obj_set_size(tunerButton, lv_pct(100), px(56));
        name("home_tuner", tunerButton);

        // Pushes the health cards to the bottom of the screen
        lv_obj_t* spacer = box(s, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(spacer, px(1), px(1));
        lv_obj_set_flex_grow(spacer, 1);

        lv_obj_t* health = box(s, LV_FLEX_FLOW_ROW, 12);
        lv_obj_set_size(health, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_t* audioCard = card(health);
        lv_obj_set_flex_grow(audioCard, 1);
        audioDot = dot(audioCard, 12);
        audioLabel = label(audioCard, font(14), colors.text);
        networkCard = card(health);
        lv_obj_set_flex_grow(networkCard, 2);
        networkDot = dot(networkCard, 12);
        networkLabel = label(networkCard, font(14), colors.text);

        name("home_preset", presetNameLabel);
        name("home_audio", audioLabel);
        name("home_network", networkLabel);
    }

    // A column that holds a list and whatever sits under it
    // What takes the place of an empty list: a title and a text in the middle, then a row for the buttons that fill it
    EmptyState emptyState(lv_obj_t* s, const char* title, const std::string& widgetName) {
        EmptyState e;
        e.container = box(s, LV_FLEX_FLOW_COLUMN, 12);
        lv_obj_set_size(e.container, lv_pct(100), px(10));
        lv_obj_set_flex_grow(e.container, 1);
        lv_obj_set_flex_align(e.container, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        e.title = label(e.container, font(28), colors.text, title);
        e.text = label(e.container, font(16), colors.textDim);
        lv_obj_set_width(e.text, lv_pct(80));
        lv_label_set_long_mode(e.text, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_align(e.text, LV_TEXT_ALIGN_CENTER, 0);
        e.actions = box(e.container, LV_FLEX_FLOW_ROW, 10);
        lv_obj_set_size(e.actions, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_hidden(e.container, true);
        name(widgetName, e.container);
        return e;
    }

    // Shows the empty state instead of the list while it has a text
    void applyEmptyState(EmptyState& e, List& list, const std::string& text) {
        setText(e.text, text);
        lv_obj_set_hidden(e.container, text.empty());
        lv_obj_set_hidden(list.container, !text.empty());
    }

    void buildListScreen(lv_obj_t* s, List& list, const char* listName) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        list.container = box(s, LV_FLEX_FLOW_COLUMN, 8);
        lv_obj_set_size(list.container, lv_pct(100), px(10));
        lv_obj_set_flex_grow(list.container, 1);
        lv_obj_set_scrollable(list.container, true);
        lv_obj_set_scroll_dir(list.container, LV_DIR_VER);
        scrollbar(list.container);
        name(listName, list.container);
    }

    // A list shown page by page, with large up and down buttons on its right when there is more than one
    void buildPagedList(lv_obj_t* s, List& list, const std::string& listName) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        lv_obj_t* line = box(s, LV_FLEX_FLOW_ROW, 10);
        lv_obj_set_size(line, lv_pct(100), px(10));
        lv_obj_set_flex_grow(line, 1);
        list.impl = this;
        list.container = box(line, list.columns > 1 ? LV_FLEX_FLOW_ROW_WRAP : LV_FLEX_FLOW_COLUMN, kRowGap);
        if (list.columns > 1) lv_obj_set_style_pad_column(list.container, px(16), 0);
        lv_obj_set_size(list.container, px(10), lv_pct(100));
        lv_obj_set_flex_grow(list.container, 1);
        if (config.scrollLists) {
            lv_obj_set_scrollable(list.container, true);
            lv_obj_set_scroll_dir(list.container, LV_DIR_VER);
            lv_obj_set_style_pad_right(list.container, px(10), 0);  // the bar's place, beside the rows
            scrollbar(list.container);
        }
        list.pager = box(line, LV_FLEX_FLOW_COLUMN, 6);
        lv_obj_set_size(list.pager, px(kSideButton), lv_pct(100));
        lv_obj_set_flex_align(list.pager, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        const auto turn = [&](const char* symbol, lv_event_cb_t callback) {
            lv_obj_t* b = button(list.pager, symbol, false, nullptr);
            lv_obj_remove_event_cb(b, clickCallback);
            lv_obj_add_event_cb(b, callback, LV_EVENT_CLICKED, &list);
            lv_obj_set_style_text_font(lv_obj_get_child(b, 0), font(28), 0);
            lv_obj_set_width(b, lv_pct(100));
            lv_obj_set_flex_grow(b, 1);
            return b;
        };
        list.pageUp = turn(LV_SYMBOL_UP, pageUpCallback);
        list.pageLabel = label(list.pager, font(16), colors.textDim);
        list.pageDown = turn(LV_SYMBOL_DOWN, pageDownCallback);
        name(listName, list.container);
        name(listName + "_up", list.pageUp);
        name(listName + "_down", list.pageDown);
    }

    void turnPage(List& list, int by) {
        if (config.scrollLists) return;
        list.page += by;
        showPage(list);
    }

    int rowsPerPage(const List& list) const {
        return std::max<int>(1, (lv_obj_get_height(list.container) + px(kRowGap)) / (px(list.rowHeight) + px(kRowGap))) * list.columns;
    }
    // Width of a row: two columns share it with their gap
    static int32_t rowWidth(const List& list) { return lv_pct(list.columns > 1 ? 49 : 100); }

    // Shows the rows of the current page only
    void showPage(List& list) {
        lv_obj_update_layout(list.container);
        if (config.scrollLists) {
            lv_obj_set_hidden(list.pager, true);
            if (list.scrollTo >= 0) lv_obj_scroll_to_y(list.container, list.scrollTo, LV_ANIM_OFF);
            list.scrollTo = -1;
            return;
        }
        const int perPage = rowsPerPage(list);
        const int count = static_cast<int>(list.rows.size());
        const int pages = std::max(1, (count + perPage - 1) / perPage);
        list.page = std::clamp(list.page, 0, pages - 1);
        for (int i = 0; i < count; ++i) lv_obj_set_hidden(list.rows[static_cast<size_t>(i)].box, i / perPage != list.page);
        lv_obj_set_hidden(list.pager, pages < 2);
        setText(list.pageLabel, std::to_string(list.page + 1) + " / " + std::to_string(pages));
        const auto enable = [](lv_obj_t* b, bool on) {
            if (on) lv_obj_remove_state(b, LV_STATE_DISABLED);
            else lv_obj_add_state(b, LV_STATE_DISABLED);
        };
        enable(list.pageUp, list.page > 0);
        enable(list.pageDown, list.page < pages - 1);
    }

    // Opens on the page of the row in use when the list shows something else than before (`key`), else stays where it is
    void applyPagedList(List& list, const std::vector<Row>& rows, IntentType type, const std::string& prefix, const std::string& key) {
        applyList(list, rows, type, prefix, false, true);
        if (key != list.pageKey) {
            list.pageKey = key;
            int use = 0;
            for (size_t i = 0; i < rows.size(); ++i) {
                if (rows[i].active) use = static_cast<int>(i);
            }
            lv_obj_update_layout(list.container);
            list.page = use / rowsPerPage(list);
            // Scrolling: the row in use in the middle, or the top when there is none
            const int32_t rowTop = (use / list.columns) * (px(list.rowHeight) + px(kRowGap));
            list.scrollTo = std::max<int32_t>(0, rowTop - (lv_obj_get_height(list.container) - px(list.rowHeight)) / 2);
        }
        showPage(list);
    }

    // A title line with a folder button on its right (the button opens the folder in the computer's file browser)
    lv_obj_t* folderBar(lv_obj_t* s, lv_obj_t** titleOut, Hook* hook, lv_obj_t** buttonOut) {
        lv_obj_t* bar = box(s, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(bar, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        *titleOut = label(bar, font(20), colors.text);
        lv_obj_set_flex_grow(*titleOut, 1);
        lv_label_set_long_mode(*titleOut, LV_LABEL_LONG_MODE_DOTS);
        *buttonOut = button(bar, LV_SYMBOL_DIRECTORY "  Open folder", false, hook);
        lv_obj_set_style_pad_hor(*buttonOut, px(12), 0);
        lv_obj_set_style_pad_ver(*buttonOut, px(8), 0);
        return bar;
    }

    void buildPresets(lv_obj_t* s) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        lv_obj_t* bar = folderBar(s, &presetFolderLabel, makeStaticHook(IntentType::PresetFolderOpen, 0), &presetFolderButton);
        presetCodeButton = button(bar, LV_SYMBOL_DOWNLOAD "  Get with a code", false, makeStaticHook(IntentType::PresetCodeAsk, 0));
        lv_obj_set_style_pad_hor(presetCodeButton, px(12), 0);
        lv_obj_set_style_pad_ver(presetCodeButton, px(8), 0);
        name("presets_get", presetCodeButton);
        name("preset_folder", presetFolderLabel);
        name("presets_open_folder", presetFolderButton);
        buildPagedList(s, presetList, "preset_list");
    }

    // Preset name and the save bar on top, the chain under it in two lines (before the amp, the amp and after), the move bar last
    void buildEffects(lv_obj_t* s) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        lv_obj_set_style_pad_gap(s, px(6), 0);  // the two lines and the move bar fit above the navigation
        lv_obj_t* bar = box(s, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(bar, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        effectsTitleLabel = label(bar, font(20), colors.text);
        lv_obj_set_flex_grow(effectsTitleLabel, 1);
        lv_label_set_long_mode(effectsTitleLabel, LV_LABEL_LONG_MODE_DOTS);
        revertButton = button(bar, "Revert", false, makeStaticHook(IntentType::PresetRevert, 0));
        cloneButton = button(bar, "Clone", false, makeStaticHook(IntentType::SaveCloneAsk, 0));
        overwriteButton = button(bar, "Overwrite", true, makeStaticHook(IntentType::SaveOverwriteAsk, 0));
        for (lv_obj_t* b : {revertButton, cloneButton, overwriteButton}) lv_obj_set_style_pad_hor(b, px(12), 0);
        name("effects_title", effectsTitleLabel);
        name("effects_revert", revertButton);
        name("effects_clone", cloneButton);
        name("effects_overwrite", overwriteButton);

        const char* captions[2] = {"BEFORE THE AMP", "AMP AND AFTER"};
        // One line when the window is wide enough: the two halves side by side
        lv_obj_t* both = oneLine ? box(s, LV_FLEX_FLOW_ROW, kBlockGap) : s;
        if (oneLine) lv_obj_set_size(both, lv_pct(100), LV_SIZE_CONTENT);
        for (int line = 0; line < 2; ++line) {
            lv_obj_t* half = oneLine ? box(both, LV_FLEX_FLOW_COLUMN, 6) : s;
            if (oneLine) lv_obj_set_size(half, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            label(half, font(12), colors.textDim, captions[line]);
            chainLines[line] = box(half, LV_FLEX_FLOW_ROW, kBlockGap);
            lv_obj_set_size(chainLines[line], oneLine ? LV_SIZE_CONTENT : lv_pct(100), LV_SIZE_CONTENT);
            name(line == 0 ? "chain_before" : "chain_after", chainLines[line]);
        }
        if (!wide) {
            lv_obj_t* spacer = box(s, LV_FLEX_FLOW_ROW);
            lv_obj_set_size(spacer, px(1), px(1));
            lv_obj_set_flex_grow(spacer, 1);
        }

        moveBar = card(s);
        lv_obj_set_width(moveBar, lv_pct(100));
        lv_obj_set_style_pad_ver(moveBar, px(6), 0);
        lv_obj_set_style_bg_color(moveBar, color(colors.surfaceRaised), 0);
        moveLabel = label(moveBar, font(16), colors.text);
        lv_obj_set_flex_grow(moveLabel, 1);
        lv_label_set_long_mode(moveLabel, LV_LABEL_LONG_MODE_DOTS);
        moveBackButton = button(moveBar, LV_SYMBOL_LEFT, false, makeStaticHook(IntentType::MoveStep, -1));
        moveForwardButton = button(moveBar, LV_SYMBOL_RIGHT, false, makeStaticHook(IntentType::MoveStep, 1));
        name("move_done", button(moveBar, "Done", true, makeStaticHook(IntentType::MoveDone, 0)));
        name("move_back", moveBackButton);
        name("move_forward", moveForwardButton);
        name("move_text", moveLabel);
    }

    // One block's page: back, name and switch on top, the file of an amp or a cabinet, the parameters, then Change type and Remove
    void buildEffectPage(lv_obj_t* s) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        lv_obj_t* bar = box(s, LV_FLEX_FLOW_ROW, 10);
        lv_obj_set_size(bar, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t* back = backButton(bar, IntentType::PageBack);
        lv_obj_set_hidden(back, wide);  // the chain is above: there is nothing to go back to
        name("page_back", back);
        pageTitleLabel = label(bar, font(20), colors.text);
        lv_obj_set_flex_grow(pageTitleLabel, 1);
        lv_label_set_long_mode(pageTitleLabel, LV_LABEL_LONG_MODE_DOTS);
        pageSwitchHook = std::make_unique<Hook>(Hook{this, IntentType::EffectToggle, 0});
        pageSwitch = lv_switch_create(bar);
        lv_obj_set_ext_click_area(pageSwitch, px(kBarReach));
        lv_obj_set_size(pageSwitch, px(52), px(30));
        lv_obj_set_style_anim_duration(pageSwitch, 0, 0);
        lv_obj_set_style_bg_color(pageSwitch, color(colors.surfaceRaised), LV_PART_MAIN);
        lv_obj_set_style_bg_color(pageSwitch, color(colors.accent), LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(pageSwitch, color(colors.text), LV_PART_KNOB);
        lv_obj_add_event_cb(pageSwitch, effectSwitchCallback, LV_EVENT_VALUE_CHANGED, pageSwitchHook.get());
        name("page_title", pageTitleLabel);
        name("page_switch", pageSwitch);

        // The whole line opens the library, not only its button
        pageFileLine = card(s);
        lv_obj_set_width(pageFileLine, lv_pct(100));
        lv_obj_set_style_pad_ver(pageFileLine, px(8), 0);
        lv_obj_set_clickable(pageFileLine, true);
        label(pageFileLine, font(14), colors.textDim, LV_SYMBOL_FILE);
        pageFileLabel = label(pageFileLine, font(16), colors.text);
        lv_obj_set_flex_grow(pageFileLabel, 1);
        lv_label_set_long_mode(pageFileLabel, LV_LABEL_LONG_MODE_DOTS);
        pageFileHook = std::make_unique<Hook>(Hook{this, IntentType::LibraryOpen, 0});
        lv_obj_t* change = button(pageFileLine, "Change", false, pageFileHook.get());
        lv_obj_set_style_pad_ver(change, px(8), 0);
        lv_obj_add_event_cb(pageFileLine, clickCallback, LV_EVENT_CLICKED, pageFileHook.get());
        name("page_file", change);
        name("page_file_line", pageFileLine);

        // A sequencer's steps: how many, and one more or less at the end
        pageStepsBar = card(s);
        lv_obj_set_width(pageStepsBar, lv_pct(100));
        lv_obj_set_style_pad_ver(pageStepsBar, px(6), 0);
        pageStepsLabel = label(pageStepsBar, font(16), colors.text);
        lv_obj_set_flex_grow(pageStepsLabel, 1);
        pageRemoveStepHook = std::make_unique<Hook>(Hook{this, IntentType::StepRemove, 0});
        pageAddStepHook = std::make_unique<Hook>(Hook{this, IntentType::StepAdd, 0});
        pageRemoveStep = button(pageStepsBar, LV_SYMBOL_MINUS " Remove step", false, pageRemoveStepHook.get());
        pageAddStep = button(pageStepsBar, LV_SYMBOL_PLUS " Add step", true, pageAddStepHook.get());
        for (lv_obj_t* b : {pageRemoveStep, pageAddStep}) lv_obj_set_style_pad_ver(b, px(8), 0);
        name("page_steps", pageStepsLabel);
        name("page_add_step", pageAddStep);
        name("page_remove_step", pageRemoveStep);

        buildPagedList(s, pageList, "page_list");
        pageList.rowHeight = kFaderHeight;
        lv_obj_set_clickable(pageList.container, true);
        lv_obj_add_event_cb(pageList.container, pageSwipeCallback, LV_EVENT_CLICKED, &pageList);

        lv_obj_t* actions = box(s, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(actions, lv_pct(100), LV_SIZE_CONTENT);
        pageTypeButton = button(actions, "Change type", false, makeStaticHook(IntentType::PageType, 0));
        pageRemoveButton = button(actions, "Remove", false, makeStaticHook(IntentType::PageRemove, 0));
        lv_obj_set_style_bg_color(pageRemoveButton, color(colors.error), 0);
        name("page_type", pageTypeButton);
        name("page_remove", pageRemoveButton);
    }

    // The type picker: categories as coloured buttons, then the models of the chosen one
    void buildEffectPicker(lv_obj_t* s) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        lv_obj_t* bar = box(s, LV_FLEX_FLOW_ROW, 10);
        lv_obj_set_size(bar, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        name("picker_back", backButton(bar, IntentType::PickerBack));
        pickerTitleLabel = label(bar, font(20), colors.text);
        lv_obj_set_flex_grow(pickerTitleLabel, 1);
        lv_label_set_long_mode(pickerTitleLabel, LV_LABEL_LONG_MODE_DOTS);
        name("picker_title", pickerTitleLabel);
        pickerCategoryLine = box(s, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(pickerCategoryLine, lv_pct(100), LV_SIZE_CONTENT);
        buildPagedList(s, pickerList, "picker_list");
        lv_obj_set_style_pad_all(s, px(12), 0);
    }

    // The files of one folder of the models or impulse responses, with the folder button and a hint when there are none
    void buildLibrary(lv_obj_t* s) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        lv_obj_t* bar = folderBar(s, &libraryTitleLabel, makeStaticHook(IntentType::LibraryFolderOpen, 0), &libraryFolderButton);
        lv_obj_move_to_index(backButton(bar, IntentType::LibraryClose), 0);
        libraryPathLabel = label(s, font(14), colors.textDim);
        libraryHintLabel = label(s, font(16), colors.warning);
        lv_obj_set_width(libraryHintLabel, lv_pct(100));
        lv_label_set_long_mode(libraryHintLabel, LV_LABEL_LONG_MODE_WRAP);
        name("library_title", libraryTitleLabel);
        name("library_path", libraryPathLabel);
        name("library_hint", libraryHintLabel);
        name("library_open_folder", libraryFolderButton);
        buildPagedList(s, libraryList, "library_list");
        lv_obj_set_style_pad_all(s, px(12), 0);
    }

    // The sound cards of the computer: Outputs and Inputs, the device list, the input channel
    void buildAudio(lv_obj_t* s) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        lv_obj_t* bar = box(s, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(bar, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        name("audio_back", backButton(bar, IntentType::AudioClose));
        lv_obj_t* title = label(bar, font(20), colors.text, "Audio devices");
        lv_obj_set_flex_grow(title, 1);
        audioOutputsButton = button(bar, "Output", true, makeStaticHook(IntentType::AudioTab, 0));
        audioInputsButton = button(bar, "Input", false, makeStaticHook(IntentType::AudioTab, 1));
        for (lv_obj_t* b : {audioOutputsButton, audioInputsButton}) {
            lv_obj_set_style_pad_hor(b, px(14), 0);
            lv_obj_set_style_pad_ver(b, px(8), 0);
        }
        name("audio_tab_output", audioOutputsButton);
        name("audio_tab_input", audioInputsButton);
        audioStatusLabel = label(s, font(14), colors.textDim);
        lv_obj_set_width(audioStatusLabel, lv_pct(100));
        lv_label_set_long_mode(audioStatusLabel, LV_LABEL_LONG_MODE_DOTS);
        name("audio_status", audioStatusLabel);
        buildListScreen(s, audioList, "audio_list");
        lv_obj_set_style_pad_all(s, px(12), 0);
        audioChannelBar = card(s);
        lv_obj_set_width(audioChannelBar, lv_pct(100));
        lv_obj_set_style_bg_color(audioChannelBar, color(colors.surfaceRaised), 0);
        audioChannelLabel = label(audioChannelBar, font(16), colors.text);
        lv_obj_set_flex_grow(audioChannelLabel, 1);
        name("audio_channel_down", button(audioChannelBar, LV_SYMBOL_MINUS, false, makeStaticHook(IntentType::AudioChannel, -1)));
        name("audio_channel_up", button(audioChannelBar, LV_SYMBOL_PLUS, false, makeStaticHook(IntentType::AudioChannel, 1)));
        name("audio_channel", audioChannelLabel);
    }

    // The third-party software of this build, then the license text of one, a page at a time
    void buildLicenses(lv_obj_t* s) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        lv_obj_t* bar = box(s, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(bar, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        name("licenses_back", backButton(bar, IntentType::LicensesBack));
        licenseTitleLabel = label(bar, font(20), colors.text);
        lv_obj_set_flex_grow(licenseTitleLabel, 1);
        lv_label_set_long_mode(licenseTitleLabel, LV_LABEL_LONG_MODE_DOTS);
        name("licenses_title", licenseTitleLabel);
        buildListScreen(s, licenseList, "license_list");
        lv_obj_set_style_pad_all(s, px(12), 0);

        licenseTextBox = card(s);
        lv_obj_set_flex_flow(licenseTextBox, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_size(licenseTextBox, lv_pct(100), px(10));
        lv_obj_set_flex_grow(licenseTextBox, 1);
        lv_obj_set_scrollable(licenseTextBox, true);
        lv_obj_set_scroll_dir(licenseTextBox, LV_DIR_VER);
        licenseTextLabel = label(licenseTextBox, font(14), colors.text);
        lv_obj_set_width(licenseTextLabel, lv_pct(100));
        lv_label_set_long_mode(licenseTextLabel, LV_LABEL_LONG_MODE_WRAP);
        name("license_text", licenseTextLabel);

        licensePageBar = box(s, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(licensePageBar, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(licensePageBar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        licensePrevButton = button(licensePageBar, LV_SYMBOL_LEFT "  Previous", false, makeStaticHook(IntentType::LicensePage, -1));
        licensePageLabel = label(licensePageBar, font(16), colors.textDim);
        licenseNextButton = button(licensePageBar, "Next  " LV_SYMBOL_RIGHT, false, makeStaticHook(IntentType::LicensePage, 1));
        name("license_prev", licensePrevButton);
        name("license_next", licenseNextButton);
        name("license_page", licensePageLabel);
    }

    // The tracks of the card, and under them what is playing: progress, play or stop, level
    void buildPlayer(lv_obj_t* s) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        trackFolderBar = folderBar(s, &trackFolderLabel, makeStaticHook(IntentType::TrackFolderOpen, 0), &trackFolderButton);
        name("track_folder", trackFolderLabel);
        name("tracks_open_folder", trackFolderButton);
        buildListScreen(s, trackList, "track_list");
        playerEmpty = emptyState(s, "", "player_empty");
        name("player_empty_open", button(playerEmpty.actions, LV_SYMBOL_DIRECTORY "  Open folder", true, makeStaticHook(IntentType::TrackFolderOpen, 0)));
        lv_obj_t* now = card(s);
        playerCard = now;
        name("player_card", now);
        lv_obj_set_flex_flow(now, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(now, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_gap(now, px(8), 0);
        lv_obj_set_size(now, lv_pct(100), LV_SIZE_CONTENT);

        lv_obj_t* head = box(now, LV_FLEX_FLOW_ROW, 10);
        lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        playerTitleLabel = label(head, font(20), colors.text);
        lv_obj_set_flex_grow(playerTitleLabel, 1);
        lv_label_set_long_mode(playerTitleLabel, LV_LABEL_LONG_MODE_DOTS);
        playerTimeLabel = label(head, font(16), colors.textDim);
        // Rename and Delete apply to the loaded track when it is a recording
        renameButton = button(head, "Rename", false, makeStaticHook(IntentType::TrackRename, 0));
        deleteButton = button(head, LV_SYMBOL_TRASH, false, makeStaticHook(IntentType::TrackDelete, 0));
        for (lv_obj_t* b : {renameButton, deleteButton}) {
            lv_obj_set_style_pad_hor(b, px(12), 0);
            lv_obj_set_style_pad_ver(b, px(6), 0);
        }
        name("track_rename", renameButton);
        name("track_delete", deleteButton);

        // Seek bar: dragging or tapping moves the knob, the jump is sent when the finger lifts
        playerBar = lv_slider_create(now);
        lv_obj_set_size(playerBar, lv_pct(100), px(12));
        lv_slider_set_range(playerBar, 0, 1000);
        lv_obj_set_ext_click_area(playerBar, px(14));
        lv_obj_set_style_bg_color(playerBar, color(colors.surfaceRaised), LV_PART_MAIN);
        lv_obj_set_style_bg_color(playerBar, color(colors.accent), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(playerBar, color(colors.text), LV_PART_KNOB);
        lv_obj_set_style_pad_all(playerBar, px(8), LV_PART_KNOB);
        lv_obj_set_style_bg_opa(playerBar, LV_OPA_TRANSP, LV_PART_KNOB | LV_STATE_DISABLED);
        lv_obj_add_event_cb(playerBar, seekCallback, LV_EVENT_RELEASED, makeStaticHook(IntentType::TrackSeek, 0));

        lv_obj_t* controls = box(now, LV_FLEX_FLOW_ROW, 16);
        lv_obj_set_size(controls, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(controls, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        playerButton = button(controls, "Play", true, makeStaticHook(IntentType::TrackToggle, 0), &playerButtonLabel);
        lv_obj_set_width(playerButton, px(110));
        loopButton = button(controls, LV_SYMBOL_LOOP " Loop", false, makeStaticHook(IntentType::TrackLoop, 0), &loopLabel);
        recordButton = button(controls, "Record", false, makeStaticHook(IntentType::TrackRecord, 0), &recordLabel);
        lv_obj_set_width(recordButton, px(120));
        for (lv_obj_t* b : {loopButton, recordButton}) lv_obj_set_style_pad_hor(b, px(12), 0);
        name("track_loop", loopButton);
        name("track_record", recordButton);
        playerStatusLabel = label(controls, font(14), colors.textDim);
        lv_obj_set_flex_grow(playerStatusLabel, 1);
        lv_obj_set_style_max_height(playerStatusLabel, px(36), 0);  // two lines at most
        lv_label_set_long_mode(playerStatusLabel, LV_LABEL_LONG_MODE_DOTS);

        lv_obj_t* level = box(now, LV_FLEX_FLOW_ROW, 10);
        lv_obj_set_size(level, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(level, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t* levelHead = box(level, LV_FLEX_FLOW_COLUMN, 2);
        lv_obj_set_size(levelHead, px(100), LV_SIZE_CONTENT);
        label(levelHead, font(12), colors.textDim, "TRACK LEVEL");
        trackGainLabel = label(levelHead, font(20), colors.text);
        trackFader = makeFader(level, IntentType::TrackGain, -1, "track_slider");
        lv_obj_set_width(trackFader->row, px(10));
        lv_obj_set_flex_grow(trackFader->row, 1);
        name("player_title", playerTitleLabel);
        name("player_time", playerTimeLabel);
        name("player_bar", playerBar);
        name("player_button", playerButton);
        name("player_status", playerStatusLabel);
        name("track_gain", trackGainLabel);
    }

    // Full-screen modal: a dimmed backdrop that swallows touches, with the dialog content on top
    lv_obj_t* modal(lv_obj_t* root, int32_t w, int32_t h) {
        lv_obj_t* m = box(root, LV_FLEX_FLOW_COLUMN, 12);
        lv_obj_set_pos(m, 0, 0);
        lv_obj_set_size(m, w, h);
        lv_obj_set_style_bg_opa(m, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(m, color(colors.background), 0);
        lv_obj_set_style_pad_all(m, px(12), 0);
        if (rail) lv_obj_set_style_pad_hor(m, (w - px(kContentMax)) / 2, 0);
        lv_obj_set_clickable(m, true);
        lv_obj_set_hidden(m, true);
        return m;
    }

    void buildDialogs(lv_obj_t* root, int32_t w, int32_t h) {
        // Overwrite: a question and two buttons
        overwriteDialog = modal(root, w, h);
        lv_obj_set_flex_align(overwriteDialog, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t* ask = card(overwriteDialog);
        lv_obj_set_flex_flow(ask, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_size(ask, lv_pct(80), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_gap(ask, px(16), 0);
        lv_obj_set_flex_align(ask, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        overwriteLabel = label(ask, font(28), colors.text);
        overwriteDetailLabel = label(ask, font(14), colors.textDim);
        lv_obj_t* row = box(ask, LV_FLEX_FLOW_ROW, 10);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        name("overwrite_cancel", button(row, "Cancel", false, makeStaticHook(IntentType::SaveCancel, 0)));
        name("overwrite_confirm", button(row, "Overwrite", true, makeStaticHook(IntentType::SaveConfirm, 0), &overwriteConfirmLabel));
        name("overwrite_text", overwriteLabel);
        name("overwrite_dialog", overwriteDialog);

        // Clone: the name field, its buttons and the keyboard
        cloneDialog = modal(root, w, h);
        cloneCaptionLabel = label(cloneDialog, font(12), colors.textDim, "NAME OF THE COPY");
        cloneTextArea = lv_textarea_create(cloneDialog);
        lv_textarea_set_one_line(cloneTextArea, true);
        lv_textarea_set_max_length(cloneTextArea, 64);
        lv_obj_set_width(cloneTextArea, lv_pct(100));
        lv_obj_set_style_text_font(cloneTextArea, font(20), 0);
        lv_obj_set_style_text_color(cloneTextArea, color(colors.text), 0);
        lv_obj_set_style_bg_color(cloneTextArea, color(colors.surface), 0);
        lv_obj_set_style_border_color(cloneTextArea, color(colors.accent), 0);
        lv_obj_set_style_border_width(cloneTextArea, px(2), 0);
        lv_obj_set_style_pad_all(cloneTextArea, px(10), 0);
        lv_obj_set_style_anim_duration(cloneTextArea, 0, LV_PART_CURSOR);  // a steady cursor keeps screenshots stable
        lv_obj_set_style_border_color(cloneTextArea, color(colors.accent), LV_PART_CURSOR);
        lv_obj_add_state(cloneTextArea, LV_STATE_FOCUSED);
        lv_obj_add_event_cb(cloneTextArea, textCallback, LV_EVENT_VALUE_CHANGED, makeStaticHook(IntentType::CloneText, 0));
        name("clone_text", cloneTextArea);

        lv_obj_t* buttons = box(cloneDialog, LV_FLEX_FLOW_ROW, 10);
        lv_obj_set_size(buttons, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(buttons, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        name("clone_cancel", button(buttons, "Cancel", false, makeStaticHook(IntentType::SaveCancel, 0)));
        cloneSaveButton = button(buttons, "Save copy", true, makeStaticHook(IntentType::SaveConfirm, 0), &cloneSaveLabel);
        name("clone_save", cloneSaveButton);

        lv_obj_t* spacer = box(cloneDialog, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(spacer, px(1), px(1));
        lv_obj_set_flex_grow(spacer, 1);

        keyboard = lv_keyboard_create(cloneDialog);
        lv_obj_set_size(keyboard, lv_pct(100), px(230));
        lv_keyboard_set_textarea(keyboard, cloneTextArea);
        lv_obj_set_style_bg_color(keyboard, color(colors.surface), 0);
        lv_obj_set_style_pad_all(keyboard, px(4), 0);
        lv_obj_set_style_pad_gap(keyboard, px(4), 0);
        lv_obj_set_style_bg_color(keyboard, color(colors.surfaceRaised), LV_PART_ITEMS);
        lv_obj_set_style_text_color(keyboard, color(colors.text), LV_PART_ITEMS);
        lv_obj_set_style_bg_color(keyboard, color(colors.accent), LV_PART_ITEMS | LV_STATE_CHECKED);
        lv_obj_set_style_bg_opa(keyboard, LV_OPA_COVER, LV_PART_ITEMS);
        lv_obj_set_style_shadow_width(keyboard, 0, LV_PART_ITEMS);
        lv_obj_set_style_border_width(keyboard, 0, LV_PART_ITEMS);
        lv_obj_set_style_text_font(keyboard, font(20), LV_PART_ITEMS);
        lv_obj_add_event_cb(keyboard, keyCallback, LV_EVENT_READY, makeStaticHook(IntentType::SaveConfirm, 0));
        lv_obj_add_event_cb(keyboard, keyCallback, LV_EVENT_CANCEL, makeStaticHook(IntentType::SaveCancel, 0));
        // Room codes are hexadecimal: 16 large keys, Backspace and OK
        static const char* const kHexMap[] = {"0", "1", "2", "3", "4", "5", "\n", "6", "7", "8", "9", "A", "B", "\n",
                                              "C", "D", "E", "F", LV_SYMBOL_BACKSPACE, LV_SYMBOL_OK, ""};
        constexpr auto kKey = static_cast<lv_buttonmatrix_ctrl_t>(LV_BUTTONMATRIX_CTRL_NO_REPEAT | 1);
        constexpr auto kAction = static_cast<lv_buttonmatrix_ctrl_t>(LV_BUTTONMATRIX_CTRL_CHECKED | 1);
        static const lv_buttonmatrix_ctrl_t kHexCtrl[] = {kKey, kKey, kKey, kKey, kKey, kKey, kKey,    kKey,   kKey,
                                                          kKey, kKey, kKey, kKey, kKey, kKey, kKey, kAction, kAction};
        lv_keyboard_set_map(keyboard, LV_KEYBOARD_MODE_USER_1, kHexMap, kHexCtrl);
        // The code of a preset: ten digits
        static const char* const kDigitMap[] = {"1", "2", "3", "4", "5", LV_SYMBOL_BACKSPACE, "\n", "6", "7", "8", "9", "0", LV_SYMBOL_OK, ""};
        static const lv_buttonmatrix_ctrl_t kDigitCtrl[] = {kKey, kKey, kKey, kKey, kKey, kAction, kKey, kKey, kKey, kKey, kKey, kAction};
        lv_keyboard_set_map(keyboard, LV_KEYBOARD_MODE_USER_2, kDigitMap, kDigitCtrl);
        name("clone_keyboard", keyboard);
        name("clone_dialog", cloneDialog);
    }

    void buildRooms(lv_obj_t* s) {
        lv_obj_set_style_pad_all(s, px(12), 0);
        // Make a room, join one with its code, leave the active one
        lv_obj_t* actions = box(s, LV_FLEX_FLOW_ROW, 8);
        roomBar = actions;
        lv_obj_set_size(actions, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(actions, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        roomActions = box(actions, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(roomActions, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(roomActions, 1);
        name("room_create", button(roomActions, LV_SYMBOL_PLUS "  Create room", true, makeStaticHook(IntentType::RoomCreate, 0)));
        name("room_join", button(roomActions, LV_SYMBOL_KEYBOARD "  Join with code", false, makeStaticHook(IntentType::RoomJoinAsk, 0)));
        roomLeaveButton = button(actions, "Leave", false, makeStaticHook(IntentType::RoomLeave, 0));
        name("room_leave", roomLeaveButton);

        // The active room: its code to give to the others, how it is connected, Rename and Forget
        lv_obj_t* status = card(s);
        roomCard = status;
        lv_obj_set_size(status, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(status, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(status, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t* texts = box(status, LV_FLEX_FLOW_COLUMN, 2);
        lv_obj_set_size(texts, px(10), LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(texts, 1);
        roomCodeLabel = label(texts, font(28), colors.accent);
        name("room_code", roomCodeLabel);
        roomStatusLabel = label(texts, font(14), colors.text);
        lv_obj_set_width(roomStatusLabel, lv_pct(100));
        lv_label_set_long_mode(roomStatusLabel, LV_LABEL_LONG_MODE_WRAP);
        name("room_status", roomStatusLabel);
        roomManage = box(status, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(roomManage, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        name("room_rename", button(roomManage, "Rename", false, makeStaticHook(IntentType::RoomRenameAsk, 0)));
        name("room_forget", button(roomManage, "Forget", false, makeStaticHook(IntentType::RoomForgetAsk, 0)));

        // Who is heard from the room, with a local mute; hidden while no remote stream is received
        peerSection = box(s, LV_FLEX_FLOW_COLUMN, 6);
        lv_obj_set_size(peerSection, lv_pct(100), LV_SIZE_CONTENT);
        label(peerSection, font(12), colors.textDim, "HEARD IN THE ROOM");
        peerBox = box(peerSection, LV_FLEX_FLOW_COLUMN, 6);
        lv_obj_set_size(peerBox, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_max_height(peerBox, px(130), 0);
        lv_obj_set_scrollable(peerBox, true);
        lv_obj_set_scroll_dir(peerBox, LV_DIR_VER);
        scrollbar(peerBox);
        name("peer_list", peerBox);
        lv_obj_set_hidden(peerSection, true);

        // The rooms this node knows: a tap joins one
        roomList.container = box(s, LV_FLEX_FLOW_COLUMN, 8);
        lv_obj_set_size(roomList.container, lv_pct(100), px(10));
        lv_obj_set_flex_grow(roomList.container, 1);
        lv_obj_set_scrollable(roomList.container, true);
        lv_obj_set_scroll_dir(roomList.container, LV_DIR_VER);
        scrollbar(roomList.container);
        name("room_list", roomList.container);
        roomsEmpty = emptyState(s, "Play together", "rooms_empty");
        name("rooms_empty_create", button(roomsEmpty.actions, LV_SYMBOL_PLUS "  Create room", true, makeStaticHook(IntentType::RoomCreate, 0)));
        name("rooms_empty_join", button(roomsEmpty.actions, LV_SYMBOL_KEYBOARD "  Join with code", false, makeStaticHook(IntentType::RoomJoinAsk, 0)));
    }

    // Caption and value on one line, the slider under it, the range under the slider
    lv_obj_t* sliderSection(lv_obj_t* parent, const char* caption, const char* sliderName, IntentType type, lv_obj_t** value,
                            std::unique_ptr<Fader>& fader, lv_obj_t** minLabel, lv_obj_t** maxLabel) {
        lv_obj_t* sec = box(parent, LV_FLEX_FLOW_COLUMN, 6);
        lv_obj_set_size(sec, lv_pct(100), LV_SIZE_CONTENT);

        lv_obj_t* head = box(sec, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
        label(head, font(12), colors.textDim, caption);
        *value = label(head, font(28), colors.text);

        fader = makeFader(sec, type, -1, sliderName);

        lv_obj_t* scale = box(sec, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(scale, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(scale, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        *minLabel = label(scale, font(12), colors.textDim);
        *maxLabel = label(scale, font(12), colors.textDim);
        return sec;
    }

    void buildVolume(lv_obj_t* s) {
        lv_obj_set_style_pad_gap(s, px(14), 0);
        sliderSection(s, "INPUT GAIN", "gain_slider", IntentType::Gain, &gainValueLabel, gainFader, &gainMinLabel, &gainMaxLabel);
        sliderSection(s, "OUTPUT VOLUME", "volume_slider", IntentType::Volume, &volumeBigLabel, volumeFader, &volumeMinLabel,
                      &volumeMaxLabel);
        name("gain_value", gainValueLabel);
        name("volume_value", volumeBigLabel);

        lv_obj_t* muteRow = card(s);
        lv_obj_set_size(muteRow, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(muteRow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        label(muteRow, font(20), colors.text, "Mute output");
        muteSwitch = lv_switch_create(muteRow);
        lv_obj_set_size(muteSwitch, px(52), px(30));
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
        mixStatusLabel = label(status, font(16), colors.text);
        name("mix_status", mixStatusLabel);
    }

    // A transparent circle centered in the tuner stage
    lv_obj_t* tunerCircle(lv_obj_t* stage, int32_t size) {
        lv_obj_t* c = lv_obj_create(stage);
        lv_obj_remove_style_all(c);
        lv_obj_set_scrollable(c, false);
        lv_obj_set_clickable(c, false);
        lv_obj_set_size(c, size, size);
        lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
        lv_obj_align(c, LV_ALIGN_CENTER, 0, 0);
        return c;
    }

    // One small caption over a value, for the readouts on both sides of the bubble
    lv_obj_t* tunerReadout(lv_obj_t* stage, lv_align_t where, const char* caption, lv_obj_t** value) {
        lv_obj_t* col = box(stage, LV_FLEX_FLOW_COLUMN, 2);
        lv_obj_set_size(col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        label(col, font(12), colors.textDim, caption);
        *value = label(col, font(28), colors.text);
        lv_obj_align(col, where, 0, 0);
        return col;
    }

    // The bubble: a ring marks the pitch, the bubble swells past it when the string is sharp and shrinks inside it when flat
    void buildTuner(lv_obj_t* s, int32_t stageW, int32_t stageH) {
        lv_obj_t* stage = lv_obj_create(s);
        lv_obj_remove_style_all(stage);
        lv_obj_set_scrollable(stage, false);
        lv_obj_set_size(stage, stageW, stageH);

        // Leaves room for the two readouts on a narrow panel
        tunerRingSize = std::min(stageH * 52 / 100, stageW * 40 / 100);
        tunerBubble = tunerCircle(stage, tunerRingSize);
        lv_obj_set_style_bg_opa(tunerBubble, LV_OPA_60, 0);
        lv_obj_set_style_bg_color(tunerBubble, color(colors.textDim), 0);
        tunerRing = tunerCircle(stage, tunerRingSize);
        lv_obj_set_style_border_width(tunerRing, px(4), 0);
        lv_obj_set_style_border_color(tunerRing, color(colors.textDim), 0);

        lv_obj_t* noteRow = box(stage, LV_FLEX_FLOW_ROW, 4);
        lv_obj_set_size(noteRow, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_align(noteRow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        tunerNoteLabel = label(noteRow, font(40), colors.text);
        tunerOctaveLabel = label(noteRow, font(20), colors.textDim);
        lv_obj_align(noteRow, LV_ALIGN_CENTER, 0, 0);

        tunerHintLabel = label(stage, font(20), colors.text);
        lv_obj_align(tunerHintLabel, LV_ALIGN_TOP_MID, 0, 0);
        tunerReferenceLabel = label(stage, font(14), colors.textDim);
        lv_obj_align(tunerReferenceLabel, LV_ALIGN_BOTTOM_MID, 0, 0);
        tunerReadout(stage, LV_ALIGN_LEFT_MID, "FREQUENCY", &tunerFrequencyLabel);
        tunerReadout(stage, LV_ALIGN_RIGHT_MID, "CENTS", &tunerCentsLabel);

        name("tuner_bubble", tunerBubble);
        name("tuner_ring", tunerRing);
        name("tuner_note", tunerNoteLabel);
    }

    void applyTuner(const ViewModel& v) {
        lv_obj_set_hidden(tunerButton, !v.tunerAvailable);
        const int32_t size = std::max<int32_t>(px(24), tunerRingSize * v.tunerBubblePermille / 1000);
        lv_obj_set_size(tunerBubble, size, size);
        lv_obj_align(tunerBubble, LV_ALIGN_CENTER, 0, 0);
        setStyle(LV_STYLE_BG_COLOR, tunerBubble, color(v.tunerVoiced ? severityColor(v.tunerSeverity) : colors.textDim), 0);
        setStyle(LV_STYLE_BG_OPA, tunerBubble, v.tunerVoiced ? LV_OPA_60 : LV_OPA_20, 0);
        setStyle(LV_STYLE_BORDER_COLOR, tunerRing, color(v.tunerInTune ? colors.ok : colors.textDim), 0);
        setText(tunerNoteLabel, v.tunerNote);
        setStyle(LV_STYLE_TEXT_COLOR, tunerNoteLabel, color(v.tunerVoiced ? colors.text : colors.textDim), 0);
        setText(tunerOctaveLabel, v.tunerOctave);
        setText(tunerHintLabel, v.tunerHint);
        setStyle(LV_STYLE_TEXT_COLOR, tunerHintLabel, color(v.tunerVoiced ? severityColor(v.tunerSeverity) : colors.textDim), 0);
        setText(tunerCentsLabel, v.tunerVoiced ? v.tunerCentsText : "--");
        setText(tunerFrequencyLabel, v.tunerVoiced ? v.tunerFrequencyText : "--");
        setText(tunerReferenceLabel, v.tunerReferenceText);
    }

    void buildSettings(lv_obj_t* s) {
        lv_obj_set_scrollable(s, true);
        lv_obj_set_scroll_dir(s, LV_DIR_VER);
        scrollbar(s);
        label(s, font(12), colors.textDim, "OPERATING MODE");
        modeList.container = box(s, LV_FLEX_FLOW_ROW, 8);
        lv_obj_set_size(modeList.container, lv_pct(100), LV_SIZE_CONTENT);
        name("mode_list", modeList.container);

        // A standalone node on a computer: the sound card it plays through
        audioSection = box(s, LV_FLEX_FLOW_COLUMN, 12);
        lv_obj_set_size(audioSection, lv_pct(100), LV_SIZE_CONTENT);
        label(audioSection, font(12), colors.textDim, "AUDIO DEVICES");
        audioButton = card(audioSection);
        lv_obj_set_width(audioButton, lv_pct(100));
        setStyle(LV_STYLE_BG_COLOR, audioButton, color(colors.surfaceRaised), 0);
        setStyle(LV_STYLE_BG_OPA, audioButton, LV_OPA_70, LV_STATE_PRESSED);
        lv_obj_set_clickable(audioButton, true);
        label(audioButton, font(16), colors.text, LV_SYMBOL_AUDIO);
        audioSummaryLabel = label(audioButton, font(16), colors.text);
        lv_obj_set_flex_grow(audioSummaryLabel, 1);
        lv_label_set_long_mode(audioSummaryLabel, LV_LABEL_LONG_MODE_DOTS);
        label(audioButton, font(16), colors.textDim, LV_SYMBOL_RIGHT);
        lv_obj_add_event_cb(audioButton, clickCallback, LV_EVENT_CLICKED, makeStaticHook(IntentType::AudioOpen, 0));
        name("audio_settings", audioButton);
        name("audio_summary", audioSummaryLabel);

        // The name the other musicians of the room see
        playerSection = box(s, LV_FLEX_FLOW_COLUMN, 12);
        lv_obj_set_size(playerSection, lv_pct(100), LV_SIZE_CONTENT);
        label(playerSection, font(12), colors.textDim, "PLAYER NAME");
        lv_obj_t* nameCard = card(playerSection);
        lv_obj_set_width(nameCard, lv_pct(100));
        setStyle(LV_STYLE_BG_COLOR, nameCard, color(colors.surfaceRaised), 0);
        setStyle(LV_STYLE_BG_OPA, nameCard, LV_OPA_70, LV_STATE_PRESSED);
        lv_obj_set_clickable(nameCard, true);
        playerNameLabel = label(nameCard, font(16), colors.text);
        lv_obj_set_flex_grow(playerNameLabel, 1);
        lv_label_set_long_mode(playerNameLabel, LV_LABEL_LONG_MODE_DOTS);
        label(nameCard, font(16), colors.textDim, LV_SYMBOL_EDIT);
        lv_obj_add_event_cb(nameCard, clickCallback, LV_EVENT_CLICKED, makeStaticHook(IntentType::PlayerNameAsk, 0));
        name("player_name", nameCard);

        // A device whose case holds the panel the other way up
        screenSection = box(s, LV_FLEX_FLOW_COLUMN, 12);
        lv_obj_set_size(screenSection, lv_pct(100), LV_SIZE_CONTENT);
        label(screenSection, font(12), colors.textDim, "SCREEN");
        lv_obj_t* screenCard = card(screenSection);
        lv_obj_set_width(screenCard, lv_pct(100));
        setStyle(LV_STYLE_BG_COLOR, screenCard, color(colors.surfaceRaised), 0);
        setStyle(LV_STYLE_BG_OPA, screenCard, LV_OPA_70, LV_STATE_PRESSED);
        lv_obj_set_clickable(screenCard, true);
        screenTurnLabel = label(screenCard, font(16), colors.text);
        lv_obj_set_flex_grow(screenTurnLabel, 1);
        label(screenCard, font(16), colors.textDim, LV_SYMBOL_REFRESH);
        lv_obj_add_event_cb(screenCard, clickCallback, LV_EVENT_CLICKED, makeStaticHook(IntentType::ScreenTurn, 0));
        name("screen_turn", screenCard);

        // A pedal updates its own firmware, when asked
        updateSection = box(s, LV_FLEX_FLOW_COLUMN, 12);
        lv_obj_set_size(updateSection, lv_pct(100), LV_SIZE_CONTENT);
        label(updateSection, font(12), colors.textDim, "UPDATE");
        lv_obj_t* updateCard = card(updateSection);
        lv_obj_set_width(updateCard, lv_pct(100));
        setStyle(LV_STYLE_BG_COLOR, updateCard, color(colors.surfaceRaised), 0);
        setStyle(LV_STYLE_BG_OPA, updateCard, LV_OPA_70, LV_STATE_PRESSED);
        lv_obj_set_clickable(updateCard, true);
        updateLabel = label(updateCard, font(16), colors.text);
        lv_obj_set_flex_grow(updateLabel, 1);
        lv_label_set_long_mode(updateLabel, LV_LABEL_LONG_MODE_WRAP);
        label(updateCard, font(16), colors.textDim, LV_SYMBOL_DOWNLOAD);
        lv_obj_add_event_cb(updateCard, clickCallback, LV_EVENT_CLICKED, makeStaticHook(IntentType::UpdateTouch, 0));
        name("update", updateCard);

        // The third-party software of this build and its licenses
        label(s, font(12), colors.textDim, "ABOUT");
        lv_obj_t* licensesCard = card(s);
        lv_obj_set_width(licensesCard, lv_pct(100));
        setStyle(LV_STYLE_BG_COLOR, licensesCard, color(colors.surfaceRaised), 0);
        setStyle(LV_STYLE_BG_OPA, licensesCard, LV_OPA_70, LV_STATE_PRESSED);
        lv_obj_set_clickable(licensesCard, true);
        lv_obj_t* licensesLabel = label(licensesCard, font(16), colors.text, "Open source licenses");
        lv_obj_set_flex_grow(licensesLabel, 1);
        label(licensesCard, font(16), colors.textDim, LV_SYMBOL_RIGHT);
        lv_obj_add_event_cb(licensesCard, clickCallback, LV_EVENT_CLICKED, makeStaticHook(IntentType::LicensesOpen, 0));
        name("licenses", licensesCard);

        label(s, font(12), colors.textDim, "DEVICE");
        infoBox = card(s);
        lv_obj_set_flex_flow(infoBox, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(infoBox, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_gap(infoBox, px(8), 0);
        lv_obj_set_size(infoBox, lv_pct(100), LV_SIZE_CONTENT);
    }

    // The tabs: a bar at the bottom, or a rail on the left of a large window
    void buildNav(lv_obj_t* root, int32_t w, int32_t h, int32_t navH) {
        lv_obj_t* bar = box(root, rail ? LV_FLEX_FLOW_COLUMN : LV_FLEX_FLOW_ROW, 6);
        lv_obj_set_pos(bar, 0, rail ? 0 : h - navH);
        lv_obj_set_size(bar, rail ? contentX : w, rail ? h : navH);
        setStyle(LV_STYLE_BG_OPA, bar, LV_OPA_COVER, 0);
        setStyle(LV_STYLE_BG_COLOR, bar, color(colors.surface), 0);
        lv_obj_set_style_pad_all(bar, px(8), 0);
        // One button per screen except Mix, which takes the place of Presets; the slot is the screen number
        const char* labels[kNavCount] = {"Home", "Presets", "Effects", "Player", "Rooms", "Volume", "Settings"};
        const char* names[kNavCount] = {"home", "presets", "effects", "player", "rooms", "volume", "settings"};
        for (int i = 0; i < kNavCount; ++i) {
            lv_obj_t* b = button(bar, labels[i], false, makeStaticHook(IntentType::Screen, i), &navLabels[i]);
            lv_obj_set_style_pad_hor(b, px(4), 0);
            // Seven tabs do not fit the portrait panel at the usual size
            if (!rail && units(config.width) < 560) lv_obj_set_style_text_font(navLabels[i], font(14), 0);
            if (rail) {
                lv_obj_set_size(b, lv_pct(100), px(52));
            } else {
                lv_obj_set_flex_grow(b, 1);
                lv_obj_set_height(b, lv_pct(100));
            }
            navButtons[i] = b;
            name(std::string("nav_") + names[i], b);
            if (i == 1) name("nav_mix", b);  // the second tab shows Mix when there is no guitar chain
        }
    }

    // Centered at the bottom of the screens, just above the navigation bar
    void alignToast() { lv_obj_align(toast, LV_ALIGN_BOTTOM_MID, contentX / 2, -px(rail ? 16 : kNavHeight + 12)); }

    void buildToast(lv_obj_t* root) {
        toast = box(root, LV_FLEX_FLOW_ROW);
        lv_obj_set_floating(toast, true);
        lv_obj_set_clickable(toast, false);
        lv_obj_set_size(toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        setStyle(LV_STYLE_BG_OPA, toast, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(toast, px(10), 0);
        lv_obj_set_style_pad_hor(toast, px(18), 0);
        lv_obj_set_style_pad_ver(toast, px(10), 0);
        alignToast();
        toastLabel = label(toast, font(16), colors.accentText);
        lv_obj_set_hidden(toast, true);
        name("toast", toast);
    }

    // --- Apply the view model ---
    void styleRow(RowWidgets& r, const Row& row) {
        const uint32_t bg = row.selected ? colors.surfaceRaised : colors.surface;
        setStyle(LV_STYLE_BG_COLOR, r.box, color(bg), 0);
        // The marker keeps its width when hidden so the text does not move
        setStyle(LV_STYLE_BORDER_WIDTH, r.box, px(3), 0);
        setStyle(LV_STYLE_BORDER_OPA, r.box, row.active || row.selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        setStyle(LV_STYLE_BORDER_SIDE, r.box, LV_BORDER_SIDE_LEFT, 0);
        setStyle(LV_STYLE_BORDER_COLOR, r.box, color(row.selected ? colors.warning : colors.accent), 0);
        const uint32_t textColor = !row.enabled ? colors.textDim : row.active ? colors.accent : colors.text;
        setStyle(LV_STYLE_TEXT_COLOR, r.text, color(textColor), 0);
        setStyle(LV_STYLE_TEXT_COLOR, r.detail, color(row.active ? colors.accent : colors.textDim), 0);
        lv_obj_set_clickable(r.box, row.enabled);
        setText(r.text, rowText(row));
        setText(r.detail, row.detail);
        if (r.action) {
            lv_obj_set_hidden(r.action, !row.selected);
            lv_obj_set_hidden(r.detail, row.selected);
            if (row.selected) named["preset_confirm"] = r.action;
        }
    }

    Hook* makeConfirmHook() {
        if (!confirmHook) confirmHook = std::make_unique<Hook>(Hook{this, IntentType::PresetConfirm, 0});
        return confirmHook.get();
    }

    // The row text behind the symbol of what it leads to
    static std::string rowText(const Row& row) {
        switch (row.icon) {
            case RowIcon::Folder: return LV_SYMBOL_DIRECTORY "  " + row.text;
            case RowIcon::Back: return LV_SYMBOL_LEFT "  " + row.text;
            case RowIcon::File: return LV_SYMBOL_FILE "  " + row.text;
            case RowIcon::None: break;
        }
        return row.text;
    }

    // `tall` is for the lists used while playing; `horizontal` lays the rows out as equal buttons (modes), otherwise as full-width list lines
    void applyList(List& list, const std::vector<Row>& rows, IntentType type, const std::string& prefix, bool horizontal, bool tall = false) {
        std::string signature;
        for (const Row& r : rows) signature += rowText(r) + "\n" + r.detail + "\n" + (r.enabled ? "1" : "0") + "\n";
        if (signature != list.signature || list.rows.size() != rows.size()) {
            for (auto it = named.begin(); it != named.end();) it = it->first.compare(0, prefix.size(), prefix) == 0 ? named.erase(it) : std::next(it);
            if (type == IntentType::PresetRow) named.erase("preset_confirm");
            if (tall) list.scrollTo = std::max<int32_t>(0, lv_obj_get_scroll_y(list.container));
            lv_obj_clean(list.container);
            list.rows.clear();
            list.hooks.clear();
            for (size_t i = 0; i < rows.size(); ++i) {
                list.hooks.push_back(std::make_unique<Hook>(Hook{this, type, static_cast<int>(i)}));
                RowWidgets r;
                r.box = box(list.container, LV_FLEX_FLOW_ROW, 8);
                setStyle(LV_STYLE_BG_OPA, r.box, LV_OPA_COVER, 0);
                lv_obj_set_style_radius(r.box, px(10), 0);
                lv_obj_set_style_pad_hor(r.box, px(16), 0);
                lv_obj_set_style_pad_ver(r.box, px(horizontal ? 14 : 16), 0);
                lv_obj_set_clickable(r.box, true);
                lv_obj_set_flex_align(r.box, horizontal ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                                      LV_FLEX_ALIGN_CENTER);
                if (horizontal) {
                    lv_obj_set_flex_grow(r.box, 1);
                    lv_obj_set_height(r.box, LV_SIZE_CONTENT);
                } else {
                    lv_obj_set_size(r.box, rowWidth(list), tall ? px(kTallRow) : static_cast<int32_t>(LV_SIZE_CONTENT));
                    lv_obj_set_ext_click_area(r.box, px(kRowGap / 2));  // no dead line between two rows
                }
                r.text = label(r.box, font(20), colors.text);
                r.detail = label(r.box, font(16), colors.textDim);
                if (!horizontal) lv_obj_set_flex_grow(r.text, 1);
                lv_obj_add_event_cb(r.box, tall ? pagedRowCallback : clickCallback, LV_EVENT_CLICKED, list.hooks.back().get());
                if (tall) lv_label_set_long_mode(r.text, LV_LABEL_LONG_MODE_DOTS);
                if (type == IntentType::PresetRow) {
                    r.action = button(r.box, "Activate", true, makeConfirmHook());
                    lv_obj_set_size(r.action, px(180), px(kTallRow - 8));
                    lv_obj_set_style_text_font(lv_obj_get_child(r.action, 0), font(20), 0);
                    lv_obj_set_ext_click_area(r.action, px(10));
                    lv_obj_set_style_pad_right(r.box, px(4), 0);
                    lv_obj_set_style_margin_right(r.detail, px(12), 0);
                }
                named[prefix + std::to_string(i)] = r.box;
                list.rows.push_back(r);
            }
            list.signature = signature;
        }
        for (size_t i = 0; i < rows.size(); ++i) styleRow(list.rows[i], rows[i]);
    }

    // One row per stream heard from a peer on the Rooms screen: name, level and a Mute button; rebuilt only when the rows change
    void applyPeers(const ViewModel& v) {
        std::vector<size_t> remote;  // indexes into v.streams, which the mute intent uses
        for (size_t i = 0; i < v.streams.size(); ++i) {
            if (v.streams[i].remote) remote.push_back(i);
        }
        lv_obj_set_hidden(peerSection, remote.empty());
        std::string signature;
        for (const size_t i : remote) signature += std::to_string(i) + ":" + v.streams[i].name + "\n";
        if (signature != peerSignature || peerWidgets.size() != remote.size()) {
            for (auto it = named.begin(); it != named.end();) it = it->first.compare(0, 5, "peer_") == 0 && it->first != "peer_list" ? named.erase(it) : std::next(it);
            lv_obj_clean(peerBox);
            peerWidgets.clear();
            peerHooks.clear();
            for (size_t k = 0; k < remote.size(); ++k) {
                const size_t i = remote[k];
                peerHooks.push_back(std::make_unique<Hook>(Hook{this, IntentType::StreamMute, static_cast<int>(i)}));
                PeerWidgets w;
                lv_obj_t* row = box(peerBox, LV_FLEX_FLOW_ROW, 10);
                lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
                lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
                setStyle(LV_STYLE_BG_OPA, row, LV_OPA_COVER, 0);
                setStyle(LV_STYLE_BG_COLOR, row, color(colors.surface), 0);
                lv_obj_set_style_radius(row, px(12), 0);
                lv_obj_set_style_pad_hor(row, px(14), 0);
                lv_obj_set_style_pad_ver(row, px(6), 0);
                lv_obj_t* title = label(row, font(20), colors.text, v.streams[i].name.c_str());
                lv_obj_set_flex_grow(title, 1);
                lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
                w.gainLabel = label(row, font(16), colors.text);
                w.mute = button(row, "Mute", false, peerHooks.back().get(), &w.muteLabel);
                named["peer_mute_" + std::to_string(k)] = w.mute;
                peerWidgets.push_back(w);
            }
            peerSignature = signature;
        }
        for (size_t k = 0; k < remote.size(); ++k) {
            const StreamRow& r = v.streams[remote[k]];
            PeerWidgets& w = peerWidgets[k];
            setText(w.gainLabel, r.gainText);
            setStyle(LV_STYLE_TEXT_COLOR, w.gainLabel, color(r.muted ? colors.error : colors.textDim), 0);
            setStyle(LV_STYLE_BG_COLOR, w.mute, color(r.muted ? colors.error : colors.surfaceRaised), 0);
            setStyle(LV_STYLE_TEXT_COLOR, w.muteLabel, color(r.muted ? colors.accentText : colors.text), 0);
        }
    }

    // One card per remote stream: name, level, a slider and a mute button; rebuilt only when the stream names change
    void applyMix(const ViewModel& v) {
        std::string signature;
        for (const StreamRow& r : v.streams) signature += r.name + "\n";
        if (signature != mixSignature || streamWidgets.size() != v.streams.size()) {
            for (auto it = named.begin(); it != named.end();) it = it->first.compare(0, 4, "mix_") == 0 && it->first != "mix_list" && it->first != "mix_status" ? named.erase(it) : std::next(it);
            lv_obj_clean(mixList.container);
            streamWidgets.clear();
            mixFaders.clear();
            mixList.hooks.clear();
            for (size_t i = 0; i < v.streams.size(); ++i) {
                const int idx = static_cast<int>(i);
                mixList.hooks.push_back(std::make_unique<Hook>(Hook{this, IntentType::StreamMute, idx}));
                Hook* muteHook = mixList.hooks.back().get();

                StreamWidgets w;
                lv_obj_t* c = box(mixList.container, LV_FLEX_FLOW_COLUMN, 8);
                lv_obj_set_size(c, lv_pct(100), LV_SIZE_CONTENT);
                setStyle(LV_STYLE_BG_OPA, c, LV_OPA_COVER, 0);
                setStyle(LV_STYLE_BG_COLOR, c, color(colors.surface), 0);
                lv_obj_set_style_radius(c, px(12), 0);
                lv_obj_set_style_pad_all(c, px(14), 0);

                lv_obj_t* head = box(c, LV_FLEX_FLOW_ROW, 10);
                lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
                lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
                lv_obj_t* title = label(head, font(20), colors.text, v.streams[i].name.c_str());
                lv_obj_set_flex_grow(title, 1);
                lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
                w.gainLabel = label(head, font(20), colors.text);
                w.mute = button(head, "Mute", false, muteHook, &w.muteLabel);

                mixFaders.push_back(makeFader(c, IntentType::StreamGain, idx, "mix_slider_" + std::to_string(i)));
                w.fader = mixFaders.back().get();
                named["mix_mute_" + std::to_string(i)] = w.mute;
                streamWidgets.push_back(w);
            }
            mixSignature = signature;
        }
        for (size_t i = 0; i < v.streams.size(); ++i) {
            const StreamRow& r = v.streams[i];
            StreamWidgets& w = streamWidgets[i];
            setText(w.gainLabel, r.gainText);
            setStyle(LV_STYLE_TEXT_COLOR, w.gainLabel, color(r.muted ? colors.error : colors.text), 0);
            applyFader(*w.fader, static_cast<int>(v.minStreamGainDb), static_cast<int>(v.maxStreamGainDb), static_cast<int>(r.gainDb));
            setStyle(LV_STYLE_BG_COLOR, w.mute, color(r.muted ? colors.error : colors.surfaceRaised), 0);
            setStyle(LV_STYLE_TEXT_COLOR, w.muteLabel, color(r.muted ? colors.accentText : colors.text), 0);
        }
        setText(mixStatusLabel, v.mixStatus);
    }

    static int sliderSteps(const EffectParamRow& p) { return std::max(1, static_cast<int>(std::lround((p.max - p.min) / p.step))); }

    // One card per effect: name, switch and one slider per parameter; rebuilt only when the chain's shape changes
    // The colour of a block family
    uint32_t toneColor(BlockTone t) const {
        switch (t) {
            case BlockTone::Gate: return 0x3E7C8C;
            case BlockTone::Amp: return 0xC0392B;
            case BlockTone::Cab: return 0x8E5B3A;
            case BlockTone::Eq: return 0x2F6FB0;
            case BlockTone::Drive: return 0xE67E22;
            case BlockTone::Delay: return 0x239B56;
            case BlockTone::Pitch: return 0x8E44AD;
            case BlockTone::Reverb: return 0x1A9BB5;
            case BlockTone::Modulation: return 0xC2407A;
            case BlockTone::Dynamics: return 0xB8860B;
            case BlockTone::Other: return 0x7F8C8D;
            case BlockTone::Utility: break;
        }
        return 0x4A5260;
    }

    // Font of a block's title: smaller when one of its words would be cut in two
    const lv_font_t* titleFont(const std::string& title) {
        std::istringstream words(title);
        for (std::string word; words >> word;) {
            lv_point_t size;
            lv_text_get_size(&size, word.c_str(), font(14), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            if (size.x > px(blockWidth - 8)) return font(12);
        }
        return font(14);
    }

    void applyChain(const ViewModel& v) {
        // The block whose page is under the chain
        const auto isOpen = [&](const ChainBlock& b) { return wide && b.effect == v.openBlock; };
        std::string signature;
        for (const auto* line : {&v.chainBeforeAmp, &v.chainAfterAmp}) {
            for (const ChainBlock& b : *line) {
                signature += std::to_string(b.effect) + b.title + "|" + b.caption + "|" + std::to_string(static_cast<int>(b.tone)) + (b.add ? "a" : "") +
                             (b.enabled ? "" : "o") + (b.moving || isOpen(b) ? "m" : "") + "\n";
            }
            signature += "--\n";
        }
        if (signature == chainSignature) return;
        chainSignature = signature;
        for (auto it = named.begin(); it != named.end();) it = it->first.compare(0, 6, "block_") == 0 ? named.erase(it) : std::next(it);
        chainHooks.clear();
        const std::vector<ChainBlock>* lines[2] = {&v.chainBeforeAmp, &v.chainAfterAmp};
        if (wide) {
            // A short chain takes the room of the places it does not use
            const size_t before = lines[0]->size(), after = lines[1]->size();
            const int32_t blocks = std::max<int32_t>(1, static_cast<int32_t>(oneLine ? before + after : std::max(before, after)));
            blockWidth = std::clamp((units(contentW) - 24 - (blocks - 1) * kBlockGap) / blocks, kBlockWidth, kBlockWidthMax);
        }
        for (int line = 0; line < 2; ++line) {
            lv_obj_clean(chainLines[line]);
            for (const ChainBlock& b : *lines[line]) {
                chainHooks.push_back(std::make_unique<Hook>(Hook{this, IntentType::BlockOpen, b.effect}));
                lv_obj_t* o = box(chainLines[line], LV_FLEX_FLOW_COLUMN, 2);
                lv_obj_set_size(o, px(blockWidth), px(wide ? kWideBlockHeight : 100));
                lv_obj_set_flex_align(o, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
                lv_obj_set_style_radius(o, px(10), 0);
                lv_obj_set_style_pad_all(o, px(4), 0);
                lv_obj_set_clickable(o, true);
                if (b.add) {
                    setStyle(LV_STYLE_BORDER_WIDTH, o, px(2), 0);
                    setStyle(LV_STYLE_BORDER_COLOR, o, color(colors.textDim), 0);
                    setStyle(LV_STYLE_BORDER_OPA, o, LV_OPA_60, 0);
                } else {
                    setStyle(LV_STYLE_BG_OPA, o, b.enabled ? LV_OPA_COVER : LV_OPA_40, 0);
                    setStyle(LV_STYLE_BG_COLOR, o, color(toneColor(b.tone)), 0);
                }
                setStyle(LV_STYLE_BG_OPA, o, LV_OPA_70, LV_STATE_PRESSED);
                if (b.moving || isOpen(b)) {
                    setStyle(LV_STYLE_BORDER_WIDTH, o, px(3), 0);
                    setStyle(LV_STYLE_BORDER_COLOR, o, color(colors.text), 0);
                    setStyle(LV_STYLE_BORDER_OPA, o, LV_OPA_COVER, 0);
                }
                const uint32_t ink = b.add ? colors.textDim : 0xFFFFFF;
                lv_obj_t* cap = label(o, font(12), ink, b.caption.c_str());
                setStyle(LV_STYLE_TEXT_OPA, cap, LV_OPA_70, 0);
                lv_obj_t* title = label(o, b.add ? font(28) : titleFont(b.title), ink, b.title.c_str());
                lv_obj_set_width(title, px(blockWidth - 8));
                lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
                lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
                lv_obj_set_height(title, LV_SIZE_CONTENT);
                lv_obj_set_style_max_height(title, px(36), 0);
                lv_obj_add_event_cb(o, clickCallback, LV_EVENT_SHORT_CLICKED, chainHooks.back().get());
                lv_obj_add_event_cb(o, holdCallback, LV_EVENT_LONG_PRESSED, chainHooks.back().get());
                named["block_" + std::to_string(b.effect)] = o;
                named["block_title_" + std::to_string(b.effect)] = title;
            }
        }
    }

    void applyEffectPage(const ViewModel& v) {
        if (v.pageEffect < 0 || v.pageEffect >= static_cast<int>(v.effects.size())) return;
        const EffectRow& e = v.effects[static_cast<size_t>(v.pageEffect)];
        const int idx = v.pageEffect;
        std::string signature = std::to_string(idx) + "|" + e.name + "|" + e.moreText + "\n";
        for (const EffectParamRow& p : e.params) signature += p.name + "|" + std::to_string(p.min) + "|" + std::to_string(p.max) + "|" + std::to_string(p.step) + "\n";
        if (signature != pageSignature) {
            pageSignature = signature;
            for (auto it = named.begin(); it != named.end();) {
                it = it->first.compare(0, 12, "page_slider_") == 0 || it->first == "page_more" || it->first == "page_tap" ? named.erase(it) : std::next(it);
            }
            pageList.scrollTo = std::max<int32_t>(0, lv_obj_get_scroll_y(pageList.container));
            lv_obj_clean(pageList.container);
            pageList.rows.clear();
            if (pageList.pageKey != std::to_string(idx) + e.name) pageList.page = pageList.scrollTo = 0;  // another effect; more settings or steps stay on the page
            pageList.pageKey = std::to_string(idx) + e.name;
            pageParams.clear();
            pageFaders.clear();
            pageHooks.clear();
            for (size_t p = 0; p < e.params.size(); ++p) {
                ParamWidgets pw;
                lv_obj_t* line = box(pageList.container, LV_FLEX_FLOW_ROW, 8);
                lv_obj_set_size(line, rowWidth(pageList), px(kFaderHeight));
                RowWidgets row;
                row.box = line;
                pageList.rows.push_back(row);
                lv_obj_set_flex_align(line, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
                lv_obj_t* head = box(line, LV_FLEX_FLOW_COLUMN, 2);
                lv_obj_set_size(head, px(124), LV_SIZE_CONTENT);
                lv_obj_t* title = label(head, font(14), colors.textDim, e.params[p].name.c_str());
                lv_obj_set_width(title, lv_pct(100));
                lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
                pw.value = label(head, font(16), colors.text);
                if (e.params[p].tap) {
                    // It counts when the finger lands, not when it leaves
                    pageHooks.push_back(std::make_unique<Hook>(Hook{this, IntentType::TempoTap, idx}));
                    lv_obj_t* tap = button(line, "Tap", false, pageHooks.back().get());
                    lv_obj_remove_event_cb(tap, clickCallback);
                    lv_obj_add_event_cb(tap, clickCallback, LV_EVENT_PRESSED, pageHooks.back().get());
                    lv_obj_set_height(tap, px(kFaderHeight));
                    lv_obj_set_style_pad_hor(tap, px(28), 0);
                    named["page_tap"] = tap;
                }
                pageFaders.push_back(makeFader(line, IntentType::EffectParam, idx * 32 + static_cast<int>(p), "page_slider_" + std::to_string(p)));
                pw.fader = pageFaders.back().get();
                pw.fader->list = &pageList;
                lv_obj_set_width(pw.fader->row, px(10));
                lv_obj_set_flex_grow(pw.fader->row, 1);
                pageParams.push_back(pw);
            }
            if (!e.moreText.empty()) {
                pageHooks.push_back(std::make_unique<Hook>(Hook{this, IntentType::EffectDetails, idx}));
                lv_obj_t* b = button(pageList.container, e.moreText.c_str(), false, pageHooks.back().get());
                lv_obj_set_style_pad_ver(b, px(8), 0);
                lv_obj_set_height(b, px(kFaderHeight));
                lv_obj_remove_event_cb(b, clickCallback);
                lv_obj_add_event_cb(b, pagedRowCallback, LV_EVENT_CLICKED, pageHooks.back().get());
                RowWidgets row;
                row.box = b;
                pageList.rows.push_back(row);
                named["page_more"] = b;
            }
        }
        setText(pageTitleLabel, v.pageTitle);
        pageSwitchHook->value = idx;
        lv_obj_set_hidden(pageSwitch, !e.toggleable);
        if (e.enabled) lv_obj_add_state(pageSwitch, LV_STATE_CHECKED);
        else lv_obj_remove_state(pageSwitch, LV_STATE_CHECKED);
        lv_obj_set_hidden(pageFileLine, e.file == LibraryKind::None);
        setText(pageFileLabel, e.fileText);
        pageFileHook->value = static_cast<int>(e.file);
        const bool off = e.toggleable && !e.enabled;
        for (size_t p = 0; p < e.params.size() && p < pageParams.size(); ++p) {
            const EffectParamRow& r = e.params[p];
            setText(pageParams[p].value, r.valueText);
            setStyle(LV_STYLE_TEXT_COLOR, pageParams[p].value, color(off || r.idle ? colors.textDim : colors.text), 0);
            applyFader(*pageParams[p].fader, 0, sliderSteps(r), static_cast<int>(std::lround((r.value - r.min) / r.step)));
        }
        lv_obj_set_hidden(pageStepsBar, !e.hasSteps);
        setText(pageStepsLabel, e.stepsText);
        pageAddStepHook->value = idx;
        pageRemoveStepHook->value = idx;
        if (e.canAddStep) lv_obj_remove_state(pageAddStep, LV_STATE_DISABLED);
        else lv_obj_add_state(pageAddStep, LV_STATE_DISABLED);
        if (e.canRemoveStep) lv_obj_remove_state(pageRemoveStep, LV_STATE_DISABLED);
        else lv_obj_add_state(pageRemoveStep, LV_STATE_DISABLED);
        lv_obj_set_hidden(pageTypeButton, !v.pageCanChangeType);
        lv_obj_set_hidden(pageRemoveButton, !v.pageCanRemove);
        showPage(pageList);
    }

    void applyEffectPicker(const ViewModel& v) {
        setText(pickerTitleLabel, v.pickerTitle);
        std::string signature;
        for (size_t i = 0; i < v.pickerCategories.size(); ++i) {
            signature += v.pickerCategories[i].text + (v.pickerCategories[i].selected ? "*" : "") + (v.pickerCategories[i].active ? "a" : "") + "\n";
        }
        if (signature != pickerSignature) {
            pickerSignature = signature;
            for (auto it = named.begin(); it != named.end();) it = it->first.compare(0, 16, "picker_category_") == 0 ? named.erase(it) : std::next(it);
            lv_obj_clean(pickerCategoryLine);
            pickerHooks.clear();
            for (size_t i = 0; i < v.pickerCategories.size(); ++i) {
                pickerHooks.push_back(std::make_unique<Hook>(Hook{this, IntentType::PickerCategory, static_cast<int>(i)}));
                lv_obj_t* b = button(pickerCategoryLine, v.pickerCategories[i].text.c_str(), false, pickerHooks.back().get());
                lv_obj_set_flex_grow(b, 1);
                setStyle(LV_STYLE_BG_COLOR, b, color(toneColor(v.pickerTones[i])), 0);
                setStyle(LV_STYLE_BG_OPA, b, v.pickerCategories[i].selected ? LV_OPA_COVER : LV_OPA_50, 0);
                setStyle(LV_STYLE_TEXT_COLOR, lv_obj_get_child(b, 0), lv_color_white(), 0);
                if (v.pickerCategories[i].selected) {
                    setStyle(LV_STYLE_BORDER_WIDTH, b, px(3), 0);
                    setStyle(LV_STYLE_BORDER_COLOR, b, color(colors.text), 0);
                }
                named["picker_category_" + std::to_string(i)] = b;
            }
        }
        applyPagedList(pickerList, v.pickerModels, IntentType::PickerModel, "picker_model_", signature);
    }

    void applyEffects(const ViewModel& v) {
        applyChain(v);
        lv_obj_set_hidden(moveBar, !v.moving);
        setText(moveLabel, v.moveText);
        auto enable = [](lv_obj_t* b, bool on) {
            if (on) lv_obj_remove_state(b, LV_STATE_DISABLED);
            else lv_obj_add_state(b, LV_STATE_DISABLED);
        };
        enable(moveBackButton, v.canMoveBack);
        enable(moveForwardButton, v.canMoveForward);
        applyEffectPage(v);
        applyEffectPicker(v);
        setText(effectsTitleLabel, v.effectsTitle);
        setStyle(LV_STYLE_TEXT_COLOR, effectsTitleLabel, color(v.presetModified ? colors.warning : colors.text), 0);
        enable(revertButton, v.presetModified);
        enable(overwriteButton, v.presetModified && !v.factoryPreset);
        enable(cloneButton, true);
    }

    void applyDialogs(const ViewModel& v) {
        const bool asking = v.saveDialog == SaveDialog::ConfirmOverwrite || v.saveDialog == SaveDialog::ConfirmDelete ||
                            v.saveDialog == SaveDialog::ConfirmForget || v.saveDialog == SaveDialog::ConfirmUpdate;
        lv_obj_set_hidden(overwriteDialog, !asking);
        setText(overwriteLabel, v.saveDialogText);
        if (asking) {
            setText(overwriteDetailLabel, v.saveDialogDetail);
            setText(overwriteConfirmLabel, v.saveDialogButton);
            setStyle(LV_STYLE_BG_COLOR, lv_obj_get_parent(overwriteConfirmLabel), color(v.saveDialog == SaveDialog::ConfirmOverwrite || v.saveDialog == SaveDialog::ConfirmUpdate ? colors.accent : colors.error), 0);
        }
        const bool cloning = textDialog(v.saveDialog);
        lv_obj_set_hidden(cloneDialog, !cloning);
        if (!cloning) keyboardDialog = SaveDialog::None;
        if (cloning) {
            setText(cloneCaptionLabel, v.saveDialogCaption);
            setText(cloneSaveLabel, v.saveDialogButton);
            const bool preset = v.saveDialog == SaveDialog::PresetCode;
            const bool code = preset || v.saveDialog == SaveDialog::RoomCode;
            if (v.saveDialog != keyboardDialog) {
                // A room code takes hexadecimal digits from the pad, a preset's code the ten digits, in large type; every other field is free text
                keyboardDialog = v.saveDialog;
                lv_textarea_set_accepted_chars(cloneTextArea, preset ? "0123456789" : code ? "0123456789ABCDEFabcdef" : nullptr);
                lv_textarea_set_max_length(cloneTextArea, preset ? static_cast<uint32_t>(domain::kPresetCodeLength) : code ? static_cast<uint32_t>(domain::kRoomCodeLength) : 64);
                lv_obj_set_style_text_font(cloneTextArea, code ? font(40) : font(20), 0);
                lv_obj_set_height(keyboard, px(code ? 270 : 230));
                lv_keyboard_set_mode(keyboard, preset ? LV_KEYBOARD_MODE_USER_2 : code ? LV_KEYBOARD_MODE_USER_1 : LV_KEYBOARD_MODE_TEXT_LOWER);
                lv_obj_set_style_text_font(keyboard, code ? font(28) : font(20), LV_PART_ITEMS);
            }
            if (v.cloneName != lv_textarea_get_text(cloneTextArea)) lv_textarea_set_text(cloneTextArea, v.cloneName.c_str());
            if (v.cloneNameValid) lv_obj_remove_state(cloneSaveButton, LV_STATE_DISABLED);
            else lv_obj_add_state(cloneSaveButton, LV_STATE_DISABLED);
        }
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
            label(line, font(14), colors.textDim, kv.first.c_str());
            label(line, font(14), colors.text, kv.second.c_str());
        }
    }

    void apply(const ViewModel& v) {
        for (int i = 0; i < kScreenCount; ++i) lv_obj_set_hidden(screens[i], i != static_cast<int>(v.screen));
        if (wide) {
            // The chain stays while its pages change under it; while a stage moves it has the whole height (the move bar)
            const bool chain = v.screen == Screen::Effects || v.screen == Screen::EffectPage || v.screen == Screen::EffectPicker || v.screen == Screen::Library;
            lv_obj_t* effects = screens[static_cast<int>(Screen::Effects)];
            lv_obj_set_hidden(effects, !chain);
            setStyle(LV_STYLE_HEIGHT, effects, v.screen == Screen::Effects ? contentH : chainHeight, 0);
        }
        // Mix shares the Presets tab; the tuner opens from Home, which keeps its highlight
        const int slot = v.screen == Screen::Mix       ? static_cast<int>(Screen::Presets)
                         : v.screen == Screen::Tuner   ? static_cast<int>(Screen::Home)
                         : v.screen == Screen::Library ? static_cast<int>(Screen::Effects)
                         : v.screen == Screen::Audio || v.screen == Screen::Licenses ? static_cast<int>(Screen::Settings)
                         : v.screen == Screen::EffectPage || v.screen == Screen::EffectPicker ? static_cast<int>(Screen::Effects)
                                                       : static_cast<int>(v.screen);
        lv_obj_set_hidden(navButtons[static_cast<int>(Screen::Effects)], !v.effectsTab);
        lv_obj_set_hidden(navButtons[static_cast<int>(Screen::Player)], !v.playerTab);
        lv_obj_set_hidden(navButtons[static_cast<int>(Screen::Rooms)], !v.networked);
        for (int i = 0; i < kNavCount; ++i) {
            const bool current = i == slot;
            setStyle(LV_STYLE_BG_COLOR, navButtons[i], color(current ? colors.accent : colors.surfaceRaised), 0);
            setStyle(LV_STYLE_TEXT_COLOR, navLabels[i], color(current ? colors.accentText : colors.text), 0);
        }
        setText(navLabels[static_cast<int>(Screen::Presets)], v.secondTabText);

        lv_obj_set_hidden(roomField, !v.networked);
        lv_obj_set_hidden(networkCard, !v.networked || v.networkHealthText.empty());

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

        // The title line warns when the choice would lose unsaved edits; the Activate button is in the chosen row
        const bool warns = v.confirmVisible && v.presetModified;
        setText(presetFolderLabel, warns ? v.confirmText : v.presetFolderText);
        setStyle(LV_STYLE_TEXT_COLOR, presetFolderLabel, color(warns ? colors.warning : colors.text), 0);
        lv_obj_set_hidden(presetFolderButton, !v.canOpenFolders);
        lv_obj_set_hidden(presetCodeButton, !v.canDownloadPresets);
        applyPagedList(presetList, v.presets, IntentType::PresetRow, "preset_row_", v.screen == Screen::Presets ? "p" + v.presetFolderText : "");
        setText(libraryTitleLabel, v.libraryTitle);
        setText(libraryPathLabel, v.libraryPathText);
        setText(libraryHintLabel, v.libraryHint);
        lv_obj_set_hidden(libraryHintLabel, v.libraryHint.empty());
        lv_obj_set_hidden(libraryFolderButton, !v.canOpenFolders);
        applyPagedList(libraryList, v.libraryRows, IntentType::LibraryRow, "library_row_", v.screen == Screen::Library ? "l" + v.libraryPathText : "");

        applyList(trackList, v.tracks, IntentType::TrackRow, "track_row_", false);
        setText(trackFolderLabel, v.trackFolderText);
        applyEmptyState(playerEmpty, trackList, v.playerEmptyText);
        setText(playerEmpty.title, v.playerEmptyTitle);
        lv_obj_set_hidden(playerEmpty.actions, !v.canOpenFolders || !v.playerControls);
        lv_obj_set_hidden(playerCard, !v.playerControls);
        lv_obj_set_hidden(trackFolderBar, v.trackFolderText.empty() || !v.playerEmptyText.empty());
        lv_obj_set_hidden(trackFolderButton, !v.canOpenFolders);
        setStyle(LV_STYLE_BG_COLOR, loopButton, color(v.playerLoop ? colors.accent : colors.surfaceRaised), 0);
        setStyle(LV_STYLE_TEXT_COLOR, loopLabel, color(v.playerLoop ? colors.accentText : colors.text), 0);
        lv_obj_set_hidden(recordButton, !v.recordAvailable);
        setText(recordLabel, (v.recording ? std::string(LV_SYMBOL_STOP " ") : std::string(LV_SYMBOL_DUMMY)) + v.recordText);
        setStyle(LV_STYLE_BG_COLOR, recordButton, color(v.recording ? colors.error : colors.surfaceRaised), 0);
        setStyle(LV_STYLE_TEXT_COLOR, recordLabel, color(v.recording ? colors.accentText : colors.error), 0);
        lv_obj_set_hidden(renameButton, !v.trackEditable);
        lv_obj_set_hidden(deleteButton, !v.trackEditable);
        setText(playerTitleLabel, v.playerTitle);
        setText(playerTimeLabel, v.playerTimeText);
        if (v.playerSeekable) lv_obj_remove_state(playerBar, LV_STATE_DISABLED);
        else lv_obj_add_state(playerBar, LV_STATE_DISABLED);
        if (!lv_slider_is_dragged(playerBar)) lv_slider_set_value(playerBar, v.playerProgressPermille, LV_ANIM_OFF);
        setText(playerButtonLabel, v.playerButtonText);
        setStyle(LV_STYLE_BG_COLOR, playerButton, color(v.playerPlaying ? colors.error : colors.accent), 0);
        setStyle(LV_STYLE_TEXT_COLOR, playerButtonLabel, color(colors.accentText), 0);
        setText(playerStatusLabel, v.playerStatus);
        setStyle(LV_STYLE_TEXT_COLOR, playerStatusLabel, color(severityColor(v.playerStatusSeverity)), 0);
        setText(trackGainLabel, v.trackGainText);
        applyFader(*trackFader, static_cast<int>(v.minStreamGainDb), static_cast<int>(v.maxStreamGainDb), static_cast<int>(v.trackGainDb));

        applyTuner(v);
        applyMix(v);
        applyPeers(v);
        applyEffects(v);
        applyDialogs(v);
        applyList(roomList, v.rooms, IntentType::Room, "room_row_", false);
        setText(roomStatusLabel, v.roomStatus);
        setText(roomCodeLabel, v.roomCode);
        lv_obj_set_hidden(roomCodeLabel, v.roomCode.empty());
        // Without a room, Create and Join are in the middle of the screen
        applyEmptyState(roomsEmpty, roomList, v.roomsEmptyText);
        lv_obj_set_hidden(roomCard, !v.roomsEmptyText.empty());
        lv_obj_set_hidden(roomBar, !v.roomsEditable || !v.roomsEmptyText.empty());
        lv_obj_set_hidden(roomLeaveButton, !(v.roomsEditable && v.roomActive));
        lv_obj_set_hidden(roomManage, !v.roomManaged);
        lv_obj_set_hidden(playerSection, !v.roomsEditable);
        setText(playerNameLabel, v.playerName);
        lv_obj_set_hidden(screenSection, !v.screenTurnable);
        setText(screenTurnLabel, v.screenTurned ? "Turned upside down" : "Normal way up");
        lv_obj_set_hidden(updateSection, !v.updateVisible);
        setText(updateLabel, v.updateText);
        setStyle(LV_STYLE_TEXT_COLOR, updateLabel, color(v.updateSeverity == Severity::Neutral ? colors.text : severityColor(v.updateSeverity)), 0);

        setText(gainValueLabel, v.inputGainText);
        applyFader(*gainFader, static_cast<int>(v.minGainDb), static_cast<int>(v.maxGainDb), static_cast<int>(v.inputGainDb));
        setText(gainMinLabel, std::to_string(static_cast<int>(v.minGainDb)) + " dB");
        setText(gainMaxLabel, "+" + std::to_string(static_cast<int>(v.maxGainDb)) + " dB");

        setText(volumeBigLabel, v.volumeText);
        applyFader(*volumeFader, static_cast<int>(v.minVolumeDb), static_cast<int>(v.maxVolumeDb), static_cast<int>(v.volumeDb));
        setText(volumeMinLabel, std::to_string(static_cast<int>(v.minVolumeDb)) + " dB");
        setText(volumeMaxLabel, "+" + std::to_string(static_cast<int>(v.maxVolumeDb)) + " dB");
        if (v.muted) lv_obj_add_state(muteSwitch, LV_STATE_CHECKED);
        else lv_obj_remove_state(muteSwitch, LV_STATE_CHECKED);

        lv_obj_set_hidden(audioSection, !v.canSelectAudio);
        setText(audioSummaryLabel, v.audioSummary);
        for (lv_obj_t* b : {audioOutputsButton, audioInputsButton}) {
            const bool on = (b == audioInputsButton) == v.audioInputTab;
            setStyle(LV_STYLE_BG_COLOR, b, color(on ? colors.accent : colors.surfaceRaised), 0);
            setStyle(LV_STYLE_TEXT_COLOR, lv_obj_get_child(b, 0), color(on ? colors.accentText : colors.text), 0);
        }
        setText(audioStatusLabel, v.audioStatus);
        applyList(audioList, v.audioRows, IntentType::AudioRow, "audio_row_", false);
        lv_obj_set_hidden(audioChannelBar, !v.audioChannelVisible);
        setText(audioChannelLabel, v.audioChannelText);

        setText(licenseTitleLabel, v.licenseTitle);
        const bool reading = !v.licenseText.empty();
        lv_obj_set_hidden(licenseList.container, reading);
        lv_obj_set_hidden(licenseTextBox, !reading);
        lv_obj_set_hidden(licensePageBar, !reading);
        applyList(licenseList, v.licenseRows, IntentType::LicenseRow, "license_row_", false);
        if (reading && licenseShown != v.licenseText) {
            licenseShown = v.licenseText;
            lv_label_set_text_static(licenseTextLabel, licenseShown.c_str());
            lv_obj_scroll_to_y(licenseTextBox, 0, LV_ANIM_OFF);
        }
        setText(licensePageLabel, v.licensePageText);
        for (const auto& [b, on] : {std::pair{licensePrevButton, v.licensePrev}, std::pair{licenseNextButton, v.licenseNext}}) {
            if (on) lv_obj_remove_state(b, LV_STATE_DISABLED);
            else lv_obj_add_state(b, LV_STATE_DISABLED);
        }

        applyList(modeList, v.modes, IntentType::Mode, "mode_", true);
        applyInfo(v);

        // A dialog covers the screen: its feedback comes after it closes
        if (v.message.empty() || v.saveDialog != SaveDialog::None) {
            lv_obj_set_hidden(toast, true);
        } else {
            setStyle(LV_STYLE_BG_COLOR, toast, color(severityColor(v.messageSeverity == Severity::Neutral ? Severity::Ok : v.messageSeverity)), 0);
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
            case IntentType::Room: presenter.joinRoom(i.value); break;
            case IntentType::RoomCreate: presenter.createRoom(); break;
            case IntentType::RoomJoinAsk: presenter.requestJoinRoom(); break;
            case IntentType::RoomLeave: presenter.leaveRoom(); break;
            case IntentType::RoomRenameAsk: presenter.requestRoomRename(); break;
            case IntentType::RoomForgetAsk: presenter.requestRoomForget(); break;
            case IntentType::PlayerNameAsk: presenter.requestPlayerName(); break;
            case IntentType::ScreenTurn: presenter.toggleScreenTurned(); break;
            case IntentType::UpdateTouch: presenter.touchUpdate(); break;
            case IntentType::Volume: presenter.setVolumeDb(static_cast<float>(i.value)); break;
            case IntentType::Gain: presenter.setInputGainDb(static_cast<float>(i.value)); break;
            case IntentType::Mute: presenter.setMuted(i.value != 0); break;
            case IntentType::StreamGain: presenter.setStreamGainDb(i.value, static_cast<float>(i.arg)); break;
            case IntentType::StreamMute: presenter.toggleStreamMute(i.value); break;
            case IntentType::EffectToggle: presenter.setEffectEnabled(i.value, i.arg != 0); break;
            case IntentType::EffectParam: {
                const int effect = i.value / 32;
                const int param = i.value % 32;
                const auto& effects = presenter.view().effects;
                if (effect < static_cast<int>(effects.size()) && param < static_cast<int>(effects[static_cast<size_t>(effect)].params.size())) {
                    const EffectParamRow& p = effects[static_cast<size_t>(effect)].params[static_cast<size_t>(param)];
                    presenter.setEffectParam(effect, param, p.min + static_cast<float>(i.arg) * p.step);
                }
                break;
            }
            case IntentType::EffectType: presenter.setEffectType(i.value / 32, i.value % 32 - 1); break;
            case IntentType::EffectDetails: presenter.toggleEffectDetails(i.value); break;
            case IntentType::PresetRevert: presenter.revertPreset(); break;
            case IntentType::SaveOverwriteAsk: presenter.requestOverwrite(); break;
            case IntentType::SaveCloneAsk: presenter.requestClone(); break;
            case IntentType::SaveConfirm: presenter.confirmSave(); break;
            case IntentType::SaveCancel: presenter.cancelSaveDialog(); break;
            case IntentType::CloneText: presenter.setCloneName(i.text); break;
            case IntentType::TrackRow: presenter.playTrackRow(i.value); break;
            case IntentType::TrackToggle: presenter.togglePlayback(); break;
            case IntentType::TrackGain: presenter.setTrackGainDb(static_cast<float>(i.value)); break;
            case IntentType::TrackSeek: presenter.seekTrackPermille(i.value); break;
            case IntentType::TrackLoop: presenter.toggleLoop(); break;
            case IntentType::TrackRecord: presenter.toggleRecording(); break;
            case IntentType::TrackRename: presenter.requestTrackRename(); break;
            case IntentType::TrackDelete: presenter.requestTrackDelete(); break;
            case IntentType::TrackFolderOpen: presenter.openTrackFolder(); break;
            case IntentType::PresetFolderOpen: presenter.openPresetFolder(); break;
            case IntentType::PresetCodeAsk: presenter.requestPresetDownload(); break;
            case IntentType::LibraryOpen: presenter.openLibrary(static_cast<LibraryKind>(i.value)); break;
            case IntentType::LibraryRow: presenter.selectLibraryRow(i.value); break;
            case IntentType::LibraryClose: presenter.closeLibrary(); break;
            case IntentType::LibraryFolderOpen: presenter.openLibraryFolder(); break;
            case IntentType::AudioOpen: presenter.openAudioSettings(); break;
            case IntentType::AudioTab: presenter.showAudioInputs(i.value != 0); break;
            case IntentType::AudioRow: presenter.selectAudioRow(i.value); break;
            case IntentType::AudioChannel: presenter.stepInputChannel(i.value); break;
            case IntentType::AudioClose: presenter.closeAudioSettings(); break;
            case IntentType::LicensesOpen: presenter.openLicenses(); break;
            case IntentType::LicenseRow: presenter.selectLicenseRow(i.value); break;
            case IntentType::LicensePage: presenter.stepLicensePage(i.value); break;
            case IntentType::LicensesBack: presenter.closeLicenses(); break;
            case IntentType::BlockOpen: presenter.openEffectBlock(i.value); break;
            case IntentType::BlockHold: presenter.holdEffectBlock(i.value); break;
            case IntentType::MoveStep: presenter.moveHeldEffect(i.value); break;
            case IntentType::MoveDone: presenter.endMove(); break;
            case IntentType::PageBack: presenter.closeEffectPage(); break;
            case IntentType::PageType: presenter.openTypePicker(); break;
            case IntentType::PageRemove: presenter.removePageEffect(); break;
            case IntentType::PickerCategory: presenter.pickCategory(i.value); break;
            case IntentType::PickerModel: presenter.pickModel(i.value); break;
            case IntentType::PickerBack: presenter.closePicker(); break;
            case IntentType::StepAdd: presenter.addStep(i.value); break;
            case IntentType::TempoTap: presenter.tapTempo(i.value); break;
            case IntentType::StepRemove: presenter.removeStep(i.value); break;
            case IntentType::Mode: {
                constexpr domain::DeviceMode modes[] = {domain::DeviceMode::Guitar, domain::DeviceMode::Audio, domain::DeviceMode::Monitor};
                if (i.value >= 0 && i.value < 3) presenter.changeMode(modes[i.value]);
                break;
            }
        }
    }

    bool update(uint32_t elapsedMs) {
        nowMs += elapsedMs;
        if (config.realTimeClock) {
            static const auto start = std::chrono::steady_clock::now();
            tickMs = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
        } else {
            tickMs += elapsedMs;
        }
        lv_display_set_default(display);  // what this view builds goes onto its own display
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

int UiView::Impl::instances = 0;
uint32_t UiView::Impl::tickMs = 0;
std::map<int, ScaledFont> UiView::Impl::scaledFonts;

UiView::UiView(UiPresenter& presenter, UiConfig config) : impl_(open(presenter, config)) {}

// A view with its own display, pointer and widgets
std::unique_ptr<UiView::Impl> UiView::open(UiPresenter& presenter, const UiConfig& config) {
    auto impl = std::make_unique<Impl>(presenter, config);
    Impl& s = *impl;
    const bool bands = config.flushBand && config.bandBuffer && config.bandPixels >= config.width;
    if (!bands) s.frame.assign(static_cast<size_t>(config.width) * config.height, 0);

    if (Impl::instances++ == 0) {
        Impl::tickMs = 0;  // a lone view starts its clock at zero, as before views could share LVGL
        lv_init();
        lv_tick_set_cb(Impl::tickCallback);
    }
    s.display = lv_display_create(static_cast<int32_t>(config.width), static_cast<int32_t>(config.height));
    lv_display_set_user_data(s.display, &s);
    lv_display_set_default(s.display);
    // The theme sizes a few parts (switch knobs, the text cursor) from the display's density; it changes nothing at the same one
    lv_display_set_dpi(s.display, s.px(LV_DPI_DEF));
    lv_theme_default_init(s.display, lv_palette_main(LV_PALETTE_BLUE), lv_palette_main(LV_PALETTE_RED), LV_THEME_DEFAULT_DARK, LV_FONT_DEFAULT);
    if (bands) {
        lv_display_set_color_format(s.display, LV_COLOR_FORMAT_RGB565);
        lv_display_set_buffers(s.display, config.bandBuffer, nullptr, config.bandPixels * sizeof(uint16_t), LV_DISPLAY_RENDER_MODE_PARTIAL);
    } else {
        lv_display_set_color_format(s.display, LV_COLOR_FORMAT_XRGB8888);
        lv_display_set_buffers(s.display, s.frame.data(), nullptr, static_cast<uint32_t>(s.frame.size() * sizeof(uint32_t)),
                               LV_DISPLAY_RENDER_MODE_DIRECT);
    }
    lv_display_set_flush_cb(s.display, Impl::flushCallback);
    lv_timer_set_period(lv_display_get_refr_timer(s.display), 16);

    s.pointerDevice = lv_indev_create();
    lv_indev_set_user_data(s.pointerDevice, &s);
    lv_indev_set_display(s.pointerDevice, s.display);
    lv_indev_set_type(s.pointerDevice, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s.pointerDevice, Impl::readCallback);
    lv_indev_set_scroll_limit(s.pointerDevice, static_cast<uint8_t>(std::min<int32_t>(255, s.px(Impl::kScrollLimit))));
    lv_timer_set_period(lv_indev_get_read_timer(s.pointerDevice), 10);

    s.build();
    return impl;
}

void UiView::close(Impl& s) {
    lv_indev_delete(s.pointerDevice);
    lv_display_delete(s.display);  // with its screens and widgets
    s.releaseFonts();
    if (--Impl::instances == 0) lv_deinit();
}

UiView::~UiView() { close(*impl_); }

void UiView::resize(uint32_t width, uint32_t height, float density) {
    if (width == impl_->config.width && height == impl_->config.height && density == impl_->config.density) return;
    UiConfig config = impl_->config;
    config.width = width;
    config.height = height;
    config.density = density;
    // What the screens show lives in the presenter: new widgets are simpler than moving every one, and never half moved
    std::unique_ptr<Impl> next = open(impl_->presenter, config);
    next->nowMs = impl_->nowMs;
    next->frames = impl_->frames;
    next->pointerX = impl_->pointerX;
    next->pointerY = impl_->pointerY;
    close(*impl_);
    impl_ = std::move(next);
    impl_->update(0);
    lv_refr_now(impl_->display);  // the pixels are there when the caller draws
}

uint64_t UiView::frames() const { return impl_->frames; }

void UiView::setPointer(int x, int y, bool pressed) {
    if (pressed && !impl_->pointerDown) {
        impl_->pressLatched = true;
        impl_->pressX = x;
        impl_->pressY = y;
    }
    impl_->pointerX = x;
    impl_->pointerY = y;
    impl_->pointerDown = pressed;
}

void UiView::scroll(int x, int y, float dy) {
    Impl& s = *impl_;
    if (s.pointerDown) return;  // a drag in progress decides
    s.scrollRest += dy;
    const int32_t by = static_cast<int32_t>(s.scrollRest);  // a trackpad sends fractions of a pixel
    s.scrollRest -= static_cast<float>(by);
    if (by == 0) return;
    for (lv_obj_t* o = Impl::widgetAt(lv_display_get_screen_active(s.display), {x, y}); o != nullptr; o = lv_obj_get_parent(o)) {
        if (!lv_obj_is_scrollable(o) || (by > 0 ? lv_obj_get_scroll_top(o) : lv_obj_get_scroll_bottom(o)) <= 0) continue;
        lv_obj_scroll_by_bounded(o, 0, by, LV_ANIM_OFF);
        return;
    }
}

void UiView::poolUsage(size_t& totalBytes, size_t& peakUsedBytes) {
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    totalBytes = m.total_size;
    peakUsedBytes = m.max_used;
}

bool UiView::keyboardKeyBounds(const std::string& key, int& x, int& y, int& w, int& h) const {
    lv_obj_t* kb = impl_->keyboard;
    if (!kb || lv_obj_is_hidden(impl_->cloneDialog)) return false;
    lv_obj_update_layout(kb);
    // The symbol keys have no text a test could write down
    std::string wanted = key;
    if (key == "<backspace>") wanted = LV_SYMBOL_BACKSPACE;
    else if (key == "<ok>") wanted = LV_SYMBOL_OK;
    else if (key == "<close>") wanted = LV_SYMBOL_KEYBOARD;
    const auto* matrix = reinterpret_cast<const lv_buttonmatrix_t*>(kb);
    lv_area_t origin;
    lv_obj_get_coords(kb, &origin);
    for (uint32_t i = 0; i < matrix->btn_cnt; ++i) {
        const char* text = lv_buttonmatrix_get_button_text(kb, i);
        if (text == nullptr || wanted != text) continue;
        const lv_area_t& a = matrix->button_areas[i];
        x = origin.x1 + a.x1;
        y = origin.y1 + a.y1;
        w = a.x2 - a.x1 + 1;
        h = a.y2 - a.y1 + 1;
        return true;
    }
    return false;
}

bool UiView::update(uint32_t elapsedMs) { return impl_->update(elapsedMs); }

void UiView::invalidateAll() {
    lv_obj_invalidate(lv_display_get_screen_active(impl_->display));
    lv_obj_invalidate(lv_display_get_layer_top(impl_->display));
}

uint32_t UiView::width() const { return impl_->config.width; }
uint32_t UiView::height() const { return impl_->config.height; }
const uint32_t* UiView::pixels() const { return impl_->frame.empty() ? nullptr : impl_->frame.data(); }

bool UiView::widgetShown(const std::string& name) const {
    const auto it = impl_->named.find(name);
    if (it == impl_->named.end()) return false;
    for (lv_obj_t* o = it->second; o != nullptr; o = lv_obj_get_parent(o)) {
        if (lv_obj_is_hidden(o)) return false;
    }
    return true;
}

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

}  // namespace jamzero::ui
