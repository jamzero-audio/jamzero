#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace jamzero::ui {

// Mix replaces Presets in the navigation bar when the mode has no guitar chain (Audio, Monitor)
// Effects (the editable chain) only exists when the device reports effects, Player when the card has tracks
// Tuner has no tab: it opens from a button on Home (guitar modes) and any tab leaves it
// Library has no tab either: it opens from the model or cabinet of the Effects screen and lists the files to choose from
// Audio (the devices of a standalone node on a computer) opens from Settings
// EffectPage (one block of the chain) and EffectPicker (category then model of a new or replaced effect) open from Effects
enum class Screen : uint8_t { Home, Presets, Effects, Player, Rooms, Volume, Settings, Mix, Tuner, Library, Audio, EffectPage, EffectPicker, Licenses };

inline constexpr int kScreenCount = 14;
inline constexpr int kNavCount = 7;  // buttons of the navigation bar; Mix shares the Presets button

const char* screenName(Screen screen) noexcept;

enum class Severity : uint8_t { Neutral, Ok, Warning, Error };

// What a list line leads to, drawn as a symbol in front of its text
enum class RowIcon : uint8_t { None, Folder, Back, File };

// One selectable line of a list screen
struct Row {
    std::string text;
    std::string detail;
    bool active = false;    // what the device is using now
    bool selected = false;  // chosen on screen, not applied yet
    bool enabled = true;
    RowIcon icon = RowIcon::None;
};

// Which file of the library an effect card or the Library screen deals with
enum class LibraryKind : uint8_t { None, Model, Cabinet };

// One remote stream of the Mix screen
struct StreamRow {
    std::string name;
    std::string gainText;
    float gainDb = 0.0f;
    bool muted = false;
    bool remote = false;  // heard from a peer in the room (the Rooms screen lists only these)
};

// One adjustable value of an effect
struct EffectParamRow {
    std::string name;
    std::string valueText;
    float value = 0.0f;
    float min = 0.0f;
    float max = 1.0f;
    float step = 1.0f;
    bool tap = false;   // the tempo: it can also be tapped
    bool idle = false;  // another parameter decides for it now (a delay's time while a note is chosen)
};

// One effect of the chain: a switch (when it has one) and its parameters
struct EffectRow {
    std::string name;
    bool toggleable = false;
    bool enabled = true;
    bool slot = false;      // a free stage (or an empty "add" row): its type can be chosen
    std::string type;       // id of the stage type, empty for an "add" row
    std::string zone;       // slot rows: "Before the amp" or "After the amp"
    std::vector<EffectParamRow> params;  // the ones on screen: only the main ones until the card is opened
    std::string moreText;   // button that opens or closes the rest of the parameters, empty when the effect has no such split
    LibraryKind file = LibraryKind::None;  // the amp and the cabinet show the file they use and a button to choose another
    std::string fileText;   // that file's name, or "None"
    // A list of steps (the sequencer): only the used steps are in `params`, and steps are added or removed at the end
    bool hasSteps = false;
    std::string stepsText;  // "16 steps"
    bool canAddStep = false;
    bool canRemoveStep = false;
};

// A type a free stage can hold
struct EffectTypeRow {
    std::string id;
    std::string name;
};

// The colour family of a block of the chain
enum class BlockTone : uint8_t { Utility, Gate, Amp, Cab, Eq, Drive, Delay, Pitch, Reverb, Modulation, Dynamics, Other };

// One block of the chain on the Effects screen
struct ChainBlock {
    int effect = -1;       // row of ViewModel::effects it opens
    std::string title;     // "Dual", "Gate", the amp model's name; "+" for an empty place
    std::string caption;   // "DELAY", "AMP"
    BlockTone tone = BlockTone::Utility;
    bool add = false;      // an empty place: touching it adds an effect
    bool enabled = true;   // a block that is switched off is dimmed
    bool moving = false;   // the block the move bar moves
};

// The dialogs over a screen: overwrite a preset, name a copy, rename or delete a recording; the player name; the code of a room
// to join, the local name of a room, forgetting a room; the code of a preset to download
enum class SaveDialog : uint8_t { None, ConfirmOverwrite, CloneName, RenameTrack, ConfirmDelete, PlayerName, RoomCode, RoomName, ConfirmForget, ConfirmUpdate, PresetCode };

// A dialog with a text field and the keyboard (the others ask a question)
inline bool textDialog(SaveDialog d) {
    return d == SaveDialog::CloneName || d == SaveDialog::RenameTrack || d == SaveDialog::PlayerName || d == SaveDialog::RoomCode ||
           d == SaveDialog::RoomName || d == SaveDialog::PresetCode;
}

// Everything a screen displays, as plain strings and numbers; LVGL and the tests only read this
struct ViewModel {
    Screen screen = Screen::Home;

    // Navigation: the second tab is Presets with a guitar chain (Guitar, Jam) and Mix without one (Audio, Monitor)
    bool guitarChain = true;
    std::string secondTabText = "Presets";

    // The node has rooms (or can make them): the header shows the connection, Home the room and the network, and the Rooms tab exists
    bool networked = true;

    // Header, visible on every screen (the connection is empty without rooms)
    std::string modeText;
    std::string connectionText;
    Severity connectionSeverity = Severity::Neutral;

    // Home
    std::string presetNumber;
    std::string presetName;
    std::string roomName;
    std::string volumeText;
    int volumePercent = 0;
    std::string inputGainText;
    std::string audioHealthText;
    Severity audioHealthSeverity = Severity::Neutral;
    std::string networkHealthText;
    Severity networkHealthSeverity = Severity::Neutral;

    // Presets: the content of one folder (a Back line, its subfolders, then its presets)
    std::vector<Row> presets;
    std::string presetFolderText;  // "Presets", "Presets / Blues"
    bool canOpenFolders = false;   // the folder buttons exist (a computer: files can be dropped into the package folders)
    bool canDownloadPresets = false;  // the button that asks for the code of a preset of jamzero.audio exists
    bool confirmVisible = false;
    std::string confirmText;

    // Effects (the tab exists only when the device reports editable effects)
    bool effectsTab = false;
    std::vector<EffectRow> effects;
    std::vector<EffectTypeRow> effectTypes;  // the choices of a free stage
    std::string effectsTitle;     // the preset being edited, with a mark when modified
    bool presetModified = false;  // Revert and Overwrite are available
    bool canSave = false;         // the card accepts writes
    bool factoryPreset = false;   // the preset comes with JamZero: Clone, no Overwrite
    // The chain: before the amp (input, gate, stages), then the amp and after (amp, cab, EQ, stages, output)
    std::vector<ChainBlock> chainBeforeAmp;
    std::vector<ChainBlock> chainAfterAmp;
    bool moving = false;          // a long touch on a stage shows the move bar
    std::string moveText;         // "Move Dual delay"
    bool canMoveBack = false;     // towards the input
    bool canMoveForward = false;  // towards the output
    // The page of one block
    int pageEffect = -1;          // row of `effects`
    int openBlock = -1;           // row whose page or type picker is on screen
    std::string pageTitle;        // "Delay · Dual", "Amp"
    BlockTone pageTone = BlockTone::Utility;
    bool pageCanChangeType = false;
    bool pageCanRemove = false;
    // The type picker: categories, then the models of the chosen one
    std::string pickerTitle;      // "Add an effect before the amp", "Replace Dual delay"
    std::vector<Row> pickerCategories;
    std::vector<BlockTone> pickerTones;  // parallel to pickerCategories
    std::vector<Row> pickerModels;       // of the chosen category; empty until one is chosen
    SaveDialog saveDialog = SaveDialog::None;
    std::string saveDialogText;
    std::string saveDialogCaption;  // over the name field: "NAME OF THE COPY", "NEW NAME"
    std::string saveDialogDetail;   // under a question: what confirming does
    std::string saveDialogButton;   // "Save copy", "Rename", "Overwrite", "Delete"
    std::string cloneName;        // text of the name field
    bool cloneNameValid = false;

    // Library: the models or impulse responses of one folder (a Back line, its subfolders, "None" at the root, then its files)
    LibraryKind libraryKind = LibraryKind::None;
    std::string libraryTitle;     // "Amp model", "Cabinet"
    std::string libraryPathText;  // "models / Blues"
    std::vector<Row> libraryRows;
    std::string libraryHint;      // what to do when the folder is empty

    // Player (the tab exists when the card has audio files or can be recorded to, or is missing); the list shows one folder
    bool playerTab = false;
    std::vector<Row> tracks;      // Back, subfolders, then the files of the folder; detail shows the state of the loaded track
    std::string trackFolderText;  // "Files / recordings"; at the root "Files" beside the folder button, else empty
    bool playerLoop = false;      // the loaded track starts again at its end
    bool recordAvailable = false; // the card can be recorded to
    bool recording = false;
    std::string recordText;       // "Record", or the elapsed time while recording
    bool trackEditable = false;   // the loaded track is a recording: Rename and Delete apply to it
    std::string playerTitle;      // loaded track, or a hint
    std::string playerTimeText;   // "0:42 / 2:10"; "~" marks a duration estimated from the bitrate
    int playerProgressPermille = 0;  // thousandths of the track played (the seek bar)
    bool playerSeekable = false;     // a track with a known duration is loaded: the bar can jump
    bool playerPlaying = false;
    std::string playerButtonText; // "Play" or "Stop"
    std::string playerStatus;     // state, or why the last track could not be opened
    Severity playerStatusSeverity = Severity::Neutral;
    float trackGainDb = 0.0f;
    std::string trackGainText;
    std::string playerEmptyTitle;
    bool playerControls = true;   // false without a card: nothing to play or record
    std::string playerEmptyText;  // no audio file at all: where they go, in the middle of the screen; else empty

    // Rooms: the rooms the node knows (tap = join), what can be done, and the code of the active room to give to the others
    std::vector<Row> rooms;
    std::string roomStatus;
    std::string roomsEmptyText;  // no room yet: what a room is for, above Create and Join in the middle of the screen; else empty
    std::string roomCode;        // "7E1F-2A9C" of the active room; empty for a package room or none
    bool roomsEditable = false;  // Create and Join exist
    bool roomActive = false;     // Leave exists
    bool roomManaged = false;    // the active room is one of the device: Rename and Forget exist
    std::string playerName;      // Settings
    bool screenTurnable = false; // Settings: the device's screen can be turned by 180 degrees
    bool screenTurned = false;
    bool updateVisible = false;  // Settings: the device can update its firmware
    std::string updateText;      // "Check for updates", "Install version 0.2.0", "Installing 45%"
    Severity updateSeverity = Severity::Neutral;

    // Volume screen: input gain and output volume
    float inputGainDb = 0.0f;
    float minGainDb = -24.0f;
    float maxGainDb = 24.0f;
    float volumeDb = 0.0f;
    float minVolumeDb = -60.0f;
    float maxVolumeDb = 6.0f;
    bool muted = false;

    // Mix
    std::vector<StreamRow> streams;
    std::string mixStatus;
    float minStreamGainDb = -60.0f;
    float maxStreamGainDb = 6.0f;

    // Tuner: the button on Home exists when the node has a guitar input to listen to
    bool tunerAvailable = false;
    bool tunerVoiced = false;           // a note is being heard
    std::string tunerNote;              // "E", "F#"; "--" when nothing is heard
    std::string tunerOctave;            // "2"
    std::string tunerCentsText;         // "+7", "-12", "0"
    std::string tunerFrequencyText;     // "82.4 Hz"
    std::string tunerReferenceText;     // "A4 = 440 Hz"
    std::string tunerHint;              // "Tune up" (flat), "Tune down" (sharp), "In tune", "Play a string"
    float tunerCents = 0.0f;
    bool tunerInTune = false;
    // Diameter of the bubble relative to its ring: smaller when the string is flat, larger when it is sharp, 1000 on pitch
    int tunerBubblePermille = 1000;
    Severity tunerSeverity = Severity::Neutral;

    // Audio devices (a standalone node on a computer): the Settings button and its screen
    bool canSelectAudio = false;
    std::string audioSummary;       // "MacBook Pro Speakers / MacBook Pro Microphone"
    bool audioInputTab = false;     // the screen lists the inputs (else the outputs)
    std::vector<Row> audioRows;
    std::string audioStatus;        // "MacBook Pro Speakers, 44100 Hz, 64 frames"
    bool audioChannelVisible = false;
    std::string audioChannelText;   // "Input channel 1 of 2"

    // Licenses (opened from Settings): the third-party software of this build, then the text of one, a page at a time
    std::vector<Row> licenseRows;
    std::string licenseTitle;     // "Open source licenses", or the software and its license
    std::string licenseText;      // empty while the list shows
    std::string licensePageText;  // "Page 2 of 6"
    bool licensePrev = false;
    bool licenseNext = false;

    // Settings
    std::vector<Row> modes;
    std::vector<std::pair<std::string, std::string>> info;

    // Short feedback after a command (cleared after a few seconds)
    std::string message;
    Severity messageSeverity = Severity::Neutral;

    // Deterministic text form of every field, used to detect changes and in test failures
    std::string describe() const;
};

}  // namespace jamzero::ui
