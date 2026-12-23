#include "jamzero/control/control.hpp"

#include <cmath>
#include <cstdlib>

#include "jamzero/dsp/stage_effect.hpp"
#include "jamzero/guitar/effect_table.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"

namespace jamzero::control {

const char* errorName(Error e) noexcept {
    switch (e) {
        case Error::None: return "none";
        case Error::UnknownId: return "unknown_id";
        case Error::InvalidArgument: return "invalid_argument";
        case Error::UnknownStream: return "unknown_stream";
        case Error::Unsupported: return "unsupported";
        case Error::Failed: return "failed";
        case Error::Overloaded: return "overloaded";
    }
    return "failed";
}

Result Result::from(domain::CommandStatus status) noexcept {
    using S = domain::CommandStatus;
    switch (status) {
        case S::Ok:
        case S::Clamped: return {status, Error::None};
        case S::InvalidArgument: return {status, Error::InvalidArgument};
        case S::UnknownStream: return {status, Error::UnknownStream};
        case S::Unsupported: return {status, Error::Unsupported};
        case S::Failed: return {status, Error::Failed};
        case S::Overloaded: return {status, Error::Overloaded};
    }
    return {status, Error::Failed};
}

std::shared_ptr<const domain::DeviceState> NodeTarget::state() {
    const auto current = host_.current();
    return current ? current->node->device().snapshot() : std::make_shared<const domain::DeviceState>();
}

domain::CommandStatus NodeTarget::submit(const domain::Command& command) { return controller_.submit(command); }

domain::DeviceCapabilities NodeTarget::capabilities() {
    const auto current = host_.current();
    return current ? current->node->device().capabilities() : domain::DeviceCapabilities{};
}

Health NodeTarget::health() {
    const auto current = host_.current();
    if (!current) return {};
    const network::NetworkStats net = current->node->session().stats();
    Health h;
    h.available = true;
    h.deadlineMisses = current->node->deadlineMisses();
    h.blocksDropped = net.blocksDropped;
    h.packetLossPercent = net.reportedPacketLoss * 100.0;
    h.activePeers = net.activePeers;
    h.activeStreams = net.activeStreams;
    return h;
}

namespace {

// "pre.3" -> zone and 1-based place; false if it is not that form
bool parsePlace(std::string_view address, domain::EffectZone& zone, int& place) {
    std::string_view rest;
    if (address.rfind("pre.", 0) == 0) {
        zone = domain::EffectZone::BeforeAmp;
        rest = address.substr(4);
    } else if (address.rfind("post.", 0) == 0) {
        zone = domain::EffectZone::AfterAmp;
        rest = address.substr(5);
    } else {
        return false;
    }
    if (rest.empty() || rest.size() > 3) return false;
    place = 0;
    for (char c : rest) {
        if (c < '0' || c > '9') return false;
        place = place * 10 + (c - '0');
    }
    return place >= 1;
}

template <typename List>
int findById(const List& list, std::string_view id) {
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

ParamDescription describeParam(const char* effect, const guitar::EffectParamInfo& p) {
    ParamDescription d{p.key ? p.key : "", p.name, p.unit, p.min, p.max, p.step, p.def, {}, guitar::paramNote(effect, p.key ? p.key : "")};
    if (p.labels) {
        const int count = static_cast<int>(std::lround((p.max - p.min) / p.step)) + 1;
        for (int k = 0; k < count; ++k) d.labels.push_back(p.labels[k]);
    }
    return d;
}

EffectDescription describeEffect(const guitar::EffectInfo& info) {
    EffectDescription e;
    e.id = info.id;
    e.name = info.name;
    const guitar::EffectNotes notes = guitar::effectNotes(info.id);
    e.description = notes.description;
    e.inspiredBy = notes.inspiredBy;
    for (int i = 0; i < info.paramCount; ++i) e.params.push_back(describeParam(info.id, info.params[i]));
    return e;
}

}  // namespace

int findEffect(const domain::DeviceState& state, std::string_view address) {
    domain::EffectZone zone{};
    int place = 0;
    if (parsePlace(address, zone, place)) {
        for (size_t i = 0; i < state.effects.size(); ++i) {
            const auto& e = state.effects[i];
            if (e.slot && e.zone == zone && e.position == place - 1) return static_cast<int>(i);
        }
        return -1;
    }
    if (address.rfind("stage:", 0) == 0) {
        const std::string_view type = address.substr(6);
        for (size_t i = 0; i < state.effects.size(); ++i) {
            const auto& e = state.effects[i];
            if (e.slot && !type.empty() && e.type == type) return static_cast<int>(i);
        }
        return -1;
    }
    for (size_t i = 0; i < state.effects.size(); ++i) {
        if (!state.effects[i].slot && state.effects[i].id == address) return static_cast<int>(i);
    }
    return -1;
}

std::string effectAddress(const domain::DeviceState& state, int row) {
    if (row < 0 || row >= static_cast<int>(state.effects.size())) return {};
    const auto& e = state.effects[static_cast<size_t>(row)];
    if (!e.slot) return e.id;
    return std::string(e.zone == domain::EffectZone::BeforeAmp ? "pre." : "post.") + std::to_string(e.position + 1);
}

bool findParam(const domain::DeviceState& state, std::string_view address, int& row, int& param) {
    const size_t dot = address.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= address.size()) return false;
    row = findEffect(state, address.substr(0, dot));
    if (row < 0) return false;
    const std::string_view key = address.substr(dot + 1);
    const auto& params = state.effects[static_cast<size_t>(row)].params;
    for (size_t i = 0; i < params.size(); ++i) {
        if (!params[i].key.empty() && params[i].key == key) {
            param = static_cast<int>(i);
            return true;
        }
    }
    return false;
}

int findPreset(const domain::DeviceState& state, std::string_view id) { return findById(state.presets, id); }
int findRoom(const domain::DeviceState& state, std::string_view id) { return findById(state.rooms, id); }
int findTrack(const domain::DeviceState& state, std::string_view id) { return findById(state.tracks, id); }

Description Api::describe() {
    Description d;
    d.capabilities = target_.capabilities();
    for (auto m : {domain::DeviceMode::Guitar, domain::DeviceMode::Audio, domain::DeviceMode::Monitor}) {
        if (d.capabilities.supportsMode(m)) d.modes.push_back(domain::deviceModeName(m));
    }
    for (int c = 0; c < static_cast<int>(guitar::CoreEffect::Count); ++c) {
        const bool amp = static_cast<guitar::CoreEffect>(c) == guitar::CoreEffect::Amp;
        EffectDescription e = describeEffect(amp ? guitar::ampKnobsInfo() : guitar::coreInfo(static_cast<guitar::CoreEffect>(c)));
        if (amp) {
            for (ParamDescription& p : e.params) p.hasDefault = false;
        }
        d.fixed.push_back(std::move(e));
    }
    for (const guitar::StageCategory& category : guitar::stageCategories()) {
        for (int t = 1; t < static_cast<int>(dsp::StageType::Count); ++t) {
            const auto type = static_cast<dsp::StageType>(t);
            if (!dsp::stageTypeBuilt(type)) continue;
            if (std::string(guitar::stageCategory(type).id) != category.id) continue;
            EffectDescription e = describeEffect(guitar::stageTypeInfo(type));
            e.category = category.id;
            e.categoryName = category.name;
            e.model = guitar::stageModelName(type);
            d.types.push_back(std::move(e));
        }
    }
    return d;
}

Result Api::setMode(std::string_view mode) {
    domain::DeviceMode m{};
    if (!domain::parseDeviceMode(std::string(mode).c_str(), m)) return Result::unknownId();
    return submit(domain::Command::changeMode(m));
}

Result Api::selectPreset(std::string_view id) {
    const int i = findPreset(*state(), id);
    return i < 0 ? Result::unknownId() : submit(domain::Command::selectPreset(i));
}

Result Api::selectRoom(std::string_view id) {
    const int i = findRoom(*state(), id);
    return i < 0 ? Result::unknownId() : submit(domain::Command::selectRoom(i));
}

Result Api::createRoom(std::string_view name) { return submit(domain::Command::createRoom(std::string(name))); }
Result Api::joinRoom(std::string_view code) { return submit(domain::Command::joinRoom(std::string(code))); }

Result Api::renameRoom(std::string_view id, std::string_view name) {
    const int i = findRoom(*state(), id);
    return i < 0 ? Result::unknownId() : submit(domain::Command::renameRoom(i, std::string(name)));
}

Result Api::forgetRoom(std::string_view id) {
    const int i = findRoom(*state(), id);
    return i < 0 ? Result::unknownId() : submit(domain::Command::forgetRoom(i));
}

Result Api::leaveRoom() { return submit(domain::Command::leaveRoom()); }
Result Api::setPlayerName(std::string_view name) { return submit(domain::Command::setPlayerName(std::string(name))); }
Result Api::setScreenTurned(bool turned) { return submit(domain::Command::setScreenTurned(turned)); }

Result Api::setVolume(float db) { return submit(domain::Command::setVolume(db)); }
Result Api::setMute(bool muted) { return submit(domain::Command::setMute(muted)); }
Result Api::setGain(float db) { return submit(domain::Command::setGain(db)); }
Result Api::setStreamGain(domain::StreamId stream, float db) { return submit(domain::Command::setStreamGain(stream, db)); }
Result Api::setStreamMute(domain::StreamId stream, bool muted) { return submit(domain::Command::setStreamMute(stream, muted)); }

Result Api::enableEffect(std::string_view effect, bool enabled) {
    const int row = findEffect(*state(), effect);
    return row < 0 ? Result::unknownId() : submit(domain::Command::setEffectEnabled(row, enabled));
}

Result Api::setParam(std::string_view param, float value) {
    int row = 0, index = 0;
    if (!findParam(*state(), param, row, index)) return Result::unknownId();
    return submit(domain::Command::setEffectParam(row, index, value));
}

Result Api::setEffectType(std::string_view effect, std::string_view type) {
    const int row = findEffect(*state(), effect);
    return row < 0 ? Result::unknownId() : submit(domain::Command::setEffectType(row, std::string(type)));
}

Result Api::moveEffect(std::string_view effect, int delta) {
    const int row = findEffect(*state(), effect);
    return row < 0 ? Result::unknownId() : submit(domain::Command::moveEffect(row, delta));
}

Result Api::savePreset() { return submit(domain::Command::savePreset()); }
Result Api::clonePreset(std::string_view name) { return submit(domain::Command::clonePreset(std::string(name))); }
Result Api::importPreset(std::string_view json) { return submit(domain::Command::importPreset(std::string(json))); }
Result Api::setModel(std::string_view path) { return submit(domain::Command::setModel(std::string(path))); }
Result Api::setCabinet(std::string_view path) { return submit(domain::Command::setCabinet(std::string(path))); }
Result Api::rescanLibrary() { return submit(domain::Command::rescanLibrary()); }

Result Api::playTrack(std::string_view id) {
    const int i = findTrack(*state(), id);
    return i < 0 ? Result::unknownId() : submit(domain::Command::playTrack(i));
}

Result Api::stopTrack() { return submit(domain::Command::stopTrack()); }
Result Api::seekTrack(int positionMs) { return submit(domain::Command::seekTrack(positionMs)); }
Result Api::setTrackLoop(bool loop) { return submit(domain::Command::setTrackLoop(loop)); }
Result Api::record(bool start) { return submit(domain::Command::record(start)); }

Result Api::renameTrack(std::string_view id, std::string_view name) {
    const int i = findTrack(*state(), id);
    return i < 0 ? Result::unknownId() : submit(domain::Command::renameTrack(i, std::string(name)));
}

Result Api::deleteTrack(std::string_view id) {
    const int i = findTrack(*state(), id);
    return i < 0 ? Result::unknownId() : submit(domain::Command::deleteTrack(i));
}

Result Api::setTuner(bool active) { return submit(domain::Command::setTuner(active)); }

}  // namespace jamzero::control
