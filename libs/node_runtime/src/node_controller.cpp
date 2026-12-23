#include "jamzero/node/node_controller.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

#include "jamzero/config/authoring.hpp"
#include "jamzero/config/library.hpp"
#include "jamzero/config/paths.hpp"
#include "jamzero/config/prepared_preset.hpp"
#include "jamzero/domain/preset_name.hpp"
#include "jamzero/crypto/crypto.hpp"
#include "jamzero/domain/room_code.hpp"
#include "jamzero/guitar/effect_table.hpp"

namespace jamzero::node {

using domain::Command;
using domain::CommandStatus;
using domain::CommandType;

NodeController::NodeController(NodeHost& host, IAudioInput& input, network::IPacketTransport& transport,
                               const IClock& clock, ControllerSettings settings, metrics::TraceBuffer* trace)
    : host_(host), input_(input), transport_(transport), clock_(clock), settings_(std::move(settings)), trace_(trace) {}

namespace {

// The rows of the effects list of a preset as the device state shows them
std::vector<domain::EffectState> makeEffectStates(const config::PresetDoc& doc) {
    std::vector<domain::EffectState> out;
    const std::vector<guitar::EffectEntry> layout = guitar::effectLayout(doc.settings);
    for (int e = 0; e < static_cast<int>(layout.size()); ++e) {
        const guitar::EffectInfo& info = guitar::effectInfo(doc.settings, e);
        domain::EffectState state;
        state.id = info.id;
        state.name = info.name;
        state.slot = layout[static_cast<size_t>(e)].kind != guitar::EntryKind::Core;
        state.type = info.id;
        const bool available = info.needs == guitar::EffectNeeds::Nothing ||
                               (info.needs == guitar::EffectNeeds::Model && !doc.modelPath.empty()) ||
                               (info.needs == guitar::EffectNeeds::Cabinet && !doc.impulsePath.empty());
        state.toggleable = info.toggleable && available;
        state.enabled = guitar::effectEnabled(doc.settings, e);
        state.mainParams = state.slot ? guitar::stageMainParams(guitar::effectType(doc.settings, e)) : info.mainParams;
        const guitar::EffectEntry entry = layout[static_cast<size_t>(e)];
        if (entry.kind == guitar::EntryKind::PreStage || entry.kind == guitar::EntryKind::AddPre) state.zone = domain::EffectZone::BeforeAmp;
        if (entry.kind == guitar::EntryKind::PostStage || entry.kind == guitar::EntryKind::AddPost) state.zone = domain::EffectZone::AfterAmp;
        state.position = entry.kind == guitar::EntryKind::AddPre    ? doc.settings.pre.count
                         : entry.kind == guitar::EntryKind::AddPost ? doc.settings.post.count
                         : state.slot                               ? entry.index
                                                                    : 0;
        for (int i = 0; i < info.paramCount; ++i) {
            const guitar::EffectParamInfo& p = info.params[i];
            domain::EffectParamState param{p.name, p.unit, p.min, p.max, p.step, guitar::effectParam(doc.settings, e, i), {}, p.key ? p.key : ""};
            if (p.labels) {
                const int count = static_cast<int>(std::lround((p.max - p.min) / p.step)) + 1;
                for (int k = 0; k < count; ++k) param.labels.push_back(p.labels[k]);
            }
            state.params.push_back(std::move(param));
        }
        int countParam = -1, firstStep = -1;
        if (state.slot && guitar::stageSteps(guitar::effectType(doc.settings, e), countParam, firstStep)) {
            state.stepCountParam = countParam;
            state.firstStepParam = firstStep;
        }
        out.push_back(std::move(state));
    }
    return out;
}

// What a free stage can hold, grouped by category in the table's order of categories
std::vector<domain::EffectTypeInfo> makeEffectTypes() {
    std::vector<domain::EffectTypeInfo> out;
    for (const guitar::StageCategory& category : guitar::stageCategories()) {
        for (int t = 1; t < static_cast<int>(dsp::StageType::Count); ++t) {
            const auto type = static_cast<dsp::StageType>(t);
            if (!dsp::stageTypeBuilt(type)) continue;
            if (std::string(guitar::stageCategory(type).id) != category.id) continue;
            const guitar::EffectInfo& info = guitar::stageTypeInfo(type);
            out.push_back({info.id, info.name, category.id, category.name, guitar::stageModelName(type)});
        }
    }
    return out;
}

// One tempo for the whole preset: the one just set on a stage goes to every other stage that has a tempo
void shareTempo(const Command& command, domain::Device& device) {
    const auto state = device.snapshot();
    const auto& set = state->effects[static_cast<size_t>(command.index)].params[static_cast<size_t>(command.param)];
    if (set.key != "tempo") return;
    for (size_t e = 0; e < state->effects.size(); ++e) {
        const auto& params = state->effects[e].params;
        for (size_t p = 0; p < params.size(); ++p) {
            if (params[p].key == "tempo" && params[p].value != set.value) {
                device.apply(Command::setEffectParam(static_cast<int32_t>(e), static_cast<int32_t>(p), set.value));
            }
        }
    }
}

// Writes the edited rows over a preset: the values of the fixed stages and the whole list of free stages
void applyEffectStates(const std::vector<domain::EffectState>& effects, guitar::GuitarPreset& preset) {
    preset.pre = guitar::StageList{};
    preset.post = guitar::StageList{};
    bool afterAmp = false;
    for (const domain::EffectState& state : effects) {
        if (state.slot) {
            const dsp::StageType type = guitar::stageTypeFromId(state.type);
            if (type == dsp::StageType::None) continue;  // an "add" row
            guitar::StageSettings stage = guitar::defaultStage(type);
            stage.enabled = state.enabled;
            for (size_t i = 0; i < state.params.size() && i < stage.params.size(); ++i) stage.params[i] = state.params[i].value;
            guitar::appendStage(afterAmp ? preset.post : preset.pre, stage);
            continue;
        }
        const int core = guitar::coreEffectFromId(state.id);
        if (core < 0) continue;
        const auto effect = static_cast<guitar::CoreEffect>(core);
        if (effect == guitar::CoreEffect::Amp) afterAmp = true;
        if (state.toggleable) guitar::setCoreEnabled(preset, effect, state.enabled);
        for (size_t i = 0; i < state.params.size(); ++i) guitar::setCoreParam(preset, effect, static_cast<int>(i), state.params[i].value);
    }
}

std::vector<domain::PresetInfo> makePresetList(const config::LoadedPackage& package) {
    std::vector<domain::PresetInfo> list;
    for (size_t i = 0; i < package.config.presets.size() && i < package.presets.size(); ++i) {
        list.push_back({package.config.presets[i].id, package.presets[i].name, package.config.presets[i].folder, package.config.presets[i].factory});
    }
    return list;
}

std::vector<domain::LibraryItem> makeLibraryList(const std::vector<config::LibraryFile>& files) {
    std::vector<domain::LibraryItem> list;
    for (const auto& f : files) list.push_back({f.path, f.name, f.folder});
    return list;
}

std::vector<domain::TrackInfo> makeTrackList(const config::LoadedPackage& package) {
    std::vector<domain::TrackInfo> list;
    for (const auto& t : package.tracks) list.push_back({t.path, t.name, t.folder, t.folder == config::kRecordingsFolder});
    return list;
}

domain::PlayerState makePlayerState(const player::TrackStatus& s, int32_t trackIndex, uint32_t rate) {
    domain::PlayerState p;
    p.trackIndex = trackIndex;
    switch (s.state) {
        case player::TrackState::Idle: p.state = domain::PlaybackState::Stopped; break;
        case player::TrackState::Starting:
        case player::TrackState::Playing: p.state = domain::PlaybackState::Playing; break;
        case player::TrackState::Finished: p.state = domain::PlaybackState::Finished; break;
    }
    // Tenths of a second keep the state from changing a thousand times a second
    p.positionMs = static_cast<uint32_t>(s.positionFrames * 10 / rate) * 100;
    p.durationMs = static_cast<uint32_t>(s.durationFrames * 1000 / rate);
    p.durationExact = s.durationExact;
    p.underruns = s.underruns;
    p.error = s.error;
    p.loop = s.loop;
    return p;
}

domain::RecorderState makeRecorderState(const player::RecorderStatus& s, uint32_t rate) {
    domain::RecorderState r;
    r.available = true;
    r.recording = s.recording;
    r.path = s.path;
    // Tenths of a second, as for the player
    r.elapsedMs = static_cast<uint32_t>(s.frames * 10 / rate) * 100;
    r.droppedMs = static_cast<uint32_t>((s.droppedFrames * 1000 + rate - 1) / rate);
    r.error = s.error;
    return r;
}

// Next free name of the recordings folder: rec-001.wav, rec-002.wav... (one more than the highest number there)
std::string nextRecordingPath(config::IFileSource& media) {
    std::vector<std::string> names;
    media.list(config::kRecordingsFolder, names, nullptr);
    int highest = 0;
    for (const std::string& n : names) {
        if (n.size() < 9 || n.compare(0, 4, "rec-") != 0 || !config::hasExtension(n, ".wav")) continue;
        const std::string digits = n.substr(4, n.size() - 8);
        if (digits.empty() || digits.size() > 6 || digits.find_first_not_of("0123456789") != std::string::npos) continue;
        highest = std::max(highest, std::stoi(digits));
    }
    char name[32];
    std::snprintf(name, sizeof(name), "rec-%03d.wav", highest + 1);
    return std::string(config::kRecordingsFolder) + "/" + name;
}

// A new name for a recording: what a user types, without folder or extension (letters, digits, space and "._-()[]+,'&#!~@=")
bool validRecordingName(const std::string& name) {
    if (name.empty() || name.size() > 64 || name.front() == '.' || name.front() == ' ' || name.back() == ' ') return false;
    if (name.find('/') != std::string::npos) return false;
    return config::validatePackagePath(std::string(config::kRecordingsFolder) + "/" + name + ".wav", 256);
}

std::string autoCloneName(const std::string& name, const config::LoadedPackage& package) {
    return domain::nextNumberedName(name, [&](const std::string& candidate) {
        for (const auto& p : package.presets) {
            if (p.name == candidate) return true;
        }
        return false;
    });
}

}  // namespace

bool NodeController::editedPreset(config::PresetDoc& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto current = host_.current();
    if (!current || !current->chain || !package_) return false;
    const auto state = current->node->device().snapshot();
    if (state->presetIndex < 0 || static_cast<size_t>(state->presetIndex) >= package_->presets.size()) return false;
    out = working_;
    applyEffectStates(state->effects, out.settings);
    return true;
}

bool NodeController::restoreEditedPreset(const config::PresetDoc& doc, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    const auto current = host_.current();
    if (!current || !current->chain || !package_) return fail("no guitar chain");
    domain::Device& device = current->node->device();
    const auto state = device.snapshot();
    if (state->presetIndex < 0 || static_cast<size_t>(state->presetIndex) >= package_->presets.size()) return fail("no active preset");
    if (package_->presets[static_cast<size_t>(state->presetIndex)].id != doc.id) return fail("the edits belong to another preset");
    std::string err;
    config::PreparedPreset prepared;
    if (!config::preparePresetDoc(*source_, *package_, doc, prepared, &err)) return fail(err);
    config::PresetDoc restored = doc;
    restored.settings.amp = prepared.settings.amp;
    if (!config::installPreset(*current->chain, std::move(prepared), package_->config.audio.sampleRate, &err)) return fail(err);
    working_ = restored;
    takeSequence(*current, prepared);
    device.setChainFiles(restored.modelPath, restored.impulsePath, makeEffectStates(restored), true);
    return true;
}

bool NodeController::openPreset(const config::PresetDoc& doc, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    const auto current = host_.current();
    if (!current || !current->chain || !package_) return fail("no guitar chain");
    auto& refs = package_->config.presets;
    size_t index = 0;
    while (index < refs.size() && refs[index].id != doc.id) ++index;
    if (index < refs.size() && refs[index].factory) return fail("the id is the one of a factory preset");
    if (index >= settings_.limits.maxPresets) return fail("too many presets");
    std::string err;
    config::PreparedPreset prepared;
    if (!config::preparePresetDoc(*source_, *package_, doc, prepared, &err)) return fail(err);
    config::PresetDoc opened = doc;
    opened.settings.amp = prepared.settings.amp;
    if (!config::installPreset(*current->chain, std::move(prepared), package_->config.audio.sampleRate, &err)) return fail(err);
    takeSequence(*current, prepared);
    if (index == refs.size()) {
        config::PresetRef ref;
        ref.id = doc.id;
        ref.path = std::string(config::kPresetsFolder) + "/" + doc.id + ".json";
        ref.discovered = true;
        refs.push_back(std::move(ref));
        package_->presets.push_back(std::move(opened));
    } else {
        package_->presets[index] = std::move(opened);
    }
    domain::Device& device = current->node->device();
    device.setPresets(makePresetList(*package_), static_cast<int32_t>(index));
    resetWorking(device);
    ++stats_.presetChanges;
    return true;
}

bool NodeController::hasConfiguration() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return package_ != nullptr;
}

domain::DeviceMode NodeController::mode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mode_;
}

config::ControlSettings NodeController::controlSettings() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return package_ ? package_->config.control : config::ControlSettings{};
}

std::string NodeController::room() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return room_;
}

ControllerStats NodeController::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

std::shared_ptr<NodeInstance> NodeController::build(config::LoadedPackage& package, domain::DeviceMode mode,
                                                    const std::string& room, int32_t presetIndex,
                                                    const std::shared_ptr<player::TrackPlayer>& track, std::string* error,
                                                    const NodeInstance* keep) {
    auto fail = [&](const std::string& msg) -> std::shared_ptr<NodeInstance> {
        if (error) *error = msg;
        return nullptr;
    };

    // Instances the audio thread left behind go first: on the ESP32-P4 one takes about 100 KB of internal RAM, and keeping
    // them until after the next build held three at once, which ran internal RAM out (FreeRTOS could not create a mutex)
    host_.collectRetired();
    // Tells the platform while the node is built, but not while the chain is
    struct Building {
        const std::function<void(bool)>& tell;
        bool on = false;
        void set(bool now) {
            if (tell && now != on) tell(now);
            on = now;
        }
        ~Building() { set(false); }
    } building{settings_.onNodeBuild};
    building.set(true);
    ModeOptions options;
    options.mode = mode;
    options.room = room;
    options.nodeId = settings_.nodeId;
    options.instanceId = settings_.instanceId;
    options.captureChannels = input_.channelCount();
    options.costUnit = settings_.costUnit;
    options.deadlineTicks = settings_.deadlineTicks;
    options.player = track != nullptr;
    options.deviceRooms = deviceRooms_;
    options.roomPort = settings_.roomPort;
    options.roomServer = settings_.roomServer;
    options.roomsEditable = settings_.rooms;
    options.playerName = playerName_;
    options.deviceSecret = deviceSecret_;
    options.securityThread = settings_.securityThread;
    options.adaptiveLatency = settings_.adaptiveLatency;
    options.devicePackets = settings_.devicePackets;
    ModePlan plan;
    if (!buildModePlan(package, options, plan, error)) return nullptr;
    if (presetIndex >= 0) plan.config.presetIndex = presetIndex;

    auto instance = std::make_shared<NodeInstance>();
    instance->mode = mode;
    instance->room = room;
    instance->node = std::make_unique<AudioNode>(plan.config, transport_, input_, host_.output(), clock_, trace_);
    instance->node->setLinkCheck(settings_.linkUp);
    {
        std::lock_guard<std::mutex> lock(ipv6Mutex_);
        if (!ipv6Addresses_.empty()) instance->node->setIpv6Addresses(ipv6Addresses_);
    }
    std::string err;
    if (plan.config.trackInputId != 0 && track) {
        instance->track = track;
        instance->node->setTrackSource(track.get());
    }
    if (!instance->node->prepare(&err)) return fail("audio graph: " + err);
    instance->node->device().setScreen(static_cast<bool>(settings_.onScreenTurned), screenTurned_);
    if (instance->track) {
        instance->node->device().setTracks(makeTrackList(package));
        publishPlayer(instance->node->device(), track);
    }
    if (recorder_ && recordable_) {
        instance->node->device().setRecorder(makeRecorderState(recorder_->status(), package.config.audio.sampleRate));
    } else if (settings_.cardMissing) {
        domain::RecorderState none;
        none.cardMissing = true;
        instance->node->device().setRecorder(none);
    }

    if (plan.guitarChain && keep && keep->chain) {
        // The audio thread runs it in the previous node until it moves to this one: never in both
        const auto before = keep->node->device().snapshot();
        instance->chain = keep->chain;
        instance->sequence = keep->sequence;
        instance->sequenceText = keep->sequenceText;
        instance->node->device().setEffectTypes(before->effectTypes);
        instance->node->device().setEffects(before->effects, before->presetModified);
    } else if (plan.guitarChain) {
        building.set(false);
        const uint32_t rate = package.config.audio.sampleRate;
        config::PreparedPreset prepared;
        if (!config::preparePreset(*source_, package, static_cast<size_t>(plan.config.presetIndex), prepared, &err)) {
            return fail("preset: " + err);
        }
        // A preset found in the folder gets the knobs of its model file here, as when it is chosen (selectPreset)
        package.presets[static_cast<size_t>(plan.config.presetIndex)].settings.amp = prepared.settings.amp;
        instance->chain = std::make_shared<guitar::GuitarChain>();
        instance->chain->prepare(rate, package.config.audio.blockFrames);
        instance->chain->setPlayhead(instance->track.get());
        if (!config::installPreset(*instance->chain, std::move(prepared), rate, &err)) return fail("preset: " + err);
        takeSequence(*instance, prepared);
        building.set(true);
        instance->node->device().setEffectTypes(makeEffectTypes());
        instance->node->device().setEffects(makeEffectStates(package.presets[static_cast<size_t>(plan.config.presetIndex)]));
    }
    if (instance->chain) {
        instance->node->device().setPresetsWritable(source_->writable());
        if (!instance->node->bus().swapInputProcessor(kLocalInputId, instance->chain.get())) {
            return fail("cannot attach the guitar chain");
        }
    }
    if (!instance->node->start()) return fail("cannot start the network session");
    return instance;
}

void NodeController::setIpv6Addresses(std::vector<network::Endpoint> addresses) {
    {
        std::lock_guard<std::mutex> lock(ipv6Mutex_);
        ipv6Addresses_ = addresses;
    }
    if (auto current = host_.current()) current->node->setIpv6Addresses(addresses);
}

void NodeController::carryState(const domain::DeviceState& previous, domain::Device& next) {
    const auto now = next.snapshot();
    if (previous.volumeDb != now->volumeDb) next.apply(Command::setVolume(previous.volumeDb));
    if (previous.muted != now->muted) next.apply(Command::setMute(previous.muted));
    // The tuner stays on across a preset or room change; a mode without a guitar input refuses it
    if (previous.tuner.active && !now->tuner.active) next.apply(Command::setTuner(true));
    if (previous.inputGainDb != now->inputGainDb) next.apply(Command::setGain(previous.inputGainDb));
    for (const auto& s : previous.streams) {
        if (const auto* target = now->findStream(s.id)) {
            if (s.gainDb != target->gainDb) next.apply(Command::setStreamGain(s.id, s.gainDb));
            if (s.muted != target->muted) next.apply(Command::setStreamMute(s.id, s.muted));
        }
    }
}

NodeController::~NodeController() {
    if (recorder_) {
        recorder_->stop(nullptr);
        host_.setOutputTap(nullptr);
    }
}

bool NodeController::importPackage(std::shared_ptr<config::IFileSource> source, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto fail = [&](const std::string& msg) {
        lastError_ = msg;
        if (error) *error = msg;
        ++stats_.importFailures;
        return false;
    };
    if (!source) return fail("no package source");

    auto next = std::make_unique<config::LoadedPackage>();
    config::PackageReport report;
    const bool valid = config::loadPackage(*source, settings_.limits, *next, report);
    report_ = report;
    if (!valid) return fail(report.message());

    domain::DeviceMode mode = settings_.overrideMode ? settings_.mode : next->config.mode;
    std::string room = next->config.aoo.autoJoin ? next->config.aoo.room : std::string();
    int32_t presetIndex = next->config.presetIndex(next->config.activePresetId);

    // At boot the last choices made on the device win over the package defaults, as long as they still exist
    bool restored = false;
    SavedSettings saved;
    const bool firstImport = !settingsLoaded_;
    if (settings_.store && !host_.current() && settings_.store->load(saved)) {
        // The rooms of the device and the player name are read once; later imports keep what the device holds
        if (firstImport) {
            std::string name;
            if (domain::normalizePlayerName(saved.playerName, name)) playerName_ = name;
            screenTurned_ = saved.screenTurned;
            if (saved.deviceSecret.size() == 64) {
                for (size_t i = 0; i < 32; ++i) deviceSecret_[i] = static_cast<uint8_t>(std::stoul(saved.deviceSecret.substr(i * 2, 2), nullptr, 16));
                deviceSecretSet_ = true;
            }
            deviceRooms_.clear();
            for (const SavedRoom& r : saved.rooms) {
                SavedRoom known;
                if (!domain::normalizeRoomCode(r.code, known.code) || !domain::normalizeRoomName(r.name, known.name)) continue;
                const bool duplicate = std::any_of(deviceRooms_.begin(), deviceRooms_.end(), [&](const SavedRoom& o) { return o.code == known.code; });
                if (!duplicate && deviceRooms_.size() < kMaxDeviceRooms) deviceRooms_.push_back(std::move(known));
            }
            if (!settings_.rooms) deviceRooms_.clear();
        }
        if (saved.hasMode && !settings_.overrideMode) {
            mode = saved.mode;
            restored = true;
        }
        const bool deviceRoom = std::any_of(deviceRooms_.begin(), deviceRooms_.end(), [&](const SavedRoom& r) { return domain::roomIdForCode(r.code) == saved.room; });
        if (saved.hasRoom && (saved.room.empty() || next->config.findRoom(saved.room) || deviceRoom)) {
            room = saved.room;
            restored = true;
        }
        const int32_t savedPreset = saved.presetId.empty() ? -1 : next->config.presetIndex(saved.presetId);
        if (savedPreset >= 0) {
            presetIndex = savedPreset;
            restored = true;
        }
    }

    // The device's identity in encrypted rooms: drawn once, then kept with the settings (never in a package or a preset)
    bool newSecret = false;
    if (!deviceSecretSet_ && crypto::randomBytes(deviceSecret_.data(), deviceSecret_.size())) deviceSecretSet_ = newSecret = true;

    // build() reads preset files through source_, so the candidate source is installed first and restored on failure
    std::shared_ptr<config::IFileSource> previousSource = source_;
    source_ = source;
    std::string err;
    // Audio files come from the media source when there is one; recording needs it writable
    if (settings_.media) {
        next->tracks.clear();
        for (config::LibraryFile& f : config::listMedia(*settings_.media, settings_.limits.maxTracks)) next->tracks.push_back({f.path, f.name, f.folder});
    }
    const uint32_t rate = next->config.audio.sampleRate;
    const bool wasRecordable = recordable_;
    recordable_ = media().writable();
    if (recordable_) {
        player::RecorderConfig recorderConfig;
        recorderConfig.sampleRate = rate;
        recorderConfig.headerEveryFrames = rate * 10;
        recorderConfig.ringFrames = settings_.recorderRingFrames;
        if (!recorder_) {
            auto recorder = std::make_shared<player::Recorder>();
            recorder->setRecover(settings_.recoverMedia);
            if (recorder->configure(recorderConfig)) {
                std::lock_guard<std::mutex> playerLock(playerMutex_);
                recorder_ = std::move(recorder);
                recorderRate_ = rate;
                host_.setOutputTap(recorder_.get());
            }
        } else if (recorderRate_ != rate && !recorder_->status().recording && recorder_->configure(recorderConfig)) {
            recorderRate_ = rate;  // the audio side only looks at its ring while recording
        }
    }
    if (recorder_ && !recordable_ && recorder_->status().recording) recorder_->stop(nullptr);  // the new package's card is read-only
    std::shared_ptr<player::TrackPlayer> track;
    if (!next->tracks.empty() || recordable_) {
        track = std::make_shared<player::TrackPlayer>();
        player::TrackPlayerConfig playerConfig;
        playerConfig.sampleRate = next->config.audio.sampleRate;
        if (!track->configure(playerConfig)) track.reset();
    }
    auto instance = build(*next, mode, room, presetIndex, track, &err);
    if (!instance && restored) {
        // A saved choice that no longer builds must not keep the device from starting: fall back to the package
        mode = settings_.overrideMode ? settings_.mode : next->config.mode;
        room = next->config.aoo.autoJoin ? next->config.aoo.room : std::string();
        instance = build(*next, mode, room, next->config.presetIndex(next->config.activePresetId), track, &err);
    }
    if (!instance) {
        source_ = previousSource;
        recordable_ = wasRecordable;
        return fail(err);
    }

    // Keep what the user adjusted (volume, mute, gains) across a re-import
    if (const auto previous = host_.current()) carryState(*previous->node->device().snapshot(), instance->node->device());

    package_ = std::move(next);
    // The screen takes the saved way up once, at boot (the platform starts it the normal way)
    if (firstImport && settings_.onScreenTurned) settings_.onScreenTurned(screenTurned_);
    settingsLoaded_ = true;
    mode_ = mode;
    room_ = room;
    lastError_.clear();
    ++stats_.imports;
    {
        // A new package brings a new player; the old one stops with its instance
        std::lock_guard<std::mutex> playerLock(playerMutex_);
        player_ = track;
        trackIndex_ = -1;
        trackPath_.clear();
    }
    if (track) publishPlayer(instance->node->device(), track);
    resetWorking(instance->node->device());
    host_.activate(instance);
    host_.collectRetired();
    if (settings_.onModeActive) settings_.onModeActive(instance->mode);
    if (newSecret) saveSettings();
    return true;
}

void NodeController::resetWorking(domain::Device& device) {
    const auto state = device.snapshot();
    device.setLibrary(makeLibraryList(package_->models), makeLibraryList(package_->cabinets));
    if (state->presetIndex < 0 || static_cast<size_t>(state->presetIndex) >= package_->presets.size()) {
        working_ = config::PresetDoc{};
        return;
    }
    working_ = package_->presets[static_cast<size_t>(state->presetIndex)];
    if (!state->effects.empty()) device.setChainFiles(working_.modelPath, working_.impulsePath, makeEffectStates(working_), false);
}

CommandStatus NodeController::rebuild(domain::DeviceMode mode, const std::string& room) {
    const auto previous = host_.current();
    if (!previous || !package_) return CommandStatus::Unsupported;
    const auto snapshot = previous->node->device().snapshot();

    std::string err;
    std::shared_ptr<player::TrackPlayer> track;
    {
        std::lock_guard<std::mutex> playerLock(playerMutex_);
        track = player_;
    }
    // Same mode, another room: the chain and its edits stay
    const bool kept = mode == mode_ && previous->chain;
    auto instance = build(*package_, mode, room, snapshot->presetIndex, track, &err, kept ? previous.get() : nullptr);
    if (!instance) {
        lastError_ = err;
        ++stats_.failedCommands;
        return CommandStatus::Failed;
    }
    carryState(*snapshot, instance->node->device());
    mode_ = mode;
    room_ = room;
    lastError_.clear();
    if (kept) {
        domain::Device& device = instance->node->device();
        device.setLibrary(snapshot->models, snapshot->cabinets);
        device.setChainFiles(snapshot->modelPath, snapshot->cabinetPath, snapshot->effects, snapshot->presetModified);
    } else {
        resetWorking(instance->node->device());
    }
    host_.activate(instance);
    host_.collectRetired();
    if (settings_.onModeActive) settings_.onModeActive(instance->mode);
    return CommandStatus::Ok;
}

CommandStatus NodeController::selectPreset(const Command& command) {
    const auto current = host_.current();
    if (!current || !package_) return CommandStatus::Unsupported;
    if (command.index < 0 || static_cast<size_t>(command.index) >= package_->presets.size()) return CommandStatus::InvalidArgument;

    const std::string previousFile = current->sequence.file;
    if (current->chain) {
        std::string err;
        config::PreparedPreset prepared;
        const bool ok = config::preparePreset(*source_, *package_, static_cast<size_t>(command.index), prepared, &err);
        // A preset found in the folder gets the knobs of its model file here (the ones listed in config.json got them at load)
        if (ok) package_->presets[static_cast<size_t>(command.index)].settings.amp = prepared.settings.amp;
        if (!ok || !config::installPreset(*current->chain, std::move(prepared), package_->config.audio.sampleRate, &err)) {
            lastError_ = err;
            ++stats_.failedCommands;
            return CommandStatus::Failed;
        }
        takeSequence(*current, prepared);
    }
    ++stats_.presetChanges;
    const CommandStatus status = current->node->device().apply(command);
    if (current->chain && domain::isAccepted(status)) {
        resetWorking(current->node->device());
        startSong(current, previousFile);
    }
    return status;
}

CommandStatus NodeController::guardStage(dsp::StageType adding, dsp::StageType removing) {
    if (!settings_.audioLoad || !settings_.stageLoad || adding == dsp::StageType::None) return CommandStatus::Ok;
    const float load = settings_.audioLoad();
    const float cost = settings_.stageLoad(adding);
    if (load < 0.0f || cost < 0.0f) return CommandStatus::Ok;
    const float freed = removing == dsp::StageType::None ? 0.0f : std::max(0.0f, settings_.stageLoad(removing));
    const uint64_t now = clock_.nowNs();
    if (now - guardAt_ > 2'000'000'000ull) guardPending_ = 0.0f;
    const float after = load + guardPending_ + cost - freed;
    if (after > settings_.loadLimit) {
        char why[96];
        std::snprintf(why, sizeof(why), "not enough processing power: %.0f%% of a block with this stage, at most %.0f%%", 100.0f * after,
                      100.0f * settings_.loadLimit);
        lastError_ = why;
        ++stats_.failedCommands;
        return CommandStatus::Overloaded;
    }
    guardPending_ += cost - freed;
    guardAt_ = now;
    return CommandStatus::Ok;
}

CommandStatus NodeController::editEffect(const Command& command, const std::shared_ptr<NodeInstance>& current) {
    if (!current->chain) return CommandStatus::Unsupported;
    if (command.type == CommandType::SetEffectEnabled && command.flag) {
        // A bypassed stage costs nothing: switching it on adds its whole cost
        const auto before = current->node->device().snapshot();
        if (command.index >= 0 && static_cast<size_t>(command.index) < before->effects.size()) {
            const domain::EffectState& e = before->effects[static_cast<size_t>(command.index)];
            if (e.slot && !e.enabled) {
                const CommandStatus guard = guardStage(guitar::stageTypeFromId(e.type), dsp::StageType::None);
                if (guard != CommandStatus::Ok) return guard;
            }
        }
    }
    const CommandStatus status = current->node->device().apply(command);
    if (!domain::isAccepted(status)) return status;
    if (command.type == CommandType::SetEffectParam) shareTempo(command, current->node->device());
    const auto state = current->node->device().snapshot();
    if (state->presetIndex < 0 || static_cast<size_t>(state->presetIndex) >= package_->presets.size()) return status;
    guitar::GuitarPreset working = working_.settings;
    applyEffectStates(state->effects, working);
    current->chain->applyPreset(working);
    return status;
}

CommandStatus NodeController::editEffectType(const Command& command, const std::shared_ptr<NodeInstance>& current) {
    if (!current->chain) return CommandStatus::Unsupported;
    const auto state = current->node->device().snapshot();
    if (state->presetIndex < 0 || static_cast<size_t>(state->presetIndex) >= package_->presets.size()) return CommandStatus::InvalidArgument;
    if (command.index < 0 || static_cast<size_t>(command.index) >= state->effects.size()) return CommandStatus::InvalidArgument;
    const dsp::StageType type = guitar::stageTypeFromId(command.text);
    if (!command.text.empty() && type == dsp::StageType::None) return CommandStatus::InvalidArgument;
    const domain::EffectState& row = state->effects[static_cast<size_t>(command.index)];
    if (row.slot) {
        const dsp::StageType old = row.enabled ? guitar::stageTypeFromId(row.type) : dsp::StageType::None;
        const CommandStatus guard = guardStage(type, old);
        if (guard != CommandStatus::Ok) return guard;
    }

    config::PresetDoc doc = working_;
    applyEffectStates(state->effects, doc.settings);
    if (!guitar::setEffectType(doc.settings, command.index, type)) return CommandStatus::Unsupported;
    guitar::shareTempo(doc.settings, command.index);
    current->chain->applyPreset(doc.settings);
    current->node->device().setEffects(makeEffectStates(doc), true);
    return CommandStatus::Ok;
}

CommandStatus NodeController::moveEffect(const Command& command, const std::shared_ptr<NodeInstance>& current) {
    if (!current->chain) return CommandStatus::Unsupported;
    const auto state = current->node->device().snapshot();
    if (command.index < 0 || static_cast<size_t>(command.index) >= state->effects.size()) return CommandStatus::InvalidArgument;
    config::PresetDoc doc = working_;
    applyEffectStates(state->effects, doc.settings);
    if (guitar::moveStage(doc.settings, command.index, command.param) < 0) return CommandStatus::Unsupported;
    current->chain->applyPreset(doc.settings);
    current->node->device().setEffects(makeEffectStates(doc), true);
    return CommandStatus::Ok;
}

CommandStatus NodeController::savePreset(const Command& command, const std::shared_ptr<NodeInstance>& current) {
    auto fail = [&](CommandStatus status, const std::string& why) {
        lastError_ = why;
        ++stats_.failedCommands;
        return status;
    };
    if (!current->chain) return CommandStatus::Unsupported;
    if (!source_->writable()) return fail(CommandStatus::Unsupported, "the package is read-only");
    domain::Device& device = current->node->device();
    const auto state = device.snapshot();
    if (state->presetIndex < 0 || static_cast<size_t>(state->presetIndex) >= package_->presets.size()) return CommandStatus::InvalidArgument;
    const size_t index = static_cast<size_t>(state->presetIndex);

    config::PresetDoc doc = working_;
    applyEffectStates(state->effects, doc.settings);

    std::string err;
    if (command.type == CommandType::SavePreset) {
        if (package_->config.presets[index].factory) return fail(CommandStatus::Unsupported, "a factory preset stays as it is: save a copy");
        if (!config::savePresetOver(*source_, *package_, index, doc, &err)) return fail(CommandStatus::Failed, err);
        resetWorking(device);
    } else {
        std::string name;
        if (command.text.empty()) name = autoCloneName(doc.name, *package_);
        else if (!domain::normalizePresetName(command.text, name)) return fail(CommandStatus::InvalidArgument, "invalid preset name");
        size_t created = 0;
        // The copy goes into the folder of the preset it was made from
        const std::string folder = package_->config.presets[index].folder;
        if (!config::savePresetAsNew(*source_, *package_, doc, name, created, &err, folder)) return fail(CommandStatus::Failed, err);
        device.setPresets(makePresetList(*package_), static_cast<int32_t>(created));
        resetWorking(device);
        saveSettings();
    }
    lastError_.clear();
    ++stats_.presetsSaved;
    return CommandStatus::Ok;
}

CommandStatus NodeController::importPreset(const Command& command, const std::shared_ptr<NodeInstance>& current) {
    auto fail = [&](CommandStatus status, const std::string& why) {
        lastError_ = why;
        ++stats_.failedCommands;
        return status;
    };
    if (!current->chain) return CommandStatus::Unsupported;
    if (!source_->writable()) return fail(CommandStatus::Unsupported, "the package is read-only");
    std::string err;
    config::PresetDoc doc;
    if (!config::parsePreset(command.text, package_->limits, doc, &err)) return fail(CommandStatus::InvalidArgument, err);
    std::string name;
    if (!domain::normalizePresetName(doc.name.empty() ? doc.id : doc.name, name)) return fail(CommandStatus::InvalidArgument, "invalid preset name");
    doc.name = name;
    // Its files must be here and load before anything is written
    config::PreparedPreset prepared;
    if (!config::preparePresetDoc(*source_, *package_, doc, prepared, &err)) return fail(CommandStatus::Failed, err);
    doc.settings.amp = prepared.settings.amp;

    // The same preset downloaded again is chosen, not added twice
    const auto content = [](config::PresetDoc d) {
        d.id.clear();
        return config::serializePreset(d);
    };
    const std::string wanted = content(doc);
    size_t index = 0;
    while (index < package_->presets.size() && content(package_->presets[index]) != wanted) ++index;
    domain::Device& device = current->node->device();
    const auto state = device.snapshot();
    if (index == package_->presets.size()) {
        if (!config::savePresetAsNew(*source_, *package_, doc, name, index, &err)) return fail(CommandStatus::Failed, err);
        device.setPresets(makePresetList(*package_), state->presetIndex);
        ++stats_.presetsSaved;
    }
    lastError_.clear();
    if (state->presetModified) return CommandStatus::Ok;
    return selectPreset(Command::selectPreset(static_cast<int32_t>(index)));
}

CommandStatus NodeController::setChainFile(const Command& command, const std::shared_ptr<NodeInstance>& current) {
    if (!current->chain) return CommandStatus::Unsupported;
    const bool model = command.type == CommandType::SetModel;
    const std::vector<config::LibraryFile>& files = model ? package_->models : package_->cabinets;
    const bool known = std::any_of(files.begin(), files.end(), [&](const config::LibraryFile& f) { return f.path == command.text; });
    if (!command.text.empty() && !known) return CommandStatus::InvalidArgument;

    domain::Device& device = current->node->device();
    const auto state = device.snapshot();
    config::PresetDoc doc = working_;
    applyEffectStates(state->effects, doc.settings);
    if (model) {
        if (doc.modelPath == command.text) return CommandStatus::Ok;
        doc.modelPath = command.text;
        doc.settings.amp = guitar::AmpKnobs{};  // the knobs of the new model, as its file sets them
        doc.settings.ampEnabled = !command.text.empty();
    } else {
        if (doc.impulsePath == command.text) return CommandStatus::Ok;
        if (doc.impulsePath.empty()) doc.impulseNormalize = true;  // a cabinet added to a preset that had none
        doc.impulsePath = command.text;
        doc.settings.cabEnabled = !command.text.empty();
    }

    std::string err;
    config::PreparedPreset prepared;
    const bool ok = config::preparePresetDoc(*source_, *package_, doc, prepared, &err);
    if (ok) doc.settings.amp = prepared.settings.amp;
    if (!ok || !config::installPreset(*current->chain, std::move(prepared), package_->config.audio.sampleRate, &err)) {
        lastError_ = err;
        ++stats_.failedCommands;
        return CommandStatus::Failed;
    }
    takeSequence(*current, prepared);
    working_ = doc;
    lastError_.clear();
    device.setChainFiles(doc.modelPath, doc.impulsePath, makeEffectStates(doc), true);
    return CommandStatus::Ok;
}

CommandStatus NodeController::rescanLibrary(const std::shared_ptr<NodeInstance>& current) {
    domain::Device& device = current->node->device();
    const auto state = device.snapshot();
    // The card is left alone while it records or plays: a scan between the recorder's writes made one card stop answering
    // (ESP32-P4, microSD); nothing changes there meanwhile but the file being recorded, and the list is read again at the stop
    if (state->recorder.recording || state->player.state == domain::PlaybackState::Playing) return CommandStatus::Ok;
    const bool hasPreset = state->presetIndex >= 0 && static_cast<size_t>(state->presetIndex) < state->presets.size();
    const std::string activeId = hasPreset ? state->presets[static_cast<size_t>(state->presetIndex)].id : std::string();
    std::vector<std::string> warnings;
    const bool changed = config::refreshLibrary(*source_, *package_, activeId, warnings);
    refreshTracks(device);
    device.setLibrary(makeLibraryList(package_->models), makeLibraryList(package_->cabinets));
    if (changed) device.setPresets(makePresetList(*package_), activeId.empty() ? state->presetIndex : package_->config.presetIndex(activeId));
    return CommandStatus::Ok;
}

void NodeController::publishPlayer(domain::Device& device, const std::shared_ptr<player::TrackPlayer>& track) {
    if (!track) return;
    int32_t index = -1;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        if (track == player_) index = trackIndex_;
    }
    device.setPlayer(makePlayerState(track->status(), index, track->sampleRate()));
}

void NodeController::servicePlayer() {
    std::shared_ptr<player::TrackPlayer> track;
    std::shared_ptr<player::Recorder> recorder;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        track = player_;
        recorder = recorder_;
    }
    if (recorder && !settings_.recorderThread) recorder->service();
    const auto current = host_.current();
    if (track) {
        track->service();
        if (current) publishPlayer(current->node->device(), track);
    }
    if (recorder && current && recordable_) current->node->device().setRecorder(makeRecorderState(recorder->status(), recorderRate_));
}

void NodeController::serviceRecorder() {
    std::shared_ptr<player::Recorder> recorder;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        recorder = recorder_;
    }
    if (recorder) recorder->service();
}

void NodeController::publishRecorder(domain::Device& device) {
    std::shared_ptr<player::Recorder> recorder;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        recorder = recorder_;
    }
    if (recorder && recordable_) device.setRecorder(makeRecorderState(recorder->status(), recorderRate_));
}

void NodeController::refreshTracks(domain::Device& device) {
    if (!package_) return;
    std::vector<config::TrackFile> tracks;
    for (config::LibraryFile& f : config::listMedia(media(), settings_.limits.maxTracks)) tracks.push_back({f.path, f.name, f.folder});
    const bool same = tracks.size() == package_->tracks.size() &&
                      std::equal(tracks.begin(), tracks.end(), package_->tracks.begin(),
                                 [](const config::TrackFile& a, const config::TrackFile& b) { return a.path == b.path && a.name == b.name; });
    if (same) return;
    package_->tracks = std::move(tracks);
    device.setTracks(makeTrackList(*package_));
    std::shared_ptr<player::TrackPlayer> track;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        track = player_;
        trackIndex_ = -1;
        for (size_t i = 0; i < package_->tracks.size(); ++i) {
            if (package_->tracks[i].path == trackPath_) trackIndex_ = static_cast<int32_t>(i);
        }
        if (trackIndex_ < 0) trackPath_.clear();
    }
    publishPlayer(device, track);
}

CommandStatus NodeController::setTrackLoop(const Command& command) {
    const auto current = host_.current();
    std::shared_ptr<player::TrackPlayer> track;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        track = player_;
    }
    if (!current || !track) return CommandStatus::Unsupported;
    track->setLoop(command.flag);
    publishPlayer(current->node->device(), track);
    return CommandStatus::Ok;
}

CommandStatus NodeController::record(const Command& command, const std::shared_ptr<NodeInstance>& current) {
    std::shared_ptr<player::Recorder> recorder;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        recorder = recorder_;
    }
    if (!recorder || !recordable_) return CommandStatus::Unsupported;
    (void)current;
    domain::Device& device = current->node->device();
    std::string err;
    const bool recording = recorder->status().recording;
    if (command.flag == recording) return CommandStatus::Ok;
    bool ok = false;
    if (command.flag) {
        ok = recorder->start(media(), nextRecordingPath(media()), &err);
    } else {
        ok = recorder->stop(&err);
        refreshTracks(device);  // the new file appears (also when it ended early: what was written plays)
    }
    publishRecorder(device);
    if (!ok) {
        lastError_ = err;
        ++stats_.failedCommands;
        return CommandStatus::Failed;
    }
    lastError_.clear();
    return CommandStatus::Ok;
}

CommandStatus NodeController::editRecording(const Command& command, const std::shared_ptr<NodeInstance>& current) {
    if (!media().writable()) return CommandStatus::Unsupported;
    if (command.index < 0 || static_cast<size_t>(command.index) >= package_->tracks.size()) return CommandStatus::InvalidArgument;
    const config::TrackFile file = package_->tracks[static_cast<size_t>(command.index)];
    if (file.folder != config::kRecordingsFolder) return CommandStatus::InvalidArgument;  // only recordings are renamed or deleted
    const bool rename = command.type == CommandType::RenameTrack;
    if (rename && !validRecordingName(command.text)) return CommandStatus::InvalidArgument;
    std::shared_ptr<player::TrackPlayer> track;
    std::shared_ptr<player::Recorder> recorder;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        track = player_;
        recorder = recorder_;
    }
    auto fail = [&](const std::string& why) {
        lastError_ = why;
        ++stats_.failedCommands;
        return CommandStatus::Failed;
    };
    if (recorder) {
        const player::RecorderStatus rs = recorder->status();
        if (rs.recording && rs.path == file.path) return fail(file.path + ": still recording");
    }
    // The player reads the file by name: it stops first
    if (track && track->status().path == file.path && track->status().state != player::TrackState::Idle) track->stop();
    std::string err;
    const bool ok = rename ? media().rename(file.path, std::string(config::kRecordingsFolder) + "/" + command.text + ".wav", &err)
                           : media().remove(file.path, &err);
    refreshTracks(current->node->device());
    if (!ok) return fail(err);
    lastError_.clear();
    return CommandStatus::Ok;
}

void NodeController::serviceTuner() {
    if (const auto current = host_.current()) current->node->serviceTuner();
}

void NodeController::service() {
    servicePlayer();
    serviceTuner();
    if (!settings_.watchSequence) return;
    // A command being run is not waited for: the next pass looks again
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    const uint64_t now = clock_.nowNs();
    if (!lock.owns_lock() || now - sequenceReadAt_ < 1'000'000'000ull) return;
    sequenceReadAt_ = now;
    const auto current = host_.current();
    if (current && current->chain && package_) reloadSequence(*current);
}

CommandStatus NodeController::playTrack(const Command& command) {
    const auto current = host_.current();
    std::shared_ptr<player::TrackPlayer> track;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        track = player_;
    }
    if (!current || !track || !package_) return CommandStatus::Unsupported;
    if (command.index < 0 || static_cast<size_t>(command.index) >= package_->tracks.size()) return CommandStatus::InvalidArgument;
    std::string err;
    if (!track->play(media(), package_->tracks[static_cast<size_t>(command.index)].path, &err)) {
        lastError_ = err;
        ++stats_.failedCommands;
        publishPlayer(current->node->device(), track);
        return CommandStatus::Failed;
    }
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        trackIndex_ = command.index;
        trackPath_ = package_->tracks[static_cast<size_t>(command.index)].path;
    }
    lastError_.clear();
    if (current->chain) {
        reloadSequence(*current);
        followSong(*current);
    }
    publishPlayer(current->node->device(), track);
    return CommandStatus::Ok;
}

void NodeController::takeSequence(NodeInstance& instance, config::PreparedPreset& prepared) {
    instance.sequence = std::move(prepared.sequence);
    instance.sequenceText = std::move(prepared.sequenceText);
    followSong(instance);
}

void NodeController::followSong(NodeInstance& instance) {
    std::lock_guard<std::mutex> lock(playerMutex_);
    const std::string& file = instance.sequence.file;
    const bool playing = !file.empty() && instance.track && instance.track == player_ && trackPath_ == file;
    instance.chain->setSongPlaying(playing);
    if (instance.track) instance.track->setLevel(playing ? std::pow(10.0f, 0.05f * static_cast<float>(instance.sequence.levelDb)) : 1.0f);
}

void NodeController::reloadSequence(NodeInstance& instance) {
    if (working_.sequencePath.empty() || !source_) return;
    config::Sequence sequence;
    std::string text, err;
    const bool ok = config::loadSequence(*source_, package_->limits, working_.sequencePath, sequence, text, &err);
    if (text == instance.sequenceText) return;
    instance.sequenceText = std::move(text);  // a broken text is reported once
    if (ok && instance.chain->installSong(config::makeSongMap(sequence, package_->config.audio.sampleRate))) {
        instance.sequence = std::move(sequence);
        followSong(instance);
    } else if (!ok) {
        lastError_ = err;
    }
    if (settings_.onSequence) settings_.onSequence(working_.sequencePath, err);
}

void NodeController::startSong(const std::shared_ptr<NodeInstance>& current, const std::string& previousFile) {
    const std::shared_ptr<player::TrackPlayer> track = current->track;
    if (!track) return;
    const std::string& file = current->sequence.file;
    // The preset is there even when its song cannot play: the player says why
    if (!file.empty() && working_.sequenceAutoplay && track->play(media(), file, nullptr)) {
        std::lock_guard<std::mutex> lock(playerMutex_);
        trackPath_ = file;
        trackIndex_ = -1;
        for (size_t i = 0; i < package_->tracks.size(); ++i) {
            if (package_->tracks[i].path == trackPath_) trackIndex_ = static_cast<int32_t>(i);
        }
    } else if (!previousFile.empty() && file != previousFile && track->status().path == previousFile) {
        track->stop();
    }
    followSong(*current);
    publishPlayer(current->node->device(), track);
}

CommandStatus NodeController::seekTrack(const Command& command) {
    const auto current = host_.current();
    std::shared_ptr<player::TrackPlayer> track;
    int32_t index = -1;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        track = player_;
        index = trackIndex_;
    }
    if (!current || !track || !package_) return CommandStatus::Unsupported;
    if (command.index < 0) return CommandStatus::InvalidArgument;
    const uint64_t frames = static_cast<uint64_t>(command.index) * track->sampleRate() / 1000;
    const player::TrackStatus before = track->status();
    CommandStatus result = CommandStatus::Ok;
    if (before.durationFrames > 0 && frames > before.durationFrames) result = CommandStatus::Clamped;
    if (before.state == player::TrackState::Finished && index >= 0 && static_cast<size_t>(index) < package_->tracks.size()) {
        // A finished track has no stream left: open it again, then jump
        std::string err;
        if (!track->play(media(), package_->tracks[static_cast<size_t>(index)].path, &err)) {
            lastError_ = err;
            ++stats_.failedCommands;
            publishPlayer(current->node->device(), track);
            return CommandStatus::Failed;
        }
    }
    if (!track->seek(frames)) {
        lastError_ = "no track to seek in";
        ++stats_.failedCommands;
        return CommandStatus::Failed;
    }
    lastError_.clear();
    publishPlayer(current->node->device(), track);
    return result;
}

CommandStatus NodeController::stopTrack() {
    const auto current = host_.current();
    std::shared_ptr<player::TrackPlayer> track;
    {
        std::lock_guard<std::mutex> lock(playerMutex_);
        track = player_;
    }
    if (!current || !track) return CommandStatus::Unsupported;
    track->stop();
    publishPlayer(current->node->device(), track);
    return CommandStatus::Ok;
}

void NodeController::publishRooms(domain::Device& device) {
    const std::vector<domain::RoomInfo> rooms = roomList(package_->config, deviceRooms_);
    int32_t index = -1;
    for (size_t i = 0; i < rooms.size(); ++i) {
        if (!room_.empty() && rooms[i].id == room_ && index < 0) index = static_cast<int32_t>(i);
    }
    device.setRooms(rooms, index, playerName_, settings_.rooms);
}

CommandStatus NodeController::roomCommand(const Command& command, const std::shared_ptr<NodeInstance>& current) {
    if (!settings_.rooms) return CommandStatus::Unsupported;
    const auto state = current->node->device().snapshot();
    // A room of the device by its row in the state (package rooms cannot be renamed or forgotten)
    auto deviceRoom = [&](int32_t index) -> std::vector<SavedRoom>::iterator {
        if (index < 0 || static_cast<size_t>(index) >= state->rooms.size()) return deviceRooms_.end();
        const std::string& code = state->rooms[static_cast<size_t>(index)].code;
        return std::find_if(deviceRooms_.begin(), deviceRooms_.end(), [&](const SavedRoom& r) { return !code.empty() && r.code == code; });
    };
    // Joins a room of the device (already in deviceRooms_); a room that cannot be built is forgotten again when it was new
    auto join = [&](const SavedRoom& room, bool added) {
        const std::string id = domain::roomIdForCode(room.code);
        CommandStatus status = CommandStatus::Ok;
        if (id != room_) {
            status = rebuild(mode_, id);
            if (status == CommandStatus::Ok) ++stats_.roomChanges;
        } else {
            publishRooms(current->node->device());
        }
        if (status != CommandStatus::Ok && added) {
            deviceRooms_.erase(std::remove(deviceRooms_.begin(), deviceRooms_.end(), room), deviceRooms_.end());
            return status;
        }
        saveSettings();
        return status;
    };
    // A new room goes first; the oldest room that is not the active one makes way when the list is full
    auto add = [&](SavedRoom room) {
        if (deviceRooms_.size() >= kMaxDeviceRooms) {
            for (auto it = deviceRooms_.end(); it != deviceRooms_.begin();) {
                --it;
                if (domain::roomIdForCode(it->code) != room_) {
                    deviceRooms_.erase(it);
                    break;
                }
            }
        }
        deviceRooms_.insert(deviceRooms_.begin(), std::move(room));
    };

    switch (command.type) {
        case CommandType::CreateRoom: {
            SavedRoom room;
            if (!domain::normalizeRoomName(command.text, room.name)) return CommandStatus::InvalidArgument;
            // The code is the room's credential: drawn from the platform's cryptographic random source unless a test sets one
            std::function<uint32_t()> random = settings_.random;
            if (!random) {
                random = [] {
                    uint8_t b[4] = {};
                    crypto::randomBytes(b, sizeof(b));
                    return (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | b[3];
                };
            }
            do {
                room.code = domain::generateRoomCode(random);
            } while (std::any_of(deviceRooms_.begin(), deviceRooms_.end(), [&](const SavedRoom& r) { return r.code == room.code; }));
            add(room);
            return join(room, true);
        }
        case CommandType::JoinRoom: {
            SavedRoom room;
            if (!domain::normalizeRoomCode(command.text, room.code)) return CommandStatus::InvalidArgument;
            auto it = std::find_if(deviceRooms_.begin(), deviceRooms_.end(), [&](const SavedRoom& r) { return r.code == room.code; });
            if (it != deviceRooms_.end()) return join(*it, false);
            add(room);
            return join(room, true);
        }
        case CommandType::RenameRoom: {
            auto it = deviceRoom(command.index);
            std::string name;
            if (it == deviceRooms_.end() || !domain::normalizeRoomName(command.text, name)) return CommandStatus::InvalidArgument;
            it->name = name;
            publishRooms(current->node->device());
            saveSettings();
            return CommandStatus::Ok;
        }
        case CommandType::ForgetRoom: {
            auto it = deviceRoom(command.index);
            if (it == deviceRooms_.end()) return CommandStatus::InvalidArgument;
            const SavedRoom forgotten = *it;
            deviceRooms_.erase(it);
            if (domain::roomIdForCode(forgotten.code) == room_) {
                const CommandStatus status = rebuild(mode_, std::string());
                if (status != CommandStatus::Ok) {
                    deviceRooms_.insert(deviceRooms_.begin(), forgotten);
                    return status;
                }
                ++stats_.roomChanges;
            } else {
                publishRooms(current->node->device());
            }
            saveSettings();
            return CommandStatus::Ok;
        }
        case CommandType::LeaveRoom: {
            if (room_.empty()) return CommandStatus::Ok;
            const CommandStatus status = rebuild(mode_, std::string());
            if (status != CommandStatus::Ok) return status;
            ++stats_.roomChanges;
            saveSettings();
            return CommandStatus::Ok;
        }
        case CommandType::SetPlayerName: {
            std::string name;
            if (!domain::normalizePlayerName(command.text, name)) return CommandStatus::InvalidArgument;
            playerName_ = name;
            current->node->setPlayerName(name);
            publishRooms(current->node->device());
            saveSettings();
            return CommandStatus::Ok;
        }
        default:
            return CommandStatus::Unsupported;
    }
}

void NodeController::saveSettings() {
    if (!settings_.store) return;
    const auto current = host_.current();
    if (!current) return;
    const auto state = current->node->device().snapshot();
    SavedSettings s;
    s.hasMode = true;
    s.mode = mode_;
    s.hasRoom = true;
    s.room = room_;
    s.playerName = playerName_;
    s.screenTurned = screenTurned_;
    s.rooms = deviceRooms_;
    if (deviceSecretSet_) {
        static const char* hex = "0123456789abcdef";
        for (uint8_t b : deviceSecret_) {
            s.deviceSecret += hex[b >> 4];
            s.deviceSecret += hex[b & 15];
        }
    }
    if (state->presetIndex >= 0 && static_cast<size_t>(state->presetIndex) < state->presets.size()) {
        s.presetId = state->presets[static_cast<size_t>(state->presetIndex)].id;
    }
    if (!settings_.store->save(s)) ++stats_.settingsSaveFailures;
}

CommandStatus NodeController::submit(const Command& command) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto current = host_.current();
    if (!current || !package_) return CommandStatus::Unsupported;

    switch (command.type) {
        case CommandType::ChangeMode: {
            if (!current->node->device().capabilities().supportsMode(command.mode)) return CommandStatus::Unsupported;
            if (command.mode == mode_) return CommandStatus::Ok;
            const CommandStatus status = rebuild(command.mode, room_);
            if (status == CommandStatus::Ok) {
                ++stats_.modeChanges;
                saveSettings();
            }
            return status;
        }
        case CommandType::SelectRoom: {
            const auto state = current->node->device().snapshot();
            if (command.index < 0 || static_cast<size_t>(command.index) >= state->rooms.size()) return CommandStatus::InvalidArgument;
            const std::string id = state->rooms[static_cast<size_t>(command.index)].id;
            if (id == room_) return CommandStatus::Ok;
            const CommandStatus status = rebuild(mode_, id);
            if (status == CommandStatus::Ok) {
                ++stats_.roomChanges;
                saveSettings();
            }
            return status;
        }
        case CommandType::SelectPreset: {
            const CommandStatus status = selectPreset(command);
            if (domain::isAccepted(status)) saveSettings();
            return status;
        }
        case CommandType::SetEffectEnabled:
        case CommandType::SetEffectParam:
            return editEffect(command, current);
        case CommandType::SetEffectType:
            return editEffectType(command, current);
        case CommandType::SavePreset:
        case CommandType::ClonePreset:
            return savePreset(command, current);
        case CommandType::ImportPreset: {
            const CommandStatus status = importPreset(command, current);
            if (domain::isAccepted(status)) saveSettings();
            return status;
        }
        case CommandType::PlayTrack:
            return playTrack(command);
        case CommandType::StopTrack:
            return stopTrack();
        case CommandType::SeekTrack:
            return seekTrack(command);
        case CommandType::SetModel:
        case CommandType::SetCabinet:
            return setChainFile(command, current);
        case CommandType::RescanLibrary:
            return rescanLibrary(current);
        case CommandType::MoveEffect:
            return moveEffect(command, current);
        case CommandType::SetTrackLoop:
            return setTrackLoop(command);
        case CommandType::Record:
            return record(command, current);
        case CommandType::RenameTrack:
        case CommandType::DeleteTrack:
            return editRecording(command, current);
        case CommandType::CreateRoom:
        case CommandType::JoinRoom:
        case CommandType::RenameRoom:
        case CommandType::ForgetRoom:
        case CommandType::LeaveRoom:
        case CommandType::SetPlayerName:
            return roomCommand(command, current);
        case CommandType::SetScreenTurned: {
            if (!settings_.onScreenTurned) return CommandStatus::Unsupported;
            screenTurned_ = command.flag;
            settings_.onScreenTurned(screenTurned_);
            current->node->device().setScreen(true, screenTurned_);
            saveSettings();
            return CommandStatus::Ok;
        }
        default:
            return current->node->device().apply(command);
    }
}

}  // namespace jamzero::node
