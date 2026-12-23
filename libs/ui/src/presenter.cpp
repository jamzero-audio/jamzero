#include "jamzero/ui/presenter.hpp"

#include <algorithm>
#include <string_view>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <functional>
#include <set>

#include "jamzero/domain/preset_name.hpp"
#include "jamzero/domain/room_code.hpp"
#include "jamzero/notices/notices.hpp"

namespace jamzero::ui {

namespace {

using domain::CommandStatus;
using domain::ConnectionState;
using domain::DeviceMode;

constexpr DeviceMode kModes[] = {DeviceMode::Guitar, DeviceMode::Audio, DeviceMode::Monitor};

// A page of a license text: about a screen and a half of the 640-pixel panel (it scrolls)
constexpr size_t kLicensePageChars = 2400;

// printf into a std::string
template <typename... Args>
std::string format(const char* fmt, Args... args) {
    char buf[160];
    std::snprintf(buf, sizeof(buf), fmt, args...);
    return buf;
}

std::string capitalized(const char* text) {
    std::string s = text;
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

Severity connectionSeverity(ConnectionState c) {
    switch (c) {
        case ConnectionState::Connected: return Severity::Ok;
        case ConnectionState::Connecting: return Severity::Warning;
        case ConnectionState::Failed:
        case ConnectionState::NoLink: return Severity::Error;
        case ConnectionState::Disconnected: break;
    }
    return Severity::Neutral;
}

// Streams of the Mix screen: every stream but the track player's, which has its own screen
const domain::StreamState* mixStream(const domain::DeviceState& state, int row) {
    int n = 0;
    for (const domain::StreamState& st : state.streams) {
        if (st.id == domain::kTrackStreamId) continue;
        if (n++ == row) return &st;
    }
    return nullptr;
}

// "2:05" from milliseconds
std::string clockText(uint32_t ms) {
    const uint32_t s = ms / 1000;
    return format("%u:%02u", s / 60, s % 60);
}

// Within this many cents of the note the string counts as tuned (a UX choice, ASSUMED: clip-on tuners use 2 to 5)
constexpr float kInTuneCents = 3.0f;
// The bubble grows 1.2 percent of the ring per cent of detune: 40% smaller at 50 cents flat, 60% larger at 50 cents sharp
constexpr float kBubblePermillePerCent = 12.0f;

constexpr const char* kNoteNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

bool hasGuitarChain(DeviceMode m) { return m == DeviceMode::Guitar; }

std::string volumeText(float db, bool muted) { return muted ? "MUTED" : format("%.0f dB", static_cast<double>(db)); }

// Gain is signed so that +0 and -0 read the same way on screen
std::string gainText(float db) { return format("%+.0f dB", static_cast<double>(db)); }

// "+3 dB", "120 ms", "0.5 s", "6.5" (no unit): decimals follow the parameter step
int findParam(const domain::EffectState& e, const std::string& key) {
    for (size_t i = 0; i < e.params.size(); ++i) {
        if (e.params[i].key == key) return static_cast<int>(i);
    }
    return -1;
}

// The note that replaces a delay's time when it is not off; -1 for any other parameter
int noteOf(const domain::EffectState& e, int param) {
    const std::string& key = e.params[static_cast<size_t>(param)].key;
    return key == "time_ms" ? findParam(e, "note") : key == "time_1_ms" ? findParam(e, "note_1") : key == "time_2_ms" ? findParam(e, "note_2") : -1;
}

std::string paramText(const domain::EffectParamState& p) {
    if (!p.labels.empty()) {
        const long i = p.step > 0.0f ? std::lround((p.value - p.min) / p.step) : 0;
        return p.labels[static_cast<size_t>(std::clamp<long>(i, 0, static_cast<long>(p.labels.size()) - 1))];
    }
    const char* sign = p.unit == "dB" ? "+" : "";
    const std::string number = format((std::string("%") + sign + (p.step >= 1.0f ? ".0f" : ".1f")).c_str(), static_cast<double>(p.value));
    return p.unit.empty() ? number : number + " " + p.unit;
}

// Immediate subfolders of `folder` among the folders that hold items (a folder "a/b" also makes "a" exist)
std::vector<std::string> subfolders(const std::vector<std::string>& itemFolders, const std::string& folder) {
    std::set<std::string> out;
    const std::string prefix = folder.empty() ? std::string() : folder + "/";
    for (const std::string& f : itemFolders) {
        if (f.size() <= prefix.size() || f.compare(0, prefix.size(), prefix) != 0) continue;
        const std::string rest = f.substr(prefix.size());
        out.insert(prefix + rest.substr(0, rest.find('/')));
    }
    return {out.begin(), out.end()};
}

// True when `f` is `folder` or below it
bool within(const std::string& f, const std::string& folder) {
    return folder.empty() || f == folder || (f.size() > folder.size() && f.compare(0, folder.size(), folder) == 0 && f[folder.size()] == '/');
}

std::string parentOf(const std::string& folder) {
    const size_t slash = folder.rfind('/');
    return slash == std::string::npos ? std::string() : folder.substr(0, slash);
}

std::string lastName(const std::string& folder) {
    const size_t slash = folder.rfind('/');
    return slash == std::string::npos ? folder : folder.substr(slash + 1);
}

// "Presets / Blues / Live"
// A name a recording can take: what the device accepts (no folder, no leading dot or space, at most 64 characters)
bool validTrackName(const std::string& name) {
    if (name.empty() || name.size() > 64 || name.front() == '.' || name.front() == ' ' || name.back() == ' ') return false;
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::string_view("._- ()[]+,'&#!~@=").find(c) != std::string_view::npos;
        if (!ok) return false;
    }
    return true;
}

// The Player exists with audio files, a place to record to, or a card to ask for
bool hasPlayer(const domain::DeviceState& s) { return !s.tracks.empty() || s.recorder.available || s.recorder.cardMissing; }

std::string folderTitle(const std::string& root, const std::string& folder) {
    std::string out = root;
    size_t start = 0;
    while (!folder.empty() && start <= folder.size()) {
        size_t end = folder.find('/', start);
        if (end == std::string::npos) end = folder.size();
        out += " / " + folder.substr(start, end - start);
        start = end + 1;
    }
    return out;
}

// Name of a library file from its package path, for a file the list does not hold (any more)
std::string fileName(const std::vector<domain::LibraryItem>& items, const std::string& path) {
    if (path.empty()) return "None";
    for (const auto& item : items) {
        if (item.path == path) return item.name;
    }
    const size_t slash = path.rfind('/');
    const std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
    const size_t dot = base.rfind('.');
    return dot == std::string::npos || dot == 0 ? base : base.substr(0, dot);
}

constexpr uint64_t kRescanPeriodMs = 2000;
constexpr int guitarZoneSize = 4;  // stages before or after the amp (guitar::kMaxStagesPerZone; the UI does not link the guitar library)

const domain::EffectTypeInfo* typeOf(const domain::DeviceState& state, const std::string& id) {
    for (const auto& t : state.effectTypes) {
        if (t.id == id) return &t;
    }
    return nullptr;
}

BlockTone categoryTone(const std::string& category) {
    if (category == "drive") return BlockTone::Drive;
    if (category == "delay") return BlockTone::Delay;
    if (category == "pitch") return BlockTone::Pitch;
    if (category == "reverb") return BlockTone::Reverb;
    if (category == "modulation") return BlockTone::Modulation;
    if (category == "dynamics") return BlockTone::Dynamics;
    if (category == "eq") return BlockTone::Eq;
    return BlockTone::Other;
}

BlockTone toneOf(const domain::DeviceState& state, const domain::EffectState& e) {
    if (e.slot) {
        const auto* t = typeOf(state, e.type);
        return t ? categoryTone(t->category) : BlockTone::Utility;
    }
    if (e.id == "gate") return BlockTone::Gate;
    if (e.id == "amp") return BlockTone::Amp;
    if (e.id == "cab") return BlockTone::Cab;
    if (e.id == "eq") return BlockTone::Eq;
    return BlockTone::Utility;
}

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool isStage(const domain::EffectState& e) { return e.slot && !e.type.empty(); }

// Stages in a zone
int stageCount(const domain::DeviceState& state, domain::EffectZone zone) {
    int n = 0;
    for (const auto& e : state.effects) {
        if (isStage(e) && e.zone == zone) ++n;
    }
    return n;
}

// Row of the stage at `position` of a zone, -1 when there is none
int stageRow(const domain::DeviceState& state, domain::EffectZone zone, int position) {
    for (size_t i = 0; i < state.effects.size(); ++i) {
        const auto& e = state.effects[i];
        if (isStage(e) && e.zone == zone && e.position == position) return static_cast<int>(i);
    }
    return -1;
}

}  // namespace

UiPresenter::UiPresenter(IUiBackend& backend, uint32_t messageDurationMs) : backend_(backend), messageDurationMs_(messageDurationMs) {}

void UiPresenter::refresh(uint64_t nowMs) {
    nowMs_ = nowMs;
    rescanWhenDue();
    followPresetDownload();
    if (!message_.empty() && nowMs_ >= messageUntilMs_) {
        message_.clear();
        dirty_ = true;
    }
    // A whole view model at every frame (lists, texts, its signature) was about 20% of the P4's UI task, through the cache
    // the audio core shares
    if (!dirty_ && nowMs_ < nextIdleRebuildMs_ && backend_.state() == builtFrom_) return;
    rebuild();
}

uint64_t UiPresenter::RecentCount::update(uint64_t nowMs, uint64_t total, bool available) {
    constexpr uint64_t kWindowMs = 10000, kSampleMs = 500;
    if (!available) {
        samples.clear();
        return 0;
    }
    if (!samples.empty() && total < samples.back().second) samples.clear();  // the node (or its network session) started again
    if (samples.empty() || nowMs >= samples.back().first + kSampleMs) {
        samples.emplace_back(nowMs, total);
        // The base is the newest sample at least 10 s old (or the first one, when the screen is younger than that); it moves
        // with a new sample only, so the count changes once per sample (moved at other times it changed twice)
        while (samples.size() > 1 && nowMs >= samples[1].first + kWindowMs) samples.pop_front();
    }
    // Up to the newest sample, not the live total: an overloaded node misses blocks all the time, and a count that changed
    // at every frame made the screen redraw at every frame (35-45 per second on the P4, which slowed the audio core further)
    return samples.back().second - samples.front().second;
}

void UiPresenter::rebuild() {
    const auto state = backend_.state();
    builtFrom_ = state;
    nextIdleRebuildMs_ = nowMs_ + kIdleRebuildMs;
    const domain::DeviceCapabilities caps = backend_.capabilities();
    const HealthInfo health = backend_.health();
    const DeviceInfo info = backend_.info();

    // A pending choice follows its preset when the list changes, and dies when it is applied elsewhere or no longer exists
    const int presetCount = static_cast<int>(state->presets.size());
    if (pendingPreset_ >= 0) {
        const bool same = pendingPreset_ < presetCount && state->presets[static_cast<size_t>(pendingPreset_)].id == pendingPresetId_;
        if (!same) {
            pendingPreset_ = -1;
            for (int i = 0; i < presetCount; ++i) {
                if (state->presets[static_cast<size_t>(i)].id == pendingPresetId_) pendingPreset_ = i;
            }
        }
    }
    if (pendingPreset_ == state->presetIndex) pendingPreset_ = -1;
    if (screen_ == Screen::Library && (state->effects.empty() || libraryKind_ == LibraryKind::None)) screen_ = Screen::Effects;
    // The page, the picker and the move bar follow rows that still exist
    const int effectCount = static_cast<int>(state->effects.size());
    if (pageEffect_ >= effectCount || (pageEffect_ >= 0 && state->effects[static_cast<size_t>(pageEffect_)].slot &&
                                       state->effects[static_cast<size_t>(pageEffect_)].type.empty())) {
        pageEffect_ = -1;
    }
    if (screen_ == Screen::EffectPage && pageEffect_ < 0) screen_ = Screen::Effects;
    if (pickerEffect_ >= effectCount || (pickerEffect_ >= 0 && !state->effects[static_cast<size_t>(pickerEffect_)].slot)) pickerEffect_ = -1;
    if (screen_ == Screen::EffectPicker && pickerEffect_ < 0) screen_ = Screen::Effects;
    if (moveEffect_ >= effectCount || (moveEffect_ >= 0 && !isStage(state->effects[static_cast<size_t>(moveEffect_)])) || screen_ != Screen::Effects) {
        moveEffect_ = -1;
    }

    // The second tab follows the mode: a mode switch moves the screen with it
    const bool guitarChain = hasGuitarChain(state->mode);
    if (guitarChain && screen_ == Screen::Mix) screen_ = Screen::Presets;
    if (!guitarChain && screen_ == Screen::Presets) screen_ = Screen::Mix;
    if (state->effects.empty() && (screen_ == Screen::Effects || screen_ == Screen::Library || screen_ == Screen::EffectPage || screen_ == Screen::EffectPicker)) {
        screen_ = guitarChain ? Screen::Presets : Screen::Mix;
    }
    if (!hasPlayer(*state) && screen_ == Screen::Player) screen_ = Screen::Home;
    if (state->rooms.empty() && !state->roomsEditable && screen_ == Screen::Rooms) screen_ = Screen::Home;
    // The tuner screen needs a listening tuner: a mode without a guitar input, or a stopped tuner, sends it home
    if (screen_ == Screen::Tuner && !(state->tuner.available && state->tuner.active)) screen_ = Screen::Home;

    // A save dialog belongs to the preset it was opened for and to edits that still exist; a file dialog to a file that still exists
    const bool fileDialog = saveDialog_ == SaveDialog::RenameTrack || saveDialog_ == SaveDialog::ConfirmDelete;
    const bool roomDialog = saveDialog_ == SaveDialog::RoomCode || saveDialog_ == SaveDialog::RoomName || saveDialog_ == SaveDialog::ConfirmForget;
    const UpdateInfo update = backend_.updateInfo();
    // A computer's app found a later version (it looks at start): said once, wherever the person is
    if (update.supported && update.download && update.state == UpdateInfo::State::Available && update.version != announcedUpdate_) {
        announcedUpdate_ = update.version;
        notify("JamZero " + update.version + " is available: Settings", Severity::Ok);
    }
    if (saveDialog_ == SaveDialog::ConfirmUpdate) {
        if (screen_ != Screen::Settings || update.state != UpdateInfo::State::Available) saveDialog_ = SaveDialog::None;
    } else if (saveDialog_ == SaveDialog::PresetCode) {
        if (screen_ != Screen::Presets) saveDialog_ = SaveDialog::None;
    } else if (saveDialog_ == SaveDialog::PlayerName) {
        if (screen_ != Screen::Settings || !state->roomsEditable) saveDialog_ = SaveDialog::None;
    } else if (roomDialog) {
        // A dialog about a room lives while that room is still the active one (joining asks for no room)
        const bool same = saveDialog_ == SaveDialog::RoomCode ||
                          (state->roomIndex >= 0 && state->roomIndex < static_cast<int>(state->rooms.size()) &&
                           state->rooms[static_cast<size_t>(state->roomIndex)].id == dialogRoom_);
        if (!same || screen_ != Screen::Rooms || !state->roomsEditable) saveDialog_ = SaveDialog::None;
    } else if (fileDialog) {
        const bool exists = std::any_of(state->tracks.begin(), state->tracks.end(), [&](const domain::TrackInfo& t) { return t.id == dialogTrack_; });
        if (!exists || screen_ != Screen::Player) saveDialog_ = SaveDialog::None;
    } else if (saveDialog_ != SaveDialog::None &&
               (!guitarChain || state->presetIndex != dialogPreset_ || (saveDialog_ == SaveDialog::ConfirmOverwrite && !state->presetModified))) {
        saveDialog_ = SaveDialog::None;
    }

    ViewModel v;
    if (sideBySide_) {
        const auto hasPage = [&](int row) { return row >= 0 && row < effectCount && !(state->effects[static_cast<size_t>(row)].slot && state->effects[static_cast<size_t>(row)].type.empty()); };
        if (screen_ == Screen::Effects && moveEffect_ < 0) {
            for (int i = 0; i < effectCount && !hasPage(lastPage_); ++i) {
                if (!state->effects[static_cast<size_t>(i)].slot && state->effects[static_cast<size_t>(i)].id == "amp") lastPage_ = i;
            }
            if (hasPage(lastPage_)) {
                pageEffect_ = lastPage_;
                screen_ = Screen::EffectPage;
            }
        }
        if (screen_ == Screen::EffectPage) lastPage_ = pageEffect_;
    }
    v.screen = screen_;
    v.openBlock = screen_ == Screen::EffectPicker ? pickerEffect_ : screen_ == Screen::EffectPage || screen_ == Screen::Library ? pageEffect_ : -1;
    v.guitarChain = guitarChain;
    v.secondTabText = guitarChain ? "Presets" : "Mix";

    v.modeText = capitalized(domain::deviceModeName(state->mode));
    // A node without rooms (a plugin, a package for playing alone) has no network to report; one that has rooms but sits in none
    // is not in trouble either
    const bool hasRoom = state->roomIndex >= 0 && state->roomIndex < static_cast<int>(state->rooms.size());
    v.networked = !state->rooms.empty() || state->roomsEditable;
    if (!v.networked || state->connection == ConnectionState::NoLink) {
        // No network to talk about, or a cable unplugged: the network status is not shown at all
        v.connectionText.clear();
    } else if (!hasRoom) {
        v.connectionText = "No room";
    } else {
        v.connectionText = capitalized(domain::connectionStateName(state->connection));
        v.connectionSeverity = connectionSeverity(state->connection);
    }

    const bool hasPreset = state->presetIndex >= 0 && state->presetIndex < presetCount;
    if (guitarChain) {
        v.presetNumber = hasPreset ? format("%02d", state->presetIndex + 1) : "--";
        v.presetName = hasPreset ? state->presets[static_cast<size_t>(state->presetIndex)].name : "No preset";
    } else {
        // Without a guitar chain the home screen names what the node does instead of a preset
        v.presetNumber = "";
        v.presetName = state->mode == DeviceMode::Monitor ? "Monitor mix" : "Audio interface";
    }
    v.roomName = hasRoom ? state->rooms[static_cast<size_t>(state->roomIndex)].name : "No room";
    v.volumeText = volumeText(state->volumeDb, state->muted);
    const float span = caps.maxVolumeDb - caps.minVolumeDb;
    const float fraction = span > 0.0f ? (state->volumeDb - caps.minVolumeDb) / span : 0.0f;
    v.volumePercent = static_cast<int>(std::lround(std::clamp(fraction, 0.0f, 1.0f) * 100.0f));
    v.inputGainText = gainText(state->inputGainDb);

    const uint64_t lateNow = misses_.update(nowMs_, health.deadlineMisses, health.available);
    const uint64_t droppedNow = drops_.update(nowMs_, health.blocksDropped, health.available);
    // Taken once per kHealthTickMs (and at once when the data comes or goes): see kHealthTickMs
    if (!shown_.set || nowMs_ >= nextHealthTickMs_ || health.available != shown_.available) {
        shown_ = {true, health.available, lateNow, droppedNow, health.packetLossPercent, health.activePeers};
        nextHealthTickMs_ = nowMs_ + kHealthTickMs;
    }
    const uint64_t late = shown_.late, dropped = shown_.dropped;
    if (!health.available) {
        v.audioHealthText = "Audio: no data";
        v.audioHealthSeverity = Severity::Neutral;
    } else if (late == 0) {
        v.audioHealthText = "Audio OK";
        v.audioHealthSeverity = Severity::Ok;
    } else {
        v.audioHealthText = format("Audio: %llu late block%s (10 s)", static_cast<unsigned long long>(late), late == 1 ? "" : "s");
        v.audioHealthSeverity = Severity::Warning;
    }
    switch (state->connection) {
        case ConnectionState::Connected:
            if (health.available && (dropped > 0 || shown_.loss > 1.0)) {
                v.networkHealthText = format("Network: %llu dropped (10 s), loss %.1f%%", static_cast<unsigned long long>(dropped),
                                             shown_.loss);
                v.networkHealthSeverity = Severity::Warning;
            } else {
                v.networkHealthText = health.available ? format("Network OK: %u peer%s, loss %.1f%%", shown_.peers,
                                                                shown_.peers == 1 ? "" : "s", shown_.loss)
                                                       : std::string("Network OK");
                v.networkHealthSeverity = Severity::Ok;
            }
            break;
        case ConnectionState::Connecting:
            v.networkHealthText = "Network: connecting...";
            v.networkHealthSeverity = Severity::Warning;
            break;
        case ConnectionState::Failed:
            v.networkHealthText = "Network: failed";
            v.networkHealthSeverity = Severity::Error;
            break;
        case ConnectionState::NoLink:
            break;  // hidden: see below
        case ConnectionState::Disconnected:
            v.networkHealthText = "Network: no peers";
            v.networkHealthSeverity = Severity::Neutral;
            break;
    }
    if (!hasRoom) {
        v.networkHealthText = "Network: not in a room";
        v.networkHealthSeverity = Severity::Neutral;
    }
    if (state->connection == ConnectionState::NoLink) {
        v.networkHealthText.clear();  // the cable is out: the indicator is hidden
        v.networkHealthSeverity = Severity::Neutral;
    }

    {
        // The Presets screen shows one folder: Back, its subfolders, then its presets
        std::vector<std::string> folders;
        for (const auto& p : state->presets) folders.push_back(p.folder);
        const bool exists = presetFolder_.empty() ||
                            std::any_of(folders.begin(), folders.end(), [&](const std::string& f) { return within(f, presetFolder_); });
        if (!exists) presetFolder_.clear();
        presetTargets_.clear();
        if (!presetFolder_.empty()) {
            Row r;
            r.text = "Back";
            r.detail = parentOf(presetFolder_).empty() ? "Presets" : lastName(parentOf(presetFolder_));
            r.icon = RowIcon::Back;
            v.presets.push_back(std::move(r));
            presetTargets_.push_back({RowTarget::Kind::Back, -1, parentOf(presetFolder_)});
        }
        const std::string activeFolder = hasPreset ? state->presets[static_cast<size_t>(state->presetIndex)].folder : std::string("\n");
        for (const std::string& sub : subfolders(folders, presetFolder_)) {
            const auto count = std::count_if(folders.begin(), folders.end(), [&](const std::string& f) { return within(f, sub); });
            Row r;
            r.text = lastName(sub);
            r.detail = format("%d preset%s", static_cast<int>(count), count == 1 ? "" : "s");
            r.active = within(activeFolder, sub);
            r.icon = RowIcon::Folder;
            v.presets.push_back(std::move(r));
            presetTargets_.push_back({RowTarget::Kind::Folder, -1, sub});
        }
        for (int i = 0; i < presetCount; ++i) {
            if (state->presets[static_cast<size_t>(i)].folder != presetFolder_) continue;
            Row r;
            r.text = state->presets[static_cast<size_t>(i)].name;
            r.detail = format("%02d", i + 1);
            r.active = i == state->presetIndex;
            r.selected = i == pendingPreset_;
            v.presets.push_back(std::move(r));
            presetTargets_.push_back({RowTarget::Kind::Item, i, {}});
        }
        v.presetFolderText = folderTitle("Presets", presetFolder_);
        v.canOpenFolders = backend_.canOpenFolders();
        v.canDownloadPresets = backend_.presetDownload().supported;
    }
    v.confirmVisible = pendingPreset_ >= 0;
    if (v.confirmVisible) {
        v.confirmText = "Activate " + state->presets[static_cast<size_t>(pendingPreset_)].name + "?";
        if (state->presetModified) v.confirmText += " Unsaved changes are lost.";
    }

    size_t ampRow = state->effects.size();
    for (size_t i = 0; i < state->effects.size(); ++i) {
        if (!state->effects[i].slot && state->effects[i].id == "amp") ampRow = i;
    }
    for (size_t i = 0; i < state->effects.size(); ++i) {
        const domain::EffectState& e = state->effects[i];
        EffectRow r;
        r.name = e.slot && e.type.empty() ? "Add effect" : e.name;
        r.toggleable = e.toggleable;
        r.enabled = e.enabled;
        r.slot = e.slot;
        r.type = e.type;
        if (e.slot) r.zone = i < ampRow ? "Before the amp" : "After the amp";
        // An effect with main parameters shows only those until its card is opened; a sequencer shows its used steps
        const bool split = e.mainParams > 0 && static_cast<size_t>(e.mainParams) < e.params.size();
        const bool open = split && openEffects_.count(e.id) != 0;
        size_t shown = split && !open ? static_cast<size_t>(e.mainParams) : e.params.size();
        if (e.stepCountParam >= 0 && static_cast<size_t>(e.stepCountParam) < e.params.size() && e.firstStepParam >= 0) {
            const domain::EffectParamState& count = e.params[static_cast<size_t>(e.stepCountParam)];
            const int used = static_cast<int>(std::lround(count.value));
            shown = std::min(e.params.size(), static_cast<size_t>(e.firstStepParam + used));
            r.hasSteps = true;
            r.stepsText = format("%d step%s", used, used == 1 ? "" : "s");
            r.canAddStep = count.value + count.step <= count.max;
            r.canRemoveStep = count.value - count.step >= count.min;
        }
        for (size_t k = 0; k < shown; ++k) {
            const domain::EffectParamState& p = e.params[k];
            EffectParamRow row{p.name, paramText(p), p.value, p.min, p.max, p.step};
            row.tap = p.key == "tempo";
            const int note = noteOf(e, static_cast<int>(k));
            row.idle = note >= 0 && e.params[static_cast<size_t>(note)].value > 0.0f;
            if (row.idle) row.valueText = "set by the note";
            r.params.push_back(std::move(row));
        }
        if (split) r.moreText = open ? "Fewer settings" : "More settings";
        if (!e.slot && e.id == "amp") {
            r.file = LibraryKind::Model;
            r.fileText = fileName(state->models, state->modelPath);
        } else if (!e.slot && e.id == "cab") {
            r.file = LibraryKind::Cabinet;
            r.fileText = fileName(state->cabinets, state->cabinetPath);
        }
        v.effects.push_back(std::move(r));
    }
    {
        // The chain: everything before the amp row on the first line, the amp and the rest on the second
        bool afterAmp = false;
        for (size_t i = 0; i < state->effects.size(); ++i) {
            const domain::EffectState& e = state->effects[i];
            if (!e.slot && e.id == "amp") afterAmp = true;
            ChainBlock b;
            b.effect = static_cast<int>(i);
            b.tone = toneOf(*state, e);
            if (e.slot && e.type.empty()) {
                b.title = "+";
                b.caption = "ADD";
                b.add = true;
            } else if (e.slot) {
                const auto* t = typeOf(*state, e.type);
                b.title = t ? t->model : e.name;
                if (b.title == "Compressor") b.title = "Comp";  // wider than a block: it was cut in two
                b.caption = t ? upper(t->categoryName) : std::string();
                b.enabled = e.enabled;
            } else {
                const EffectRow& row = v.effects[i];
                b.title = e.id == "trim" ? "Input" : e.id == "output" ? "Output" : e.id == "gate" ? "Noise" : e.id == "eq" ? "EQ" : row.fileText;
                b.caption = e.id == "trim" ? "IN" : e.id == "output" ? "OUT" : e.id == "gate" ? "NOISE" : upper(e.id);
                // An amp or a cabinet without a file does nothing; a switched off block neither
                b.enabled = e.toggleable ? e.enabled : !(row.file != LibraryKind::None && row.fileText == "None");
            }
            b.moving = static_cast<int>(i) == moveEffect_;
            (afterAmp ? v.chainAfterAmp : v.chainBeforeAmp).push_back(std::move(b));
        }
        if (moveEffect_ >= 0) {
            const domain::EffectState& e = state->effects[static_cast<size_t>(moveEffect_)];
            const int pre = stageCount(*state, domain::EffectZone::BeforeAmp), post = stageCount(*state, domain::EffectZone::AfterAmp);
            const bool before = e.zone == domain::EffectZone::BeforeAmp;
            v.moving = true;
            v.moveText = "Move " + e.name;
            v.canMoveBack = e.position > 0 || (!before && pre < guitarZoneSize);
            v.canMoveForward = before ? (e.position < pre - 1 || post < guitarZoneSize) : e.position < post - 1;
        }
        if (pageEffect_ >= 0) {
            const domain::EffectState& e = state->effects[static_cast<size_t>(pageEffect_)];
            const auto* t = e.slot ? typeOf(*state, e.type) : nullptr;
            v.pageEffect = pageEffect_;
            v.pageTitle = t ? t->categoryName + " - " + t->model : e.name;
            v.pageTone = toneOf(*state, e);
            v.pageCanChangeType = isStage(e);
            v.pageCanRemove = isStage(e);
        }
        if (pickerEffect_ >= 0) {
            const domain::EffectState& e = state->effects[static_cast<size_t>(pickerEffect_)];
            const auto* current = typeOf(*state, e.type);
            v.pickerTitle = e.type.empty() ? std::string("Add an effect ") + (e.zone == domain::EffectZone::BeforeAmp ? "before the amp" : "after the amp")
                                           : "Replace " + e.name;
            const std::vector<std::string> cats = categories(*state);
            for (size_t c = 0; c < cats.size(); ++c) {
                Row r;
                for (const auto& t : state->effectTypes) {
                    if (t.category == cats[c]) r.text = t.categoryName;
                }
                r.selected = static_cast<int>(c) == pickerCategory_;
                r.active = current && current->category == cats[c];
                v.pickerCategories.push_back(std::move(r));
                v.pickerTones.push_back(categoryTone(cats[c]));
            }
            if (pickerCategory_ >= 0 && static_cast<size_t>(pickerCategory_) < cats.size()) {
                for (const auto& t : state->effectTypes) {
                    if (t.category != cats[static_cast<size_t>(pickerCategory_)]) continue;
                    Row r;
                    r.text = t.model;
                    r.active = current && current->id == t.id;
                    v.pickerModels.push_back(std::move(r));
                }
            }
        }
    }
    {
        // The Library screen: one folder of the models or impulse responses
        const bool model = libraryKind_ == LibraryKind::Model;
        const std::vector<domain::LibraryItem>& items = model ? state->models : state->cabinets;
        const std::string& current = model ? state->modelPath : state->cabinetPath;
        const char* root = model ? "models" : "impulses";
        std::vector<std::string> folders;
        for (const auto& item : items) folders.push_back(item.folder);
        const bool exists = libraryFolder_.empty() ||
                            std::any_of(folders.begin(), folders.end(), [&](const std::string& f) { return within(f, libraryFolder_); });
        if (!exists) libraryFolder_.clear();
        libraryTargets_.clear();
        if (libraryKind_ != LibraryKind::None) {
            v.libraryKind = libraryKind_;
            v.libraryTitle = model ? "Amp model" : "Cabinet";
            v.libraryPathText = folderTitle(root, libraryFolder_);
            std::string currentFolder = "\n";
            for (const auto& item : items) {
                if (item.path == current) currentFolder = item.folder;
            }
            Row back;
            back.text = "Back";
            back.detail = libraryFolder_.empty() ? "Effects" : (parentOf(libraryFolder_).empty() ? root : lastName(parentOf(libraryFolder_)));
            back.icon = RowIcon::Back;
            v.libraryRows.push_back(std::move(back));
            libraryTargets_.push_back({RowTarget::Kind::Back, -1, parentOf(libraryFolder_)});
            for (const std::string& sub : subfolders(folders, libraryFolder_)) {
                const auto count = std::count_if(folders.begin(), folders.end(), [&](const std::string& f) { return within(f, sub); });
                Row r;
                r.text = lastName(sub);
                r.detail = format("%d file%s", static_cast<int>(count), count == 1 ? "" : "s");
                r.active = within(currentFolder, sub);
                r.icon = RowIcon::Folder;
                v.libraryRows.push_back(std::move(r));
                libraryTargets_.push_back({RowTarget::Kind::Folder, -1, sub});
            }
            if (libraryFolder_.empty()) {
                Row none;
                none.text = "None";
                none.detail = model ? "no amp" : "no cabinet";
                none.active = current.empty();
                v.libraryRows.push_back(std::move(none));
                libraryTargets_.push_back({RowTarget::Kind::Item, -1, {}});
            }
            for (size_t i = 0; i < items.size(); ++i) {
                if (items[i].folder != libraryFolder_) continue;
                Row r;
                r.text = items[i].name;
                const size_t dot = items[i].path.rfind('.');
                r.detail = dot == std::string::npos ? std::string() : items[i].path.substr(dot + 1);
                r.active = items[i].path == current;
                r.icon = RowIcon::File;
                v.libraryRows.push_back(std::move(r));
                libraryTargets_.push_back({RowTarget::Kind::Item, static_cast<int>(i), {}});
            }
            if (items.empty()) {
                const std::string kinds = model ? ".nam or .json model files" : ".wav impulse responses";
                v.libraryHint = backend_.canOpenFolders() ? "Open folder, then drop " + kinds + " into " + root + ", they appear here"
                                                          : "Copy " + kinds + " into the " + root + " folder of the card";
            }
        }
    }
    for (const domain::EffectTypeInfo& t : state->effectTypes) v.effectTypes.push_back({t.id, t.name});
    v.effectsTab = !state->effects.empty();
    v.effectsTitle = hasPreset ? state->presets[static_cast<size_t>(state->presetIndex)].name : "No preset";
    if (state->presetModified) v.effectsTitle += " *";
    v.presetModified = state->presetModified;
    v.canSave = state->presetsWritable;
    v.factoryPreset = hasPreset && state->presets[static_cast<size_t>(state->presetIndex)].factory;
    v.saveDialog = saveDialog_;
    v.cloneName = cloneName_;
    std::string cleanName;
    v.cloneNameValid = domain::normalizePresetName(cloneName_, cleanName);
    if (saveDialog_ == SaveDialog::ConfirmOverwrite) {
        v.saveDialogText = "Overwrite " + v.effectsTitle.substr(0, v.effectsTitle.size() - (state->presetModified ? 2 : 0)) + "?";
        v.saveDialogDetail = "The saved settings of this preset are replaced.";
        v.saveDialogButton = "Overwrite";
    } else if (saveDialog_ == SaveDialog::CloneName) {
        v.saveDialogText = "Name of the copy";
        v.saveDialogCaption = "NAME OF THE COPY";
        v.saveDialogButton = "Save copy";
    } else if (saveDialog_ == SaveDialog::RenameTrack) {
        v.saveDialogText = "New name";
        v.saveDialogCaption = "NEW NAME OF THE RECORDING";
        v.saveDialogButton = "Rename";
        v.cloneNameValid = validTrackName(cloneName_);
    } else if (saveDialog_ == SaveDialog::ConfirmDelete) {
        std::string name = dialogTrack_;
        for (const auto& t : state->tracks) {
            if (t.id == dialogTrack_) name = t.name;
        }
        v.saveDialogText = "Delete " + name + "?";
        v.saveDialogDetail = "The file is removed from the card.";
        v.saveDialogButton = "Delete";
    } else if (saveDialog_ == SaveDialog::PlayerName) {
        v.saveDialogText = "Player name";
        v.saveDialogCaption = "YOUR NAME, AS THE OTHER MUSICIANS SEE IT";
        v.saveDialogButton = "Save";
        v.cloneNameValid = domain::normalizePlayerName(cloneName_, cleanName);
    } else if (saveDialog_ == SaveDialog::RoomCode) {
        v.saveDialogText = "Join a room";
        v.saveDialogCaption = "CODE OF THE ROOM (12 DIGITS, 0-9 AND A-F)";
        v.saveDialogButton = "Join";
        v.cloneNameValid = domain::normalizeRoomCode(cloneName_, cleanName);
    } else if (saveDialog_ == SaveDialog::PresetCode) {
        v.saveDialogText = "Get a preset";
        v.saveDialogCaption = "CODE SHOWN ON JAMZERO.AUDIO (6 DIGITS)";
        v.saveDialogButton = "Get";
        v.cloneNameValid = domain::normalizePresetCode(cloneName_, cleanName);
    } else if (saveDialog_ == SaveDialog::RoomName) {
        v.saveDialogText = "Room name";
        v.saveDialogCaption = "NAME OF THE ROOM ON THIS DEVICE (EMPTY: THE CODE)";
        v.saveDialogButton = "Rename";
        v.cloneNameValid = domain::normalizeRoomName(cloneName_, cleanName);
    } else if (saveDialog_ == SaveDialog::ConfirmForget) {
        std::string name = dialogRoom_;
        for (const auto& r : state->rooms) {
            if (r.id == dialogRoom_) name = r.name;
        }
        v.saveDialogText = "Forget " + name + "?";
        v.saveDialogDetail = "This device leaves the room and removes it from its list. Its code still works for the others.";
        v.saveDialogButton = "Forget";
    } else if (saveDialog_ == SaveDialog::ConfirmUpdate) {
        v.saveDialogText = "Install version " + update.version + "?";
        v.saveDialogDetail = "The sound may cut out. Do not unplug the pedal.";
        v.saveDialogButton = "Install";
    }

    {
        const domain::PlayerState& pl = state->player;
        const domain::RecorderState& rec = state->recorder;
        const int trackCount = static_cast<int>(state->tracks.size());
        const bool loaded = pl.trackIndex >= 0 && pl.trackIndex < trackCount;
        v.playerTab = hasPlayer(*state);
        // One folder at a time, as on the Presets screen
        std::vector<std::string> folders;
        for (const auto& t : state->tracks) folders.push_back(t.folder);
        const bool exists = trackFolder_.empty() ||
                            std::any_of(folders.begin(), folders.end(), [&](const std::string& f) { return within(f, trackFolder_); });
        if (!exists) trackFolder_.clear();
        trackTargets_.clear();
        if (!trackFolder_.empty()) {
            Row r;
            r.text = "Back";
            r.detail = parentOf(trackFolder_).empty() ? "Files" : lastName(parentOf(trackFolder_));
            r.icon = RowIcon::Back;
            v.tracks.push_back(std::move(r));
            trackTargets_.push_back({RowTarget::Kind::Back, -1, parentOf(trackFolder_)});
        }
        const std::string playingFolder =
            loaded && pl.state == domain::PlaybackState::Playing ? state->tracks[static_cast<size_t>(pl.trackIndex)].folder : std::string("\n");
        for (const std::string& sub : subfolders(folders, trackFolder_)) {
            const auto count = std::count_if(folders.begin(), folders.end(), [&](const std::string& f) { return within(f, sub); });
            Row r;
            r.text = lastName(sub);
            r.detail = format("%d file%s", static_cast<int>(count), count == 1 ? "" : "s");
            r.active = within(playingFolder, sub);
            r.icon = RowIcon::Folder;
            v.tracks.push_back(std::move(r));
            trackTargets_.push_back({RowTarget::Kind::Folder, -1, sub});
        }
        for (int i = 0; i < trackCount; ++i) {
            const domain::TrackInfo& t = state->tracks[static_cast<size_t>(i)];
            if (t.folder != trackFolder_) continue;
            Row r;
            r.text = t.name;
            if (rec.recording && t.id == rec.path) r.detail = "Recording";
            if (i == pl.trackIndex) {
                r.active = pl.state == domain::PlaybackState::Playing;
                r.detail = pl.state == domain::PlaybackState::Playing ? "Playing" : pl.state == domain::PlaybackState::Finished ? "Finished" : "";
            }
            v.tracks.push_back(std::move(r));
            trackTargets_.push_back({RowTarget::Kind::Item, i, {}});
        }
        v.trackFolderText = trackFolder_.empty() && !v.canOpenFolders ? std::string() : folderTitle("Files", trackFolder_);  // the root needs no title on the device
        v.playerLoop = pl.loop;
        v.recordAvailable = rec.available;
        v.recording = rec.recording;
        v.recordText = rec.recording ? "Stop " + clockText(rec.elapsedMs) : std::string("Record");
        v.trackEditable = loaded && state->tracks[static_cast<size_t>(pl.trackIndex)].recording &&
                          !(rec.recording && rec.path == state->tracks[static_cast<size_t>(pl.trackIndex)].id);
        v.playerPlaying = pl.state == domain::PlaybackState::Playing;
        v.playerButtonText = v.playerPlaying ? "Stop" : "Play";
        v.playerTitle = loaded && pl.state != domain::PlaybackState::Stopped ? state->tracks[static_cast<size_t>(pl.trackIndex)].name
                                                                             : (trackCount > 0 ? "Pick a track" : "No tracks");
        if (pl.state == domain::PlaybackState::Stopped) {
            v.playerTimeText = "";
        } else {
            const uint32_t position = pl.state == domain::PlaybackState::Finished && pl.durationMs > 0 ? pl.durationMs : pl.positionMs;
            v.playerTimeText = clockText(position);
            if (pl.durationMs > 0) v.playerTimeText += std::string(" / ") + (pl.durationExact ? "" : "~") + clockText(pl.durationMs);
            if (pl.durationMs > 0) {
                v.playerProgressPermille = static_cast<int>(std::min<uint64_t>(1000, uint64_t{position} * 1000 / pl.durationMs));
                v.playerSeekable = true;
            }
        }
        // A new card or folder: say where files go
        if (trackCount == 0 && rec.cardMissing) {
            // The card is only mounted at boot
            v.playerControls = false;
            v.playerEmptyTitle = "No microSD card";
            v.playerEmptyText = "Insert a microSD card (FAT32) and restart your JamZero to play audio files and record yourself.";
        } else if (trackCount == 0) {
            v.playerEmptyTitle = "No audio file yet";
            v.playerEmptyText = v.canOpenFolders ? "Drop .mp3 or .wav files into the tracks folder to play along with them, or record yourself."
                                                 : "Copy .mp3 or .wav files into the tracks folder of the microSD card to play along with them, or record yourself.";
        }
        if (!pl.error.empty()) {
            v.playerStatus = pl.error;
            v.playerStatusSeverity = Severity::Error;
        } else if (rec.recording) {
            v.playerStatus = "Recording to " + rec.path + (rec.droppedMs > 0 ? format(", %u ms lost (card too slow)", rec.droppedMs) : std::string());
            v.playerStatusSeverity = rec.droppedMs > 0 ? Severity::Warning : Severity::Error;
        } else if (!rec.error.empty()) {
            v.playerStatus = rec.error;
            v.playerStatusSeverity = Severity::Error;
        } else if (trackCount == 0) {
            v.playerStatus = "Stopped";
            v.playerStatusSeverity = Severity::Neutral;
        } else if (v.playerPlaying && pl.underruns > 0) {
            v.playerStatus = format("Playing, decoder late %llu time%s", static_cast<unsigned long long>(pl.underruns), pl.underruns == 1 ? "" : "s");
            v.playerStatusSeverity = Severity::Warning;
        } else {
            v.playerStatus = pl.state == domain::PlaybackState::Playing ? "Playing" : pl.state == domain::PlaybackState::Finished ? "Finished" : "Stopped";
            v.playerStatusSeverity = pl.state == domain::PlaybackState::Playing ? Severity::Ok : Severity::Neutral;
        }
        if (const domain::StreamState* ts = state->findStream(domain::kTrackStreamId)) {
            v.trackGainDb = ts->gainDb;
            v.trackGainText = gainText(ts->gainDb);
        } else {
            v.trackGainText = gainText(0.0f);
        }
    }

    for (size_t i = 0; i < state->rooms.size(); ++i) {
        const domain::RoomInfo& room = state->rooms[i];
        Row r;
        r.text = room.name;
        r.active = static_cast<int>(i) == state->roomIndex;
        // A named room shows its code too; the active one its connection
        std::string detail = room.localName.empty() ? std::string() : domain::formatRoomCode(room.code);
        if (r.active) detail += (detail.empty() ? "" : "  ") + capitalized(domain::connectionStateName(state->connection));
        r.detail = detail;
        v.rooms.push_back(std::move(r));
    }
    v.roomsEditable = state->roomsEditable;
    v.roomActive = hasRoom;
    if (state->roomsEditable && state->rooms.empty()) {
        // A computer is usually on a network already; the pedal only has its Ethernet socket
        v.roomsEmptyText = v.canOpenFolders ? "Create a room, or join one with its code, to play remotely with a friend."
                                            : "Connect your JamZero to an Ethernet cable and join a room to play remotely with a friend.";
    }
    v.playerName = state->playerName;
    v.screenTurnable = state->screenTurnable;
    v.screenTurned = state->screenTurned;
    v.updateVisible = update.supported;
    if (update.supported) {
        switch (update.state) {
            case UpdateInfo::State::Idle: v.updateText = "Check for updates"; break;
            case UpdateInfo::State::Checking: v.updateText = "Looking for an update..."; break;
            case UpdateInfo::State::UpToDate:
                v.updateText = "Up to date";
                v.updateSeverity = Severity::Ok;
                break;
            case UpdateInfo::State::Available: v.updateText = (update.download ? "Download version " : "Install version ") + update.version; break;
            case UpdateInfo::State::Installing: v.updateText = format("Installing %d%%, do not unplug", update.percent); break;
            case UpdateInfo::State::Installed:
                v.updateText = "Version " + update.version + " is ready: touch to restart";
                v.updateSeverity = Severity::Ok;
                break;
            case UpdateInfo::State::Failed:
                v.updateText = "Not updated: " + update.error;
                v.updateSeverity = Severity::Error;
                break;
        }
    }
    if (hasRoom) {
        const domain::RoomInfo& room = state->rooms[static_cast<size_t>(state->roomIndex)];
        v.roomCode = room.code.empty() ? std::string() : domain::formatRoomCode(room.code);
        v.roomManaged = !room.code.empty() && state->roomsEditable;
        const std::string suffix = v.connectionText.empty() ? std::string() : (v.roomCode.empty() ? ": " : " ") + v.connectionText;
        v.roomStatus = v.roomCode.empty() ? room.name + suffix : "Give this code to the others." + suffix;
    } else {
        v.roomStatus = state->roomsEditable ? (state->rooms.empty() ? "No room yet: create one, or join with a code" : "Not in a room")
                                            : (state->rooms.empty() ? "No rooms configured" : "Not in a room");
    }

    for (const domain::StreamState& st : state->streams) {
        if (st.id == domain::kTrackStreamId || !st.present) continue;
        StreamRow r;
        r.name = st.name;
        r.gainDb = st.gainDb;
        r.muted = st.muted;
        r.remote = st.remote;
        r.gainText = st.muted ? "MUTED" : format("%+.0f dB", static_cast<double>(st.gainDb));
        v.streams.push_back(std::move(r));
    }
    v.mixStatus = v.streams.empty() ? "No remote streams" : format("%zu stream%s", v.streams.size(), v.streams.size() == 1 ? "" : "s");
    v.minStreamGainDb = caps.minVolumeDb;
    v.maxStreamGainDb = caps.maxVolumeDb;

    v.inputGainDb = state->inputGainDb;
    v.minGainDb = caps.minGainDb;
    v.maxGainDb = caps.maxGainDb;
    v.volumeDb = state->volumeDb;
    v.minVolumeDb = caps.minVolumeDb;
    v.maxVolumeDb = caps.maxVolumeDb;
    v.muted = state->muted;

    {
        const domain::TunerState& t = state->tuner;
        v.tunerAvailable = t.available;
        v.tunerVoiced = t.active && t.voiced;
        v.tunerReferenceText = format("A4 = %.0f Hz", static_cast<double>(t.referenceHz));
        if (v.tunerVoiced) {
            const long rounded = std::lround(t.cents);
            v.tunerNote = kNoteNames[std::clamp(t.note, 0, 11)];
            v.tunerOctave = std::to_string(t.octave);
            v.tunerCentsText = rounded == 0 ? std::string("0") : format("%+ld", rounded);
            v.tunerFrequencyText = format("%.1f Hz", static_cast<double>(t.frequencyHz));
            v.tunerCents = t.cents;
            v.tunerInTune = std::fabs(t.cents) <= kInTuneCents;
            v.tunerHint = v.tunerInTune ? "In tune" : t.cents < 0.0f ? "Tune up" : "Tune down";
            v.tunerBubblePermille = static_cast<int>(std::lround(1000.0f + t.cents * kBubblePermillePerCent));
            const float off = std::fabs(t.cents);
            v.tunerSeverity = off <= kInTuneCents ? Severity::Ok : off <= 15.0f ? Severity::Warning : Severity::Error;
        } else {
            v.tunerNote = "--";
            v.tunerHint = "Play a string";
        }
    }

    v.canSelectAudio = backend_.canSelectAudioDevices();
    if (v.canSelectAudio) {
        const AudioSetup now = backend_.audioSetup(false);
        v.audioSummary = !now.running ? std::string("No audio device")
                                      : now.outputOpen + " / " + (now.capture ? now.inputOpen : std::string("no input"));
        audio_.output = now.output;
        audio_.input = now.input;
        audio_.capture = now.capture;
        audio_.inputChannel = now.inputChannel;
        audio_.inputChannelCount = now.inputChannelCount;
        audio_.running = now.running;
        audio_.outputOpen = now.outputOpen;
        audio_.inputOpen = now.inputOpen;
        audio_.sampleRate = now.sampleRate;
        audio_.periodFrames = now.periodFrames;
        v.audioInputTab = audioInputs_;
        const auto defaultName = [](const std::vector<AudioDeviceEntry>& list) {
            for (const auto& d : list) {
                if (d.isDefault) return d.name;
            }
            return std::string();
        };
        if (audioInputs_) {
            Row none;
            none.text = "No input";
            none.detail = "playback only";
            none.active = !audio_.capture;
            v.audioRows.push_back(std::move(none));
            Row def;
            def.text = "System default";
            def.detail = defaultName(audio_.inputs);
            def.active = audio_.capture && audio_.input.empty();
            v.audioRows.push_back(std::move(def));
            for (const auto& d : audio_.inputs) {
                Row r;
                r.text = d.name;
                r.detail = d.isDefault ? "default" : "";
                r.active = audio_.capture && audio_.input == d.name;
                v.audioRows.push_back(std::move(r));
            }
        } else {
            Row def;
            def.text = "System default";
            def.detail = defaultName(audio_.outputs);
            def.active = audio_.output.empty();
            v.audioRows.push_back(std::move(def));
            for (const auto& d : audio_.outputs) {
                Row r;
                r.text = d.name;
                r.detail = d.isDefault ? "default" : "";
                r.active = audio_.output == d.name;
                v.audioRows.push_back(std::move(r));
            }
        }
        const std::string shown = !audioInputs_ ? audio_.outputOpen : audio_.capture ? audio_.inputOpen : std::string("No input");
        v.audioStatus = audio_.running ? format("%s, %u Hz, %u frames", shown.c_str(), audio_.sampleRate, audio_.periodFrames)
                                       : std::string("No audio device is playing");
        v.audioChannelVisible = audioInputs_ && audio_.capture && audio_.inputChannelCount > 1;
        v.audioChannelText = format("Input channel %u of %u", audio_.inputChannel + 1, audio_.inputChannelCount);
    }

    const notices::NoticeList notices = notices::thirdParty();
    if (licenseIndex_ < 0) {
        v.licenseTitle = "Open source licenses";
        for (size_t i = 0; i < notices.count; ++i) {
            Row r;
            r.text = notices.items[i].name;
            r.detail = notices.items[i].license;
            r.icon = RowIcon::File;
            v.licenseRows.push_back(std::move(r));
        }
    } else {
        const notices::Notice& n = notices.items[static_cast<size_t>(licenseIndex_)];
        v.licenseTitle = std::string(n.name) + " (" + n.license + ")";
        v.licenseText = licensePages_.empty() ? std::string(" ") : licensePages_[licensePage_];
        v.licensePageText = format("Page %u of %u", static_cast<unsigned>(licensePage_ + 1), static_cast<unsigned>(std::max<size_t>(licensePages_.size(), 1)));
        v.licensePrev = licensePage_ > 0;
        v.licenseNext = licensePage_ + 1 < licensePages_.size();
    }

    for (const DeviceMode m : kModes) {
        Row r;
        r.text = capitalized(domain::deviceModeName(m));
        r.active = m == state->mode;
        r.enabled = caps.supportsMode(m);
        v.modes.push_back(std::move(r));
    }
    v.info = {{"Firmware", info.firmwareVersion},
              {"Hardware", info.hardware},
              {"Player", state->playerName},
              {"Network", v.networked ? v.connectionText : std::string("No rooms configured")},
              {"Address", info.address.empty() ? std::string("-") : info.address},
              {"Audio", format("%u Hz, %u frames", info.sampleRate, info.blockFrames)}};
    if (!info.mcp.empty()) v.info.push_back({"MCP", info.mcp});
    // Settings is where the cable state is told: the other screens hide the network status while it is out
    if (v.networked && state->connection == ConnectionState::NoLink) v.info[3].second = "Cable unplugged";

    v.message = message_;
    v.messageSeverity = messageSeverity_;

    std::string signature = v.describe();
    if (dirty_ || signature != signature_) {
        signature_ = std::move(signature);
        view_ = std::move(v);
        ++version_;
        dirty_ = false;
    }
}

void UiPresenter::notify(const std::string& text, Severity severity) {
    message_ = text;
    messageSeverity_ = severity;
    messageUntilMs_ = nowMs_ + messageDurationMs_;
}

void UiPresenter::send(const domain::Command& command, const std::function<std::string()>& successText,
                       const std::function<std::string()>& failureText, bool quiet) {
    const CommandStatus status = backend_.submit(command);
    const std::string text = isAccepted(status) ? successText() : std::string();
    switch (status) {
        case CommandStatus::Ok:
            if (quiet) message_.clear();
            else notify(text, Severity::Ok);
            break;
        case CommandStatus::Clamped: notify(text + " (limited)", Severity::Warning); break;
        case CommandStatus::InvalidArgument: notify("Invalid value", Severity::Error); break;
        case CommandStatus::UnknownStream: notify("Unknown stream", Severity::Error); break;
        case CommandStatus::Unsupported: notify("Not supported on this device", Severity::Error); break;
        case CommandStatus::Failed: notify(failureText ? failureText() : std::string("Could not apply, previous setting kept"), Severity::Error); break;
        case CommandStatus::Overloaded: notify("Not enough processing power left for this", Severity::Error); break;
    }
    rebuild();
}

void UiPresenter::openTuner() {
    const auto state = backend_.state();
    if (!state->tuner.available) return;
    if (screen_ == Screen::Tuner) return;
    const CommandStatus status = backend_.submit(domain::Command::setTuner(true));
    if (!isAccepted(status)) {
        notify("Tuner not available", Severity::Error);
        rebuild();
        return;
    }
    screen_ = Screen::Tuner;
    pendingPreset_ = -1;
    saveDialog_ = SaveDialog::None;
    rebuild();
}

void UiPresenter::closeTuner() {
    if (backend_.state()->tuner.active) backend_.submit(domain::Command::setTuner(false));
}

void UiPresenter::showScreen(Screen screen) {
    if (screen == Screen::Tuner) {
        openTuner();
        return;
    }
    // Presets and Mix share the second tab; the mode decides which one exists
    const bool guitarChain = hasGuitarChain(backend_.state()->mode);
    if (screen == Screen::Presets && !guitarChain) screen = Screen::Mix;
    if (screen == Screen::Mix && guitarChain) screen = Screen::Presets;
    if (screen == Screen::Effects && backend_.state()->effects.empty()) return;
    if (screen == Screen::Player && !hasPlayer(*backend_.state())) return;
    if (screen == Screen::Rooms && backend_.state()->rooms.empty() && !backend_.state()->roomsEditable) return;
    if (screen == Screen::Library || screen == Screen::EffectPage || screen == Screen::EffectPicker) return;  // open from the chain
    if (screen == Screen::Audio) {
        openAudioSettings();
        return;
    }
    if (screen == Screen::Licenses) {
        openLicenses();
        return;
    }
    if (screen == screen_) return;
    if (screen_ == Screen::Tuner) closeTuner();
    if (screen == Screen::Player) {
        // The list opens where the loaded track is, and lists the files again at once
        const auto state = backend_.state();
        const int index = state->player.trackIndex;
        trackFolder_ = index >= 0 && index < static_cast<int>(state->tracks.size()) ? state->tracks[static_cast<size_t>(index)].folder : std::string();
        nextRescanMs_ = 0;
    }
    if (screen == Screen::Presets) {
        // The list opens where the active preset is, and lists the files again at once
        const auto state = backend_.state();
        const bool has = state->presetIndex >= 0 && state->presetIndex < static_cast<int>(state->presets.size());
        presetFolder_ = has ? state->presets[static_cast<size_t>(state->presetIndex)].folder : std::string();
        nextRescanMs_ = 0;
    }
    screen_ = screen;
    pendingPreset_ = -1;  // leaving the list abandons an unconfirmed choice
    saveDialog_ = SaveDialog::None;  // so does leaving the Effects screen with a dialog open
    rebuild();
}

void UiPresenter::rescanWhenDue() {
    if (screen_ != Screen::Presets && screen_ != Screen::Library && screen_ != Screen::Player) return;
    // Only where files can be dropped into the folders (a computer). On the pedal nothing else writes the card, and reading its
    // folders held the screen for 0.7 s every two seconds
    if (!backend_.canOpenFolders()) return;
    if (nowMs_ < nextRescanMs_) return;
    nextRescanMs_ = nowMs_ + kRescanPeriodMs;
    backend_.submit(domain::Command::rescanLibrary());  // quiet: nothing to report when nothing changed
}

void UiPresenter::selectPresetRow(int row) {
    if (row < 0 || row >= static_cast<int>(presetTargets_.size())) return;
    const RowTarget target = presetTargets_[static_cast<size_t>(row)];
    if (target.kind == RowTarget::Kind::Back || target.kind == RowTarget::Kind::Folder) {
        presetFolder_ = target.folder;
        pendingPreset_ = -1;
        rebuild();
        return;
    }
    const auto state = backend_.state();
    if (target.index < 0 || target.index >= static_cast<int>(state->presets.size())) return;
    pendingPreset_ = target.index == state->presetIndex ? -1 : target.index;
    pendingPresetId_ = pendingPreset_ >= 0 ? state->presets[static_cast<size_t>(pendingPreset_)].id : std::string();
    rebuild();
}

void UiPresenter::requestPresetDownload() {
    if (!backend_.presetDownload().supported) return;
    if (!backend_.state()->presetsWritable) {
        notify("A microSD card is needed to keep presets", Severity::Error);
    } else {
        saveDialog_ = SaveDialog::PresetCode;
        cloneName_.clear();
    }
    rebuild();
}

void UiPresenter::followPresetDownload() {
    const PresetDownloadInfo download = backend_.presetDownload();
    switch (download.state) {
        case PresetDownloadInfo::State::Idle: return;
        case PresetDownloadInfo::State::Downloading:
            if (!message_.empty()) return;
            dirty_ = true;
            notify("Getting the preset...", Severity::Neutral);
            return;
        case PresetDownloadInfo::State::Failed:
            backend_.takePreset();
            dirty_ = true;
            notify("No preset: " + download.error, Severity::Error);
            return;
        case PresetDownloadInfo::State::Ready: break;
    }
    dirty_ = true;
    const size_t before = backend_.state()->presets.size();
    const CommandStatus status = backend_.submit(domain::Command::importPreset(backend_.takePreset()));
    const auto state = backend_.state();
    const bool added = state->presets.size() > before;
    if (isAccepted(status) && !state->presetModified && state->presetIndex >= 0 && state->presetIndex < static_cast<int>(state->presets.size())) {
        const domain::PresetInfo& preset = state->presets[static_cast<size_t>(state->presetIndex)];
        presetFolder_ = preset.folder;
        notify("Preset: " + preset.name, Severity::Ok);
    } else if (added) {
        // Unsaved edits keep the preset being played: the new one only joins the list
        notify(state->presets.back().name + " added to your presets", Severity::Ok);
    } else if (isAccepted(status)) {
        notify("You already have this preset", Severity::Ok);
    } else if (!state->presetsWritable) notify("A microSD card is needed to keep presets", Severity::Error);
    else if (status == CommandStatus::Unsupported) notify("Presets need the Guitar mode", Severity::Error);
    else notify("This preset does not work with this version of JamZero", Severity::Error);
}

void UiPresenter::openPresetFolder() {
    if (!backend_.openFolder("presets")) notify("Cannot open the folder here", Severity::Error);
    else notify("Drop preset files into the presets folder", Severity::Neutral);
    rebuild();
}

void UiPresenter::openTrackFolder() {
    // The top folder on screen (recordings for instance), tracks from the root
    const std::string top = trackFolder_.empty() ? "tracks" : trackFolder_.substr(0, trackFolder_.find('/'));
    if (!backend_.openFolder(top)) notify("Cannot open the folder here", Severity::Error);
    else notify("Drop .mp3 or .wav files into the tracks folder", Severity::Neutral);
    rebuild();
}

void UiPresenter::openLibrary(LibraryKind kind) {
    const auto state = backend_.state();
    if (kind == LibraryKind::None || state->effects.empty()) return;
    libraryKind_ = kind;
    // Opens where the file in use is
    const std::string& current = kind == LibraryKind::Model ? state->modelPath : state->cabinetPath;
    libraryFolder_.clear();
    for (const auto& item : kind == LibraryKind::Model ? state->models : state->cabinets) {
        if (item.path == current) libraryFolder_ = item.folder;
    }
    screen_ = Screen::Library;
    saveDialog_ = SaveDialog::None;
    nextRescanMs_ = 0;
    rescanWhenDue();
    rebuild();
}

void UiPresenter::selectLibraryRow(int row) {
    if (screen_ != Screen::Library || row < 0 || row >= static_cast<int>(libraryTargets_.size())) return;
    const RowTarget target = libraryTargets_[static_cast<size_t>(row)];
    if (target.kind == RowTarget::Kind::Back) {
        if (libraryFolder_.empty()) {
            closeLibrary();
            return;
        }
        libraryFolder_ = target.folder;
        rebuild();
        return;
    }
    if (target.kind == RowTarget::Kind::Folder) {
        libraryFolder_ = target.folder;
        rebuild();
        return;
    }
    const auto state = backend_.state();
    const bool model = libraryKind_ == LibraryKind::Model;
    const std::vector<domain::LibraryItem>& items = model ? state->models : state->cabinets;
    if (target.index >= static_cast<int>(items.size())) return;
    const std::string path = target.index < 0 ? std::string() : items[static_cast<size_t>(target.index)].path;
    const std::string name = target.index < 0 ? std::string("None") : items[static_cast<size_t>(target.index)].name;
    const std::string what = model ? "Amp model" : "Cabinet";
    if (path == (model ? state->modelPath : state->cabinetPath)) {
        closeLibrary();
        return;
    }
    const domain::CommandStatus status = backend_.submit(model ? domain::Command::setModel(path) : domain::Command::setCabinet(path));
    if (isAccepted(status)) {
        notify(what + ": " + name, Severity::Ok);
        screen_ = pageEffect_ >= 0 ? Screen::EffectPage : Screen::Effects;
    } else {
        notify(status == CommandStatus::Failed ? "Cannot load " + name : std::string("Not supported on this device"), Severity::Error);
    }
    rebuild();
}

void UiPresenter::closeLibrary() {
    if (screen_ != Screen::Library) return;
    screen_ = pageEffect_ >= 0 ? Screen::EffectPage : Screen::Effects;
    rebuild();
}

void UiPresenter::openLibraryFolder() {
    const bool model = libraryKind_ == LibraryKind::Model;
    if (!backend_.openFolder(model ? "models" : "impulses")) notify("Cannot open the folder here", Severity::Error);
    else notify(model ? "Drop .nam or .json files into the models folder" : "Drop .wav files into the impulses folder", Severity::Neutral);
    rebuild();
}

void UiPresenter::confirmPreset() {
    if (pendingPreset_ < 0) return;
    const auto state = backend_.state();
    if (pendingPreset_ >= static_cast<int>(state->presets.size())) {
        pendingPreset_ = -1;
        rebuild();
        return;
    }
    const std::string name = state->presets[static_cast<size_t>(pendingPreset_)].name;
    const int row = pendingPreset_;
    pendingPreset_ = -1;
    send(domain::Command::selectPreset(row), [&] { return "Preset: " + name; });
}

void UiPresenter::joinRoom(int row) {
    const auto state = backend_.state();
    if (row < 0 || row >= static_cast<int>(state->rooms.size()) || row == state->roomIndex) return;
    send(domain::Command::selectRoom(row), [&] { return "Room: " + state->rooms[static_cast<size_t>(row)].name; });
}

void UiPresenter::createRoom() {
    const auto state = backend_.state();
    if (!state->roomsEditable) return;
    send(domain::Command::createRoom(), [&] {
        const auto now = backend_.state();
        const bool in = now->roomIndex >= 0 && now->roomIndex < static_cast<int>(now->rooms.size());
        return in ? "Room " + domain::formatRoomCode(now->rooms[static_cast<size_t>(now->roomIndex)].code) + " created" : std::string("Room created");
    });
}

void UiPresenter::requestJoinRoom() {
    if (!backend_.state()->roomsEditable) return;
    saveDialog_ = SaveDialog::RoomCode;
    cloneName_.clear();
    rebuild();
}

void UiPresenter::leaveRoom() {
    const auto state = backend_.state();
    if (!state->roomsEditable || state->roomIndex < 0) return;
    send(domain::Command::leaveRoom(), [] { return std::string("Left the room"); });
}

void UiPresenter::requestRoomRename() {
    const auto state = backend_.state();
    if (!state->roomsEditable || state->roomIndex < 0 || state->roomIndex >= static_cast<int>(state->rooms.size())) return;
    const domain::RoomInfo& room = state->rooms[static_cast<size_t>(state->roomIndex)];
    if (room.code.empty()) return;
    saveDialog_ = SaveDialog::RoomName;
    dialogRoom_ = room.id;
    cloneName_ = room.localName;
    rebuild();
}

void UiPresenter::requestRoomForget() {
    const auto state = backend_.state();
    if (!state->roomsEditable || state->roomIndex < 0 || state->roomIndex >= static_cast<int>(state->rooms.size())) return;
    const domain::RoomInfo& room = state->rooms[static_cast<size_t>(state->roomIndex)];
    if (room.code.empty()) return;
    saveDialog_ = SaveDialog::ConfirmForget;
    dialogRoom_ = room.id;
    rebuild();
}

void UiPresenter::requestPlayerName() {
    const auto state = backend_.state();
    if (!state->roomsEditable) return;
    saveDialog_ = SaveDialog::PlayerName;
    cloneName_ = state->playerName;
    rebuild();
}

void UiPresenter::toggleScreenTurned() {
    const auto state = backend_.state();
    if (!state->screenTurnable) return;
    const bool turned = !state->screenTurned;
    send(domain::Command::setScreenTurned(turned), [&] { return std::string(turned ? "Screen turned upside down" : "Screen the normal way up"); });
}

void UiPresenter::touchUpdate() {
    const UpdateInfo update = backend_.updateInfo();
    if (!update.supported) return;
    switch (update.state) {
        case UpdateInfo::State::Idle:
        case UpdateInfo::State::UpToDate:
        case UpdateInfo::State::Failed:
            if (!backend_.checkForUpdate()) notify("Cannot look for an update now", Severity::Error);
            break;
        case UpdateInfo::State::Available:
            // A computer's app: the browser downloads it, nothing here stops
            if (update.download) {
                if (backend_.installUpdate()) notify("The browser downloads version " + update.version, Severity::Ok);
                else notify("Cannot open the browser", Severity::Error);
            } else if (backend_.state()->recorder.recording) notify("Stop the recording first", Severity::Error);
            else saveDialog_ = SaveDialog::ConfirmUpdate;
            break;
        case UpdateInfo::State::Installed:
            if (backend_.state()->recorder.recording) notify("Stop the recording first", Severity::Error);
            else backend_.restart();
            break;
        case UpdateInfo::State::Checking:
        case UpdateInfo::State::Installing: return;
    }
    rebuild();
}

void UiPresenter::setVolumeDb(float db) {
    const float rounded = std::round(db);
    if (rounded == backend_.state()->volumeDb) return;
    // The message states what the device ended up with, which differs from the request when it was limited
    send(domain::Command::setVolume(rounded), [&] { return "Volume " + volumeText(backend_.state()->volumeDb, false); }, nullptr, true);
}

void UiPresenter::setInputGainDb(float db) {
    const float rounded = std::round(db);
    if (rounded == backend_.state()->inputGainDb) return;
    send(domain::Command::setGain(rounded), [&] { return "Input gain " + gainText(backend_.state()->inputGainDb); }, nullptr, true);
}

void UiPresenter::setMuted(bool muted) {
    if (muted == backend_.state()->muted) return;
    send(domain::Command::setMute(muted), [&] { return std::string(muted ? "Muted" : "Unmuted"); });
}

void UiPresenter::setStreamGainDb(int row, float db) {
    const auto state = backend_.state();
    const domain::StreamState* found = mixStream(*state, row);
    if (!found) return;
    const float rounded = std::round(db);
    if (rounded == found->gainDb) return;
    const std::string name = found->name;
    const domain::StreamId id = found->id;
    send(domain::Command::setStreamGain(id, rounded), [&] {
        const domain::StreamState* now = backend_.state()->findStream(id);
        return name + " " + gainText(now ? now->gainDb : rounded);
    }, nullptr, true);
}

void UiPresenter::setStreamMuted(int row, bool muted) {
    const auto state = backend_.state();
    const domain::StreamState* found = mixStream(*state, row);
    if (!found || muted == found->muted) return;
    const std::string name = found->name;
    send(domain::Command::setStreamMute(found->id, muted), [&] { return name + (muted ? " muted" : " unmuted"); });
}

void UiPresenter::toggleStreamMute(int row) {
    const auto state = backend_.state();
    const domain::StreamState* found = mixStream(*state, row);
    if (!found) return;
    setStreamMuted(row, !found->muted);
}

void UiPresenter::playTrackRow(int row) {
    if (trackTargets_.empty()) rebuild();  // rows are known once the view was built
    if (row < 0 || row >= static_cast<int>(trackTargets_.size())) return;
    const RowTarget target = trackTargets_[static_cast<size_t>(row)];
    if (target.kind == RowTarget::Kind::Back || target.kind == RowTarget::Kind::Folder) {
        trackFolder_ = target.folder;
        rebuild();
        return;
    }
    const auto state = backend_.state();
    if (target.index < 0 || target.index >= static_cast<int>(state->tracks.size())) return;
    const int index = target.index;
    const std::string name = state->tracks[static_cast<size_t>(index)].name;
    send(domain::Command::playTrack(index), [&] { return "Playing " + name; },
         [&] {
             const std::string& why = backend_.state()->player.error;
             return why.empty() ? std::string("Cannot play ") + name : why;
         });
}

void UiPresenter::stopTrack() {
    if (backend_.state()->player.state != domain::PlaybackState::Playing) return;
    send(domain::Command::stopTrack(), [] { return std::string("Stopped"); });
}

void UiPresenter::seekTrackPermille(int permille) {
    const auto state = backend_.state();
    const domain::PlayerState& pl = state->player;
    if (pl.state == domain::PlaybackState::Stopped || pl.durationMs == 0) return;
    const uint32_t target = static_cast<uint32_t>(uint64_t{pl.durationMs} * static_cast<uint32_t>(std::clamp(permille, 0, 1000)) / 1000);
    send(domain::Command::seekTrack(static_cast<int32_t>(target)), [&] { return "Jumped to " + clockText(target); },
         [&] {
             const std::string& why = backend_.state()->player.error;
             return why.empty() ? std::string("Cannot jump in this track") : why;
         });
}

void UiPresenter::togglePlayback() {
    const auto state = backend_.state();
    if (state->tracks.empty()) return;
    if (state->player.state == domain::PlaybackState::Playing) {
        stopTrack();
        return;
    }
    // Plays again the last track, else the first file of the folder on screen
    int index = state->player.trackIndex;
    if (index < 0 || index >= static_cast<int>(state->tracks.size())) {
        index = -1;
        for (const RowTarget& t : trackTargets_) {
            if (t.kind == RowTarget::Kind::Item && index < 0) index = t.index;
        }
    }
    if (index < 0) return;
    const std::string name = state->tracks[static_cast<size_t>(index)].name;
    send(domain::Command::playTrack(index), [&] { return "Playing " + name; },
         [&] {
             const std::string& why = backend_.state()->player.error;
             return why.empty() ? std::string("Cannot play ") + name : why;
         });
}

void UiPresenter::toggleLoop() {
    const bool loop = !backend_.state()->player.loop;
    send(domain::Command::setTrackLoop(loop), [&] { return std::string(loop ? "Loop on" : "Loop off"); });
}

void UiPresenter::toggleRecording() {
    const auto state = backend_.state();
    if (!state->recorder.available) return;
    const bool start = !state->recorder.recording;
    send(domain::Command::record(start), [&] {
             const auto now = backend_.state();
             return start ? "Recording to " + now->recorder.path : "Saved " + now->recorder.path;
         },
         [&] {
             const std::string& why = backend_.state()->recorder.error;
             return why.empty() ? std::string(start ? "Cannot record" : "Cannot finish the recording") : why;
         });
}

void UiPresenter::requestTrackRename() {
    const auto state = backend_.state();
    const int index = state->player.trackIndex;
    if (index < 0 || index >= static_cast<int>(state->tracks.size()) || !state->tracks[static_cast<size_t>(index)].recording) return;
    saveDialog_ = SaveDialog::RenameTrack;
    dialogTrack_ = state->tracks[static_cast<size_t>(index)].id;
    cloneName_ = state->tracks[static_cast<size_t>(index)].name;
    rebuild();
}

void UiPresenter::requestTrackDelete() {
    const auto state = backend_.state();
    const int index = state->player.trackIndex;
    if (index < 0 || index >= static_cast<int>(state->tracks.size()) || !state->tracks[static_cast<size_t>(index)].recording) return;
    saveDialog_ = SaveDialog::ConfirmDelete;
    dialogTrack_ = state->tracks[static_cast<size_t>(index)].id;
    rebuild();
}

void UiPresenter::setTrackGainDb(float db) {
    const auto state = backend_.state();
    const domain::StreamState* found = state->findStream(domain::kTrackStreamId);
    if (!found) return;
    const float rounded = std::round(db);
    if (rounded == found->gainDb) return;
    send(domain::Command::setStreamGain(domain::kTrackStreamId, rounded), [&] {
        const domain::StreamState* now = backend_.state()->findStream(domain::kTrackStreamId);
        return "Track level " + gainText(now ? now->gainDb : rounded);
    }, nullptr, true);
}

void UiPresenter::setEffectEnabled(int effect, bool enabled) {
    const auto state = backend_.state();
    if (effect < 0 || effect >= static_cast<int>(state->effects.size())) return;
    const domain::EffectState& e = state->effects[static_cast<size_t>(effect)];
    if (!e.toggleable || e.enabled == enabled) return;
    const std::string name = e.name;
    send(domain::Command::setEffectEnabled(effect, enabled), [&] { return name + (enabled ? " on" : " off"); });
}

void UiPresenter::toggleEffect(int effect) {
    const auto state = backend_.state();
    if (effect < 0 || effect >= static_cast<int>(state->effects.size())) return;
    setEffectEnabled(effect, !state->effects[static_cast<size_t>(effect)].enabled);
}

void UiPresenter::setEffectParam(int effect, int param, float value) {
    const auto state = backend_.state();
    if (effect < 0 || effect >= static_cast<int>(state->effects.size())) return;
    const domain::EffectState& e = state->effects[static_cast<size_t>(effect)];
    if (param < 0 || param >= static_cast<int>(e.params.size())) return;
    const domain::EffectParamState& p = e.params[static_cast<size_t>(param)];
    if (!std::isfinite(value)) return;
    const float snapped = p.step > 0.0f ? p.min + std::round((value - p.min) / p.step) * p.step : value;
    const float target = std::clamp(snapped, p.min, p.max);
    if (target == p.value) return;
    // A time set by hand takes over from the note
    const int note = noteOf(e, param);
    if (note >= 0 && e.params[static_cast<size_t>(note)].value > 0.0f) send(domain::Command::setEffectParam(effect, note, 0.0f), [&] { return e.name + " note off"; });
    const std::string label = e.name + " " + p.name;
    send(domain::Command::setEffectParam(effect, param, target), [&] {
        const auto now = backend_.state();
        return label + " " + paramText(now->effects[static_cast<size_t>(effect)].params[static_cast<size_t>(param)]);
    }, nullptr, true);
}

void UiPresenter::tapTempo(int effect) {
    constexpr uint64_t kShortestMs = 150, kLongestMs = 2000;
    constexpr size_t kMostTaps = 8;
    const auto state = backend_.state();
    if (effect < 0 || effect >= static_cast<int>(state->effects.size())) return;
    const domain::EffectState& e = state->effects[static_cast<size_t>(effect)];
    const int tempo = findParam(e, "tempo");
    if (tempo < 0) return;
    if (!taps_.empty()) {
        const uint64_t gap = nowMs_ - taps_.back();
        if (gap < kShortestMs) return;  // a bounce
        // A pause, or a beat far from the others: another tempo begins
        if (gap > kLongestMs) {
            taps_.clear();
        } else if (taps_.size() > 1) {
            const double mean = static_cast<double>(taps_.back() - taps_.front()) / static_cast<double>(taps_.size() - 1);
            if (std::fabs(static_cast<double>(gap) - mean) > 0.25 * mean) taps_.assign(1, taps_.back());
        }
    }
    taps_.push_back(nowMs_);
    if (taps_.size() > kMostTaps) taps_.erase(taps_.begin());
    if (taps_.size() < 2) return;
    const double beat = static_cast<double>(taps_.back() - taps_.front()) / static_cast<double>(taps_.size() - 1);
    constexpr float kQuarter = 3.0f;  // index of 1/4 in the notes of the delays
    if (const int time = std::max(findParam(e, "time_ms"), findParam(e, "time_1_ms")); time >= 0) {
        const int note = noteOf(e, time), second = findParam(e, "note_2");
        const bool off = note >= 0 && e.params[static_cast<size_t>(note)].value == 0.0f && (second < 0 || e.params[static_cast<size_t>(second)].value == 0.0f);
        if (off) send(domain::Command::setEffectParam(effect, note, kQuarter), [&] { return e.name + " note 1/4"; });
    }
    setEffectParam(effect, tempo, static_cast<float>(60000.0 / beat));
}

void UiPresenter::toggleEffectDetails(int effect) {
    const auto state = backend_.state();
    if (effect < 0 || effect >= static_cast<int>(state->effects.size())) return;
    const domain::EffectState& e = state->effects[static_cast<size_t>(effect)];
    if (e.mainParams <= 0 || static_cast<size_t>(e.mainParams) >= e.params.size()) return;
    if (openEffects_.erase(e.id) == 0) openEffects_.insert(e.id);
    dirty_ = true;
    rebuild();
}

void UiPresenter::setEffectType(int effect, int typeIndex) {
    const auto state = backend_.state();
    if (effect < 0 || effect >= static_cast<int>(state->effects.size())) return;
    const domain::EffectState& e = state->effects[static_cast<size_t>(effect)];
    if (!e.slot || typeIndex < -1 || typeIndex >= static_cast<int>(state->effectTypes.size())) return;
    if (typeIndex < 0 && e.type.empty()) return;  // nothing to remove
    const std::string id = typeIndex < 0 ? std::string() : state->effectTypes[static_cast<size_t>(typeIndex)].id;
    if (id == e.type) return;
    const std::string what = typeIndex < 0 ? e.name + " removed" : state->effectTypes[static_cast<size_t>(typeIndex)].name + (e.type.empty() ? " added" : " selected");
    send(domain::Command::setEffectType(effect, id), [what] { return what; });
}

void UiPresenter::openAudioSettings() {
    if (!backend_.canSelectAudioDevices()) return;
    if (screen_ == Screen::Tuner) closeTuner();
    audio_ = backend_.audioSetup(true);
    screen_ = Screen::Audio;
    saveDialog_ = SaveDialog::None;
    rebuild();
}

void UiPresenter::showAudioInputs(bool inputs) {
    if (audioInputs_ == inputs) return;
    audioInputs_ = inputs;
    rebuild();
}

void UiPresenter::applyAudio(const AudioSelection& selection, const std::string& what) {
    std::string error;
    if (backend_.selectAudioDevices(selection, &error)) {
        notify(what, Severity::Ok);
    } else {
        notify(error.empty() ? std::string("Cannot open that device") : error, Severity::Error);
    }
    rebuild();
}

void UiPresenter::selectAudioRow(int row) {
    if (screen_ != Screen::Audio || row < 0) return;
    AudioSelection next{audio_.output, audio_.input, audio_.capture, audio_.inputChannel};
    std::string what;
    if (audioInputs_) {
        if (row == 0) {
            next.capture = false;
            what = "No input";
        } else if (row == 1) {
            next.capture = true;
            next.input.clear();
            what = "Input: system default";
        } else if (static_cast<size_t>(row - 2) < audio_.inputs.size()) {
            next.capture = true;
            next.input = audio_.inputs[static_cast<size_t>(row - 2)].name;
            what = "Input: " + next.input;
        } else {
            return;
        }
        if (next.input != audio_.input || !audio_.capture) next.inputChannel = 0;  // another device: its first channel
    } else {
        if (row == 0) {
            next.output.clear();
            what = "Output: system default";
        } else if (static_cast<size_t>(row - 1) < audio_.outputs.size()) {
            next.output = audio_.outputs[static_cast<size_t>(row - 1)].name;
            what = "Output: " + next.output;
        } else {
            return;
        }
    }
    if (next.output == audio_.output && next.input == audio_.input && next.capture == audio_.capture && next.inputChannel == audio_.inputChannel) return;
    applyAudio(next, what);
}

void UiPresenter::stepInputChannel(int delta) {
    if (screen_ != Screen::Audio || !audio_.capture || audio_.inputChannelCount == 0) return;
    const int target = std::clamp(static_cast<int>(audio_.inputChannel) + delta, 0, static_cast<int>(audio_.inputChannelCount) - 1);
    if (target == static_cast<int>(audio_.inputChannel)) return;
    applyAudio(AudioSelection{audio_.output, audio_.input, true, static_cast<uint32_t>(target)}, format("Input channel %d", target + 1));
}

void UiPresenter::openLicenses() {
    if (screen_ == Screen::Tuner) closeTuner();
    screen_ = Screen::Licenses;
    licenseIndex_ = -1;
    licensePages_.clear();
    saveDialog_ = SaveDialog::None;
    rebuild();
}

void UiPresenter::selectLicenseRow(int row) {
    const notices::NoticeList notices = notices::thirdParty();
    if (screen_ != Screen::Licenses || licenseIndex_ >= 0 || row < 0 || static_cast<size_t>(row) >= notices.count) return;
    licenseIndex_ = row;
    licensePage_ = 0;
    licensePages_ = licensePages(notices.items[static_cast<size_t>(row)].text, kLicensePageChars);
    rebuild();
}

void UiPresenter::stepLicensePage(int delta) {
    if (screen_ != Screen::Licenses || licenseIndex_ < 0 || licensePages_.empty()) return;
    const int target = std::clamp(static_cast<int>(licensePage_) + delta, 0, static_cast<int>(licensePages_.size()) - 1);
    if (target == static_cast<int>(licensePage_)) return;
    licensePage_ = static_cast<size_t>(target);
    rebuild();
}

void UiPresenter::closeLicenses() {
    if (screen_ != Screen::Licenses) return;
    if (licenseIndex_ >= 0) {
        licenseIndex_ = -1;
        licensePages_.clear();
    } else {
        screen_ = Screen::Settings;
    }
    rebuild();
}

std::vector<std::string> licensePages(const char* text, size_t pageChars) {
    // Printable ASCII: the panel's fonts have nothing else
    std::string plain;
    for (const char* p = text; *p != '\0';) {
        const auto c = static_cast<unsigned char>(*p);
        if (c == '\r') {
            ++p;
        } else if (c == '\t') {
            plain += "    ";
            ++p;
        } else if (c == '\n' || (c >= 0x20 && c < 0x7F)) {
            plain += static_cast<char>(c);
            ++p;
        } else if (c < 0x80) {
            ++p;  // other control characters
        } else {
            // One UTF-8 sequence: its length from the lead byte
            const size_t length = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
            const std::string_view seq(p, std::min(length, std::char_traits<char>::length(p)));
            if (seq == "\xC2\xA9") plain += "(c)";
            else if (seq == "\xC2\xAE") plain += "(R)";
            else if (seq == "\xE2\x80\x9C" || seq == "\xE2\x80\x9D") plain += '"';
            else if (seq == "\xE2\x80\x98" || seq == "\xE2\x80\x99") plain += '\'';
            else if (seq == "\xE2\x80\x93" || seq == "\xE2\x80\x94") plain += '-';
            else if (seq == "\xC2\xA0") plain += ' ';
            else plain += '?';
            p += seq.size();
        }
    }
    std::vector<std::string> pages;
    size_t at = 0;
    while (at < plain.size()) {
        size_t end = std::min(plain.size(), at + pageChars);
        if (end < plain.size()) {
            const size_t cut = plain.rfind('\n', end);
            if (cut != std::string::npos && cut > at) end = cut + 1;
        }
        pages.push_back(plain.substr(at, end - at));
        at = end;
    }
    return pages;
}

void UiPresenter::closeAudioSettings() {
    if (screen_ != Screen::Audio) return;
    screen_ = Screen::Settings;
    rebuild();
}

std::vector<std::string> UiPresenter::categories(const domain::DeviceState& state) const {
    std::vector<std::string> out;
    for (const auto& t : state.effectTypes) {
        if (std::find(out.begin(), out.end(), t.category) == out.end()) out.push_back(t.category);
    }
    return out;
}

void UiPresenter::setSideBySide(bool on) {
    if (on == sideBySide_) return;
    sideBySide_ = on;
    rebuild();
}

void UiPresenter::openEffectBlock(int effect) {
    const auto state = backend_.state();
    if (effect < 0 || effect >= static_cast<int>(state->effects.size())) return;
    moveEffect_ = -1;
    const domain::EffectState& e = state->effects[static_cast<size_t>(effect)];
    if (e.slot && e.type.empty()) {
        pickerEffect_ = effect;
        pickerCategory_ = -1;
        pageEffect_ = -1;
        screen_ = Screen::EffectPicker;
    } else {
        pageEffect_ = effect;
        screen_ = Screen::EffectPage;
    }
    rebuild();
}

void UiPresenter::holdEffectBlock(int effect) {
    const auto state = backend_.state();
    // Side by side the chain is also there with a page, the picker or the library under it
    const bool chainShown = screen_ == Screen::Effects ||
                            (sideBySide_ && (screen_ == Screen::EffectPage || screen_ == Screen::EffectPicker || screen_ == Screen::Library));
    if (!chainShown || effect < 0 || effect >= static_cast<int>(state->effects.size())) return;
    if (!isStage(state->effects[static_cast<size_t>(effect)])) return;  // only the free stages move
    screen_ = Screen::Effects;
    moveEffect_ = effect;
    rebuild();
}

void UiPresenter::moveHeldEffect(int delta) {
    const auto state = backend_.state();
    if (moveEffect_ < 0 || moveEffect_ >= static_cast<int>(state->effects.size()) || (delta != 1 && delta != -1)) return;
    const domain::EffectState& e = state->effects[static_cast<size_t>(moveEffect_)];
    // Where the stage will be: one place over in its zone, or across the amp at the edge
    domain::EffectZone zone = e.zone;
    int position = e.position + delta;
    const int pre = stageCount(*state, domain::EffectZone::BeforeAmp);
    if (zone == domain::EffectZone::BeforeAmp && position >= pre) zone = domain::EffectZone::AfterAmp, position = 0;
    else if (zone == domain::EffectZone::AfterAmp && position < 0) zone = domain::EffectZone::BeforeAmp, position = pre;
    const std::string name = e.name;
    const CommandStatus status = backend_.submit(domain::Command::moveEffect(moveEffect_, delta));
    if (isAccepted(status)) {
        moveEffect_ = stageRow(*backend_.state(), zone, position);
    } else {
        notify(name + " cannot move further", Severity::Warning);
    }
    rebuild();
}

void UiPresenter::endMove() {
    if (moveEffect_ >= 0) lastPage_ = moveEffect_;  // side by side, the page of the stage that moved
    moveEffect_ = -1;
    rebuild();
}

void UiPresenter::addStep(int effect) {
    const auto state = backend_.state();
    if (effect < 0 || effect >= static_cast<int>(state->effects.size())) return;
    const domain::EffectState& e = state->effects[static_cast<size_t>(effect)];
    if (e.stepCountParam < 0) return;
    const auto& count = e.params[static_cast<size_t>(e.stepCountParam)];
    setEffectParam(effect, e.stepCountParam, count.value + count.step);
}

void UiPresenter::removeStep(int effect) {
    const auto state = backend_.state();
    if (effect < 0 || effect >= static_cast<int>(state->effects.size())) return;
    const domain::EffectState& e = state->effects[static_cast<size_t>(effect)];
    if (e.stepCountParam < 0) return;
    const auto& count = e.params[static_cast<size_t>(e.stepCountParam)];
    setEffectParam(effect, e.stepCountParam, count.value - count.step);
}

void UiPresenter::closeEffectPage() {
    if (screen_ != Screen::EffectPage) return;
    screen_ = Screen::Effects;
    pageEffect_ = -1;
    rebuild();
}

void UiPresenter::removePageEffect() {
    const auto state = backend_.state();
    if (screen_ != Screen::EffectPage || pageEffect_ < 0 || !isStage(state->effects[static_cast<size_t>(pageEffect_)])) return;
    const int effect = pageEffect_;
    const std::string name = state->effects[static_cast<size_t>(effect)].name;
    screen_ = Screen::Effects;
    pageEffect_ = lastPage_ = -1;
    send(domain::Command::setEffectType(effect, std::string()), [name] { return name + " removed"; });
}

void UiPresenter::openTypePicker() {
    const auto state = backend_.state();
    if (screen_ != Screen::EffectPage || pageEffect_ < 0 || !isStage(state->effects[static_cast<size_t>(pageEffect_)])) return;
    pickerEffect_ = pageEffect_;
    // Opens on the category of the effect it replaces
    const auto* current = typeOf(*state, state->effects[static_cast<size_t>(pageEffect_)].type);
    const std::vector<std::string> cats = categories(*state);
    pickerCategory_ = -1;
    for (size_t c = 0; current && c < cats.size(); ++c) {
        if (cats[c] == current->category) pickerCategory_ = static_cast<int>(c);
    }
    screen_ = Screen::EffectPicker;
    rebuild();
}

void UiPresenter::pickCategory(int index) {
    if (screen_ != Screen::EffectPicker || index < 0 || index >= static_cast<int>(categories(*backend_.state()).size())) return;
    pickerCategory_ = index;
    rebuild();
}

void UiPresenter::pickModel(int index) {
    const auto state = backend_.state();
    if (screen_ != Screen::EffectPicker || pickerEffect_ < 0 || pickerCategory_ < 0) return;
    const std::vector<std::string> cats = categories(*state);
    if (static_cast<size_t>(pickerCategory_) >= cats.size()) return;
    const domain::EffectTypeInfo* chosen = nullptr;
    int n = 0;
    for (const auto& t : state->effectTypes) {
        if (t.category != cats[static_cast<size_t>(pickerCategory_)]) continue;
        if (n++ == index) chosen = &t;
    }
    if (!chosen) return;
    const int effect = pickerEffect_;
    const std::string id = chosen->id, name = chosen->name;
    const bool adding = state->effects[static_cast<size_t>(effect)].type.empty();
    if (state->effects[static_cast<size_t>(effect)].type == id) {
        closePicker();
        return;
    }
    const CommandStatus status = backend_.submit(domain::Command::setEffectType(effect, id));
    if (isAccepted(status)) {
        // The new stage takes the place of the "add" row (or of the stage it replaces): its page opens there
        notify(name + (adding ? " added" : " selected"), Severity::Ok);
        pickerEffect_ = -1;
        pageEffect_ = effect;
        screen_ = Screen::EffectPage;
    } else {
        notify(status == CommandStatus::Unsupported  ? std::string("No room for another effect here")
               : status == CommandStatus::Overloaded ? "Not enough processing power for " + name
                                                     : std::string("Could not apply, previous setting kept"),
               Severity::Error);
    }
    rebuild();
}

void UiPresenter::closePicker() {
    if (screen_ != Screen::EffectPicker) return;
    const auto state = backend_.state();
    const bool replacing = pickerEffect_ >= 0 && isStage(state->effects[static_cast<size_t>(pickerEffect_)]);
    screen_ = replacing ? Screen::EffectPage : Screen::Effects;
    if (replacing) pageEffect_ = pickerEffect_;
    pickerEffect_ = -1;
    rebuild();
}

void UiPresenter::revertPreset() {
    const auto state = backend_.state();
    if (!state->presetModified || state->presetIndex < 0) return;
    saveDialog_ = SaveDialog::None;
    send(domain::Command::selectPreset(state->presetIndex), [] { return std::string("Changes dropped"); });
}

void UiPresenter::requestOverwrite() {
    const auto state = backend_.state();
    if (!state->presetModified || state->presetIndex < 0) return;
    if (!state->presetsWritable) {
        notify("The card is read-only", Severity::Error);
        rebuild();
        return;
    }
    // A factory preset is never written over: its edit is saved as a copy
    if (static_cast<size_t>(state->presetIndex) < state->presets.size() && state->presets[static_cast<size_t>(state->presetIndex)].factory) {
        requestClone();
        return;
    }
    saveDialog_ = SaveDialog::ConfirmOverwrite;
    dialogPreset_ = state->presetIndex;
    rebuild();
}

void UiPresenter::requestClone() {
    const auto state = backend_.state();
    if (state->presetIndex < 0 || state->presetIndex >= static_cast<int>(state->presets.size())) return;
    if (!state->presetsWritable) {
        notify("The card is read-only", Severity::Error);
        rebuild();
        return;
    }
    saveDialog_ = SaveDialog::CloneName;
    dialogPreset_ = state->presetIndex;
    // Proposes the next free numbered name, so a quick save needs no typing
    cloneName_ = domain::nextNumberedName(state->presets[static_cast<size_t>(state->presetIndex)].name, [&](const std::string& candidate) {
        for (const auto& p : state->presets) {
            if (p.name == candidate) return true;
        }
        return false;
    });
    rebuild();
}

void UiPresenter::setCloneName(const std::string& text) {
    if (!textDialog(saveDialog_) || text == cloneName_) return;
    cloneName_ = text;
    rebuild();
}

void UiPresenter::confirmSave() {
    const SaveDialog dialog = saveDialog_;
    if (dialog == SaveDialog::None) return;
    if (dialog == SaveDialog::ConfirmUpdate) {
        saveDialog_ = SaveDialog::None;
        if (!backend_.installUpdate()) notify("Cannot install the update now", Severity::Error);
        rebuild();
        return;
    }
    if (dialog == SaveDialog::PresetCode) {
        std::string code;
        if (!domain::normalizePresetCode(cloneName_, code)) return;
        saveDialog_ = SaveDialog::None;
        if (backend_.downloadPreset(code)) notify("Getting the preset...", Severity::Neutral);
        else notify("Cannot get a preset now", Severity::Error);
        rebuild();
        return;
    }
    std::string name;
    if (dialog == SaveDialog::CloneName && !domain::normalizePresetName(cloneName_, name)) return;  // the button is disabled too
    if (dialog == SaveDialog::RenameTrack && !validTrackName(cloneName_)) return;
    std::string text;
    if (dialog == SaveDialog::PlayerName && !domain::normalizePlayerName(cloneName_, text)) return;
    if (dialog == SaveDialog::RoomCode && !domain::normalizeRoomCode(cloneName_, text)) return;
    if (dialog == SaveDialog::RoomName && !domain::normalizeRoomName(cloneName_, text)) return;
    saveDialog_ = SaveDialog::None;
    const auto state = backend_.state();
    if (dialog == SaveDialog::PlayerName) {
        send(domain::Command::setPlayerName(text), [&] { return "Player name: " + text; });
        return;
    }
    if (dialog == SaveDialog::RoomCode) {
        send(domain::Command::joinRoom(text), [&] { return "Joined room " + domain::formatRoomCode(text); });
        return;
    }
    if (dialog == SaveDialog::RoomName || dialog == SaveDialog::ConfirmForget) {
        int index = -1;
        for (size_t i = 0; i < state->rooms.size(); ++i) {
            if (state->rooms[i].id == dialogRoom_) index = static_cast<int>(i);
        }
        if (index < 0) {
            rebuild();
            return;
        }
        const std::string code = domain::formatRoomCode(state->rooms[static_cast<size_t>(index)].code);
        if (dialog == SaveDialog::RoomName) {
            send(domain::Command::renameRoom(index, text), [&] { return text.empty() ? "Room " + code : "Room " + code + ": " + text; });
        } else {
            send(domain::Command::forgetRoom(index), [&] { return "Forgot room " + code; });
        }
        return;
    }
    if (dialog == SaveDialog::RenameTrack || dialog == SaveDialog::ConfirmDelete) {
        int index = -1;
        for (size_t i = 0; i < state->tracks.size(); ++i) {
            if (state->tracks[i].id == dialogTrack_) index = static_cast<int>(i);
        }
        if (index < 0) {
            notify("The file is gone", Severity::Error);
            rebuild();
            return;
        }
        const std::string old = state->tracks[static_cast<size_t>(index)].name;
        const std::string typed = cloneName_;
        const auto failure = [&] {
            return dialog == SaveDialog::RenameTrack ? "Cannot rename " + old + " (is the name taken?)" : "Cannot delete " + old;
        };
        if (dialog == SaveDialog::RenameTrack) {
            send(domain::Command::renameTrack(index, typed), [&] { return "Renamed to " + typed; }, failure);
        } else {
            send(domain::Command::deleteTrack(index), [&] { return "Deleted " + old; }, failure);
        }
        return;
    }
    if (dialog == SaveDialog::ConfirmOverwrite) {
        const std::string saved = state->presetIndex >= 0 && state->presetIndex < static_cast<int>(state->presets.size())
                                      ? state->presets[static_cast<size_t>(state->presetIndex)].name
                                      : std::string();
        send(domain::Command::savePreset(), [&] { return "Saved " + saved; });
    } else {
        send(domain::Command::clonePreset(name), [&] { return "Saved as " + name; });
    }
}

void UiPresenter::cancelSaveDialog() {
    saveDialog_ = SaveDialog::None;
    rebuild();
}

void UiPresenter::changeMode(DeviceMode mode) {
    if (mode == backend_.state()->mode) return;
    send(domain::Command::changeMode(mode), [&] { return "Mode: " + capitalized(domain::deviceModeName(mode)); });
}

}  // namespace jamzero::ui
