#include "jamzero/ui/view_model.hpp"

namespace jamzero::ui {

const char* screenName(Screen screen) noexcept {
    switch (screen) {
        case Screen::Home: return "Home";
        case Screen::Presets: return "Presets";
        case Screen::Effects: return "Effects";
        case Screen::Player: return "Player";
        case Screen::Rooms: return "Rooms";
        case Screen::Volume: return "Volume";
        case Screen::Settings: return "Settings";
        case Screen::Mix: return "Mix";
        case Screen::Tuner: return "Tuner";
        case Screen::Library: return "Library";
        case Screen::Audio: return "Audio";
        case Screen::EffectPage: return "EffectPage";
        case Screen::EffectPicker: return "EffectPicker";
        case Screen::Licenses: return "Licenses";
    }
    return "?";
}

namespace {

void addRows(std::string& out, const char* title, const std::vector<Row>& rows) {
    out += title;
    out += ":\n";
    for (const Row& r : rows) {
        out += "  [";
        out += r.active ? 'A' : '-';
        out += r.selected ? 'S' : '-';
        out += r.enabled ? 'E' : '-';
        out += "] ";
        if (r.icon == RowIcon::Folder) out += "(folder) ";
        if (r.icon == RowIcon::Back) out += "(back) ";
        if (r.icon == RowIcon::File) out += "(file) ";
        out += r.text + " | " + r.detail + "\n";
    }
}

}  // namespace

std::string ViewModel::describe() const {
    std::string s;
    s += std::string("screen: ") + screenName(screen) + "\n";
    s += "status: " + modeText + " | " + connectionText + " (" + std::to_string(static_cast<int>(connectionSeverity)) + ")\n";
    s += "home: " + presetNumber + " | " + presetName + " | " + roomName + " | " + volumeText + " | " + std::to_string(volumePercent) + "% | gain " + inputGainText + "\n";
    s += "health: " + audioHealthText + " (" + std::to_string(static_cast<int>(audioHealthSeverity)) + ") | " + networkHealthText + " (" +
         std::to_string(static_cast<int>(networkHealthSeverity)) + ")\n";
    s += "preset folder: " + presetFolderText + (canOpenFolders ? " (can open)" : "") + (canDownloadPresets ? " (can download)" : "") + "\n";
    addRows(s, "presets", presets);
    s += std::string("confirm: ") + (confirmVisible ? "yes " : "no ") + confirmText + "\n";
    s += std::string("effects: ") + (effectsTab ? "tab " : "no tab ") + effectsTitle + (presetModified ? " modified" : "") + (canSave ? " writable" : " read-only") + "\n";
    for (const EffectRow& e : effects) {
        s += std::string("  [") + (e.toggleable ? (e.enabled ? "ON" : "off") : "--") + "] " + e.name + (e.slot ? " {" + e.zone + ", " + (e.type.empty() ? std::string("empty") : e.type) + "}" : std::string()) + "\n";
        for (const EffectParamRow& p : e.params) {
            s += "    " + p.name + " | " + p.valueText + " | " + std::to_string(p.value) + " [" + std::to_string(p.min) + ", " + std::to_string(p.max) +
                 " step " + std::to_string(p.step) + "]" + (p.tap ? " tap" : "") + (p.idle ? " idle" : "") + "\n";
        }
        if (!e.moreText.empty()) s += "    (" + e.moreText + ")\n";
        if (e.file != LibraryKind::None) s += "    file: " + e.fileText + "\n";
        if (e.hasSteps) s += "    steps: " + e.stepsText + (e.canAddStep ? " +" : "") + (e.canRemoveStep ? " -" : "") + "\n";
    }
    for (const auto* chain : {&chainBeforeAmp, &chainAfterAmp}) {
        s += chain == &chainBeforeAmp ? "chain before:" : "chain after:";
        for (const ChainBlock& b : *chain) {
            s += " [" + std::to_string(b.effect) + " " + b.caption + " " + b.title + " t" + std::to_string(static_cast<int>(b.tone)) + (b.enabled ? "" : " off") +
                 (b.moving ? " moving" : "") + "]";
        }
        s += "\n";
    }
    s += std::string("move: ") + (moving ? moveText : std::string("-")) + (canMoveBack ? " <" : "") + (canMoveForward ? " >" : "") + "\n";
    s += "page: " + std::to_string(pageEffect) + " " + std::to_string(openBlock) + " " + pageTitle + (pageCanChangeType ? " type" : "") + (pageCanRemove ? " remove" : "") + "\n";
    s += "picker: " + pickerTitle + "\n";
    addRows(s, "picker categories", pickerCategories);
    addRows(s, "picker models", pickerModels);
    s += "library: " + std::to_string(static_cast<int>(libraryKind)) + " " + libraryTitle + " | " + libraryPathText + " | " + libraryHint + "\n";
    addRows(s, "library rows", libraryRows);
    s += "save dialog: " + std::to_string(static_cast<int>(saveDialog)) + " " + saveDialogText + " | " + cloneName + (cloneNameValid ? " valid" : " invalid") +
         " | " + saveDialogCaption + " | " + saveDialogDetail + " | " + saveDialogButton + "\n";
    s += std::string("player: ") + (playerTab ? "tab " : "no tab ") + playerTitle + " | " + playerTimeText + " | " + std::to_string(playerProgressPermille / 10) + "% | " +
         (playerPlaying ? "playing " : "idle ") + playerButtonText + " | " + playerStatus + " (" + std::to_string(static_cast<int>(playerStatusSeverity)) +
         ") | " + trackGainText + " " + std::to_string(trackGainDb) + "\n";
    addRows(s, "tracks", tracks);
    if (!playerEmptyText.empty()) s += "no file: " + playerEmptyTitle + ": " + playerEmptyText + "\n";
    if (!roomsEmptyText.empty()) s += "no room: " + roomsEmptyText + "\n";
    s += "files: " + trackFolderText + " | loop " + (playerLoop ? "on" : "off") + " | record " + (recordAvailable ? "available " : "none ") +
         (recording ? "recording " : "") + recordText + " | " + (trackEditable ? "editable" : "fixed") + "\n";
    addRows(s, "rooms", rooms);
    s += "room status: " + roomStatus + "\n";
    s += "room code: " + roomCode + (roomsEditable ? " editable" : "") + (roomActive ? " active" : "") + (roomManaged ? " managed" : "") + "\n";
    s += "player: " + playerName + "\n";
    if (screenTurnable) s += std::string("screen turned: ") + (screenTurned ? "yes" : "no") + "\n";
    if (updateVisible) s += "update: " + updateText + " (" + std::to_string(static_cast<int>(updateSeverity)) + ")\n";
    s += "input gain: " + std::to_string(inputGainDb) + " [" + std::to_string(minGainDb) + ", " + std::to_string(maxGainDb) + "]\n";
    s += "volume: " + std::to_string(volumeDb) + " [" + std::to_string(minVolumeDb) + ", " + std::to_string(maxVolumeDb) + "] " +
         (muted ? "muted" : "on") + "\n";
    s += std::string("network: ") + (networked ? "rooms" : "none") + "\n";
    s += std::string("nav: ") + secondTabText + (guitarChain ? " (guitar chain)" : " (no guitar chain)") + "\n";
    s += "mix: " + mixStatus + " [" + std::to_string(minStreamGainDb) + ", " + std::to_string(maxStreamGainDb) + "]\n";
    for (const StreamRow& r : streams) s += "  " + r.name + " | " + r.gainText + " | " + std::to_string(r.gainDb) + (r.muted ? " muted" : " on") + (r.remote ? " remote" : " local") + "\n";
    s += std::string("tuner: ") + (tunerAvailable ? "available " : "none ") + (tunerVoiced ? "voiced " : "silent ") + tunerNote + tunerOctave + " | " +
         tunerCentsText + " | " + tunerFrequencyText + " | " + tunerReferenceText + " | " + tunerHint + " | " + std::to_string(tunerCents) +
         (tunerInTune ? " in tune " : " off ") + std::to_string(tunerBubblePermille) + " (" + std::to_string(static_cast<int>(tunerSeverity)) + ")\n";
    s += std::string("audio: ") + (canSelectAudio ? "selectable " : "fixed ") + audioSummary + " | " + (audioInputTab ? "inputs" : "outputs") + " | " +
         audioStatus + " | " + (audioChannelVisible ? audioChannelText : std::string("-")) + "\n";
    addRows(s, "audio rows", audioRows);
    s += "licenses: " + licenseTitle + " | " + licensePageText + (licensePrev ? " prev" : "") + (licenseNext ? " next" : "") + " | " +
         std::to_string(licenseText.size()) + " chars\n";
    addRows(s, "license rows", licenseRows);
    addRows(s, "modes", modes);
    s += "info:\n";
    for (const auto& kv : info) s += "  " + kv.first + ": " + kv.second + "\n";
    s += "message: " + message + " (" + std::to_string(static_cast<int>(messageSeverity)) + ")\n";
    return s;
}

}  // namespace jamzero::ui
