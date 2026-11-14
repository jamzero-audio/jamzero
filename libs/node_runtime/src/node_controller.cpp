#include "audionode/node/node_controller.hpp"

#include "audionode/config/prepared_preset.hpp"

namespace audionode::node {

using domain::Command;
using domain::CommandStatus;
using domain::CommandType;

NodeController::NodeController(NodeHost& host, IAudioInput& input, network::IPacketTransport& transport,
                               const IClock& clock, ControllerSettings settings, metrics::TraceBuffer* trace)
    : host_(host), input_(input), transport_(transport), clock_(clock), settings_(std::move(settings)), trace_(trace) {}

bool NodeController::hasConfiguration() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return package_ != nullptr;
}

domain::DeviceMode NodeController::mode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mode_;
}

std::string NodeController::room() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return room_;
}

ControllerStats NodeController::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

std::shared_ptr<NodeInstance> NodeController::build(const config::LoadedPackage& package, domain::DeviceMode mode,
                                                    const std::string& room, int32_t presetIndex, std::string* error) {
    auto fail = [&](const std::string& msg) -> std::shared_ptr<NodeInstance> {
        if (error) *error = msg;
        return nullptr;
    };

    ModeOptions options;
    options.mode = mode;
    options.room = room;
    options.nodeId = settings_.nodeId;
    options.captureChannels = input_.channelCount();
    options.costUnit = settings_.costUnit;
    options.deadlineTicks = settings_.deadlineTicks;
    ModePlan plan;
    if (!buildModePlan(package, options, plan, error)) return nullptr;
    if (presetIndex >= 0) plan.config.presetIndex = presetIndex;

    auto instance = std::make_shared<NodeInstance>();
    instance->mode = mode;
    instance->room = room;
    instance->node = std::make_unique<AudioNode>(plan.config, transport_, input_, host_.output(), clock_, trace_);
    std::string err;
    if (!instance->node->prepare(&err)) return fail("audio graph: " + err);

    if (plan.guitarChain) {
        const uint32_t rate = package.config.audio.sampleRate;
        config::PreparedPreset prepared;
        if (!config::preparePreset(*source_, package, static_cast<size_t>(plan.config.presetIndex), prepared, &err)) {
            return fail("preset: " + err);
        }
        instance->chain = std::make_unique<guitar::GuitarChain>();
        instance->chain->prepare(rate, package.config.audio.blockFrames);
        if (!config::installPreset(*instance->chain, std::move(prepared), rate, &err)) return fail("preset: " + err);
        if (!instance->node->bus().swapInputProcessor(kLocalInputId, instance->chain.get())) {
            return fail("cannot attach the guitar chain");
        }
    }
    if (!instance->node->start()) return fail("cannot start the network session");
    return instance;
}

void NodeController::carryState(const domain::DeviceState& previous, domain::Device& next) {
    const auto now = next.snapshot();
    if (previous.volumeDb != now->volumeDb) next.apply(Command::setVolume(previous.volumeDb));
    if (previous.muted != now->muted) next.apply(Command::setMute(previous.muted));
    if (previous.inputGainDb != now->inputGainDb) next.apply(Command::setGain(previous.inputGainDb));
    for (const auto& s : previous.streams) {
        if (const auto* target = now->findStream(s.id)) {
            if (s.gainDb != target->gainDb) next.apply(Command::setStreamGain(s.id, s.gainDb));
            if (s.muted != target->muted) next.apply(Command::setStreamMute(s.id, s.muted));
        }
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
    if (settings_.store && !host_.current() && settings_.store->load(saved)) {
        if (saved.hasMode && !settings_.overrideMode) {
            mode = saved.mode;
            restored = true;
        }
        if (saved.hasRoom && (saved.room.empty() || next->config.findRoom(saved.room))) {
            room = saved.room;
            restored = true;
        }
        const int32_t savedPreset = saved.presetId.empty() ? -1 : next->config.presetIndex(saved.presetId);
        if (savedPreset >= 0) {
            presetIndex = savedPreset;
            restored = true;
        }
    }

    // build() reads preset files through source_, so the candidate source is installed first and restored on failure
    std::shared_ptr<config::IFileSource> previousSource = source_;
    source_ = source;
    std::string err;
    auto instance = build(*next, mode, room, presetIndex, &err);
    if (!instance && restored) {
        // A saved choice that no longer builds must not keep the device from starting: fall back to the package
        mode = settings_.overrideMode ? settings_.mode : next->config.mode;
        room = next->config.aoo.autoJoin ? next->config.aoo.room : std::string();
        instance = build(*next, mode, room, next->config.presetIndex(next->config.activePresetId), &err);
    }
    if (!instance) {
        source_ = previousSource;
        return fail(err);
    }

    // Keep what the user adjusted (volume, mute, gains) across a re-import
    if (const auto previous = host_.current()) carryState(*previous->node->device().snapshot(), instance->node->device());

    package_ = std::move(next);
    mode_ = mode;
    room_ = room;
    lastError_.clear();
    ++stats_.imports;
    host_.activate(instance);
    host_.collectRetired();
    return true;
}

CommandStatus NodeController::rebuild(domain::DeviceMode mode, const std::string& room) {
    const auto previous = host_.current();
    if (!previous || !package_) return CommandStatus::Unsupported;
    const auto snapshot = previous->node->device().snapshot();

    std::string err;
    auto instance = build(*package_, mode, room, snapshot->presetIndex, &err);
    if (!instance) {
        lastError_ = err;
        ++stats_.failedCommands;
        return CommandStatus::Failed;
    }
    carryState(*snapshot, instance->node->device());
    mode_ = mode;
    room_ = room;
    lastError_.clear();
    host_.activate(instance);
    host_.collectRetired();
    return CommandStatus::Ok;
}

CommandStatus NodeController::selectPreset(const Command& command) {
    const auto current = host_.current();
    if (!current || !package_) return CommandStatus::Unsupported;
    if (command.index < 0 || static_cast<size_t>(command.index) >= package_->presets.size()) return CommandStatus::InvalidArgument;

    if (current->chain) {
        std::string err;
        config::PreparedPreset prepared;
        if (!config::preparePreset(*source_, *package_, static_cast<size_t>(command.index), prepared, &err) ||
            !config::installPreset(*current->chain, std::move(prepared), package_->config.audio.sampleRate, &err)) {
            lastError_ = err;
            ++stats_.failedCommands;
            return CommandStatus::Failed;
        }
    }
    ++stats_.presetChanges;
    return current->node->device().apply(command);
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
            if (command.index < 0 || static_cast<size_t>(command.index) >= package_->config.rooms.size()) {
                return CommandStatus::InvalidArgument;
            }
            const std::string& id = package_->config.rooms[static_cast<size_t>(command.index)].id;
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
        default:
            return current->node->device().apply(command);
    }
}

}  // namespace audionode::node
