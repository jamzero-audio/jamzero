#pragma once

#include <deque>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "jamzero/ui/backend.hpp"
#include "jamzero/ui/view_model.hpp"

namespace jamzero::ui {

// A license text as the screen shows it: printable ASCII (a few UTF-8 signs spelled out, others as '?'), cut at line ends into
// pages of at most `pageChars` characters (a longer line is cut where it must)
std::vector<std::string> licensePages(const char* text, size_t pageChars);

// Turns device snapshots into a ViewModel and touch intents into ControlCommands. No LVGL, no audio, no network:
//   snapshot -> UiPresenter -> ViewModel -> view          touch -> intent -> UiPresenter -> ControlCommand -> backend
class UiPresenter {
public:
    explicit UiPresenter(IUiBackend& backend, uint32_t messageDurationMs = 3000);

    // Pulls the latest state and health: rebuilds the view model when the state snapshot changed, and otherwise at most every
    // kIdleRebuildMs (health, device info), not at every frame; the version moves only if the view model changed
    void refresh(uint64_t nowMs);
    static constexpr uint64_t kIdleRebuildMs = 500;
    // The health texts (late blocks, dropped blocks, loss, peers) change once per kHealthTickMs: their counts are taken over a
    // sliding 10 s all the time, but a text that changed every 500 ms made the P4 redraw, which slowed the audio core, which made
    // more blocks late (the count kept itself alive on a heavy chain)
    static constexpr uint64_t kHealthTickMs = 10000;

    const ViewModel& view() const { return view_; }
    // Increments whenever the view model content changes
    uint64_t version() const { return version_; }

    // The view shows the chain and the page of a block together (a large window): the Effects screen then always has a page
    // open, the last one or the amp's
    void setSideBySide(bool on);

    // --- Intents ---
    void showScreen(Screen screen);
    // A preset row is chosen (nothing is applied until confirmPreset()), a folder row opens that folder, Back goes up;
    // the active preset drops the choice
    void selectPresetRow(int row);
    // Shows the folder on screen in the computer's file browser (preset files dropped there appear in the list)
    void openPresetFolder();
    void confirmPreset();
    // Asks for the code that jamzero.audio shows for a preset, then downloads it
    void requestPresetDownload();
    // Joins the room of a row immediately
    void joinRoom(int row);
    // Rooms screen: makes a room with a new code and joins it; asks for a code to join; leaves the active room
    void createRoom();
    void requestJoinRoom();
    void leaveRoom();
    // The active room, when it is one of the device: the name dialog, or the question before forgetting it
    void requestRoomRename();
    void requestRoomForget();
    // Settings: the dialog for the name the other musicians see
    void requestPlayerName();
    // Settings: shows the device's screen the other way up, or back
    void toggleScreenTurned();
    // Settings: looks for a firmware update, asks before installing the one found, or restarts on the one installed
    void touchUpdate();
    // Whole dB steps; the same value as the device already has sends nothing
    void setVolumeDb(float db);
    void setInputGainDb(float db);
    void setMuted(bool muted);
    void changeMode(domain::DeviceMode mode);
    // Mix screen: `row` is the index in ViewModel::streams
    void setStreamGainDb(int row, float db);
    void setStreamMuted(int row, bool muted);
    void toggleStreamMute(int row);
    // Player screen: a file row plays it from its start, a folder row opens that folder, Back goes up
    void playTrackRow(int row);
    void stopTrack();
    // Shows the audio files in the computer's file browser
    void openTrackFolder();
    void togglePlayback();
    // Seek bar: jumps to a thousandth of the loaded track (a finished track restarts there)
    void seekTrackPermille(int permille);
    void setTrackGainDb(float db);
    // Loop on or off for the loaded track
    void toggleLoop();
    // Starts recording what is heard to a new file of the recordings folder, or stops
    void toggleRecording();
    // The loaded track, when it is a recording: the name dialog, or the delete question
    void requestTrackRename();
    void requestTrackDelete();
    // Tuner screen: opening it starts the tuner (the output and the stream to the room go silent), any other screen stops it
    void openTuner();
    // Effects screen: `effect` and `param` index ViewModel::effects; values are snapped to the parameter step
    void setEffectEnabled(int effect, bool enabled);
    void toggleEffect(int effect);
    void setEffectParam(int effect, int param, float value);
    // One beat tapped for the tempo of an effect: from the second one on, the tempo of the beats tapped so far. A delay whose note is off
    // takes a quarter note, so that it follows
    void tapTempo(int effect);
    // Shows or hides the parameters beyond the main ones of an effect that has such a split
    void toggleEffectDetails(int effect);
    // Puts the stage type `typeIndex` (ViewModel::effectTypes) on a slot row; -1 removes the stage
    void setEffectType(int effect, int typeIndex);
    // Effects screen: a block opens its page (an empty place opens the type picker); a long touch on a stage shows the move bar
    void openEffectBlock(int effect);
    void holdEffectBlock(int effect);
    // Move bar: the held stage one place towards the input (-1) or the output (+1), across the amp at the edge
    void moveHeldEffect(int delta);
    void endMove();
    // A step more or less at the end of a sequencer's list
    void addStep(int effect);
    void removeStep(int effect);
    // Effect page
    void closeEffectPage();
    void removePageEffect();
    void openTypePicker();
    // Type picker: a category shows its models, a model is put on the place and its page opens
    void pickCategory(int index);
    void pickModel(int index);
    void closePicker();
    // Effects screen: opens the Library screen on the amp models or the cabinet impulse responses
    void openLibrary(LibraryKind kind);
    // Library screen: a file (or None) is put in the preset at once and the Effects screen comes back; a folder opens, Back goes up
    void selectLibraryRow(int row);
    void closeLibrary();
    // Shows the library folder on screen in the computer's file browser
    void openLibraryFolder();
    // Settings: opens the audio device screen of a standalone node (lists the computer's devices)
    void openAudioSettings();
    // Audio screen: the outputs or the inputs; a row moves the audio to that device at once
    void showAudioInputs(bool inputs);
    void selectAudioRow(int row);
    // Input channel one up or down (within the open input device)
    void stepInputChannel(int delta);
    void closeAudioSettings();
    // Settings: opens the list of the third-party software in this build
    void openLicenses();
    // Licenses screen: a row shows that license's text from its first page; a page step moves within it; Back returns to
    // the list, then to Settings
    void selectLicenseRow(int row);
    void stepLicensePage(int delta);
    void closeLicenses();
    // Drops the edits by loading the saved preset again
    void revertPreset();
    // Save bar: opens the overwrite confirmation (needs edits) or the name dialog for a copy; both need a writable card
    void requestOverwrite();
    void requestClone();
    // Keyboard text of the open text dialog (a copy's name, a recording's name, the player name, a room's code or name)
    void setCloneName(const std::string& text);
    // Writes with what the open dialog asks for (overwrite, or a copy under the typed name)
    void confirmSave();
    void cancelSaveDialog();

private:
    // What a line of the Presets or Library list leads to
    struct RowTarget {
        enum class Kind : uint8_t { Back, Folder, Item, None } kind = Kind::None;
        int index = -1;      // preset index, or file index in the library list
        std::string folder;  // Folder: the folder to open
    };

    void rebuild();
    // On a computer, asks the node to list its files again, at most every two seconds while a screen that lists them is shown
    void rescanWhenDue();
    // Follows a preset download, asked here or by a link of the site, and adds the preset once it is there
    void followPresetDownload();
    void closeTuner();
    // Submits the command; the success text is built only if the device accepted it
    // `failureText` replaces the generic message of a Failed command when given
    // `quiet`: no message when it worked (a level: its value is on screen, and the message covered the controls)
    void send(const domain::Command& command, const std::function<std::string()>& successText,
              const std::function<std::string()>& failureText = nullptr, bool quiet = false);
    void notify(const std::string& text, Severity severity);

    IUiBackend& backend_;
    uint32_t messageDurationMs_;
    ViewModel view_;
    std::string signature_;
    uint64_t version_ = 0;
    uint64_t nowMs_ = 0;
    std::shared_ptr<const domain::DeviceState> builtFrom_;  // the snapshot of the last rebuild
    uint64_t nextIdleRebuildMs_ = 0;
    uint64_t messageUntilMs_ = 0;
    // How much a counter of the node (since it started) grew in the last 10 s: the home screen shows late audio blocks and
    // dropped network blocks over that window, so one at start-up or at a preset change does not stay on screen for good
    struct RecentCount {
        std::deque<std::pair<uint64_t, uint64_t>> samples;  // (time, counter), one per 500 ms at most
        uint64_t update(uint64_t nowMs, uint64_t total, bool available);
    };
    RecentCount misses_, drops_;
    struct ShownHealth {
        bool set = false, available = false;
        uint64_t late = 0, dropped = 0;
        double loss = 0.0;
        uint32_t peers = 0;
    };
    ShownHealth shown_;  // what the health texts show until the next tick
    uint64_t nextHealthTickMs_ = 0;

    Screen screen_ = Screen::Home;
    int pendingPreset_ = -1;
    std::string pendingPresetId_;     // the chosen preset survives a list that changed under it
    std::string presetFolder_;        // folder the Presets screen shows
    std::vector<RowTarget> presetTargets_;
    LibraryKind libraryKind_ = LibraryKind::None;
    std::string libraryFolder_;
    std::vector<RowTarget> libraryTargets_;
    std::string trackFolder_;  // folder the Player screen shows
    std::vector<RowTarget> trackTargets_;
    std::string dialogTrack_;  // id of the file the rename or delete dialog is about
    std::string dialogRoom_;   // id of the room the rename or forget dialog is about
    uint64_t nextRescanMs_ = 0;
    std::string announcedUpdate_;  // the app's version found and already announced
    int pageEffect_ = -1;      // row the effect page shows
    bool sideBySide_ = false;
    int lastPage_ = -1;        // side by side: the row whose page comes back when nothing else is open
    int pickerEffect_ = -1;    // row the picker fills (an "add" row or the page's stage)
    int pickerCategory_ = -1;  // index in the categories of the effect types
    int moveEffect_ = -1;      // row of the held stage
    // The categories of the effect types, in table order
    std::vector<std::string> categories(const domain::DeviceState& state) const;
    AudioSetup audio_;          // devices listed when the audio screen opened, and the choice in use
    bool audioInputs_ = false;
    // Moves the audio to `selection` and reports how it went
    void applyAudio(const AudioSelection& selection, const std::string& what);
    int licenseIndex_ = -1;                  // the notice whose text shows (-1: the list)
    size_t licensePage_ = 0;
    std::vector<std::string> licensePages_;  // its text, made printable and cut into pages
    SaveDialog saveDialog_ = SaveDialog::None;
    int dialogPreset_ = -1;  // preset the dialog was opened for
    std::set<std::string> openEffects_;  // ids of the effects that show all their parameters
    std::string cloneName_;
    std::vector<uint64_t> taps_;  // times of the beats tapped last (ms)
    std::string message_;
    Severity messageSeverity_ = Severity::Neutral;
    bool dirty_ = true;
};

}  // namespace jamzero::ui
