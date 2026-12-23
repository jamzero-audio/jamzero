#include "jamzero/node/audio_node.hpp"

#include "jamzero/network/profiling.hpp"

#include "jamzero/crypto/crypto.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>

#include <algorithm>
#include <cstring>

namespace jamzero::node {

namespace {
uint64_t steadyNowNs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
}  // namespace

using metrics::EventType;

AudioNode::AudioNode(NodeConfig config, network::IPacketTransport& transport, IAudioInput& input,
                     IAudioOutput& output, const IClock& clock, metrics::TraceBuffer* trace)
    : config_(std::move(config)),
      transport_(transport),
      input_(input),
      output_(output),
      clock_(clock),
      trace_(trace),
      cost_(config_.costRecorderCapacity) {}

AudioNode::~AudioNode() = default;

bool AudioNode::prepare(std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };

    if (config_.blockFrames == 0 || config_.sampleRate == 0) return fail("invalid audio format");
    if (config_.captureChannels != input_.channelCount()) return fail("capture channel count mismatch");

    std::string busError;
    if (!bus_.configure(config_.routing, config_.sampleRate, config_.blockFrames, &busError)) {
        return fail("routing: " + busError);
    }

    auto findInput = [&](audiobus::StreamId id) -> const audiobus::InputSpec* {
        for (const auto& in : config_.routing.inputs) {
            if (in.id == id) return &in;
        }
        return nullptr;
    };

    for (const auto& li : config_.localInputs) {
        const auto* spec = findInput(li.busInputId);
        if (!spec || spec->origin != audiobus::InputOrigin::Local) return fail("local input map: bad bus input");
        const uint32_t taken = li.captureChannels == 0 ? spec->channels : li.captureChannels;
        if (taken > spec->channels || li.firstChannel + taken > config_.captureChannels) return fail("local input map: channel range");
    }
    if (config_.trackInputId != 0) {
        const auto* spec = findInput(config_.trackInputId);
        if (!spec || spec->origin != audiobus::InputOrigin::Local || spec->channels != 2 || spec->sendToNetwork) {
            return fail("track input: must be a stereo local bus input that is not sent to the network");
        }
    }
    if (config_.tunerInputId != 0) {
        const LocalInputMap* map = nullptr;
        for (const auto& li : config_.localInputs) {
            if (li.busInputId == config_.tunerInputId) map = &li;
        }
        if (!map) return fail("tuner input: must be a local input");
        tunerChannel_ = map->firstChannel;
        tuner_ = std::make_unique<tuner::TunerEngine>();
        if (!tuner_->prepare(config_.sampleRate)) return fail("tuner: unsupported sample rate");
    }
    for (const auto& rs : config_.receiveStreams) {
        const auto* spec = findInput(rs.busInputId);
        if (!spec || spec->origin != audiobus::InputOrigin::Network || spec->channels != rs.channels) {
            return fail("receive stream: bad bus input");
        }
    }
    for (const auto& ss : config_.sendStreams) {
        const auto* spec = findInput(ss.busInputId);
        if (!spec || spec->origin != audiobus::InputOrigin::Local || !spec->sendToNetwork) {
            return fail("send stream: bus input must be a local input with sendToNetwork");
        }
        if (ss.channels > spec->channels || (ss.channels != 0 && ss.channels != spec->channels && ss.channels != 1)) {
            return fail("send stream: channel count (the input's, or 1 for its mean)");
        }
    }

    // A room with a code is encrypted end to end: only its members (who hold the code) can read or inject anything, the room
    // server and relays included. The members find each other by the code's public tag, never by the code.
    std::string networkRoom = config_.discovery.room;
    if (!config_.discovery.room.empty() && !config_.discovery.code.empty()) {
        network::RoomSecurityConfig sc;
        sc.code = config_.discovery.code;
        sc.port = config_.discovery.port;
        std::array<uint8_t, 32> secret = config_.discovery.deviceSecret;
        if (std::all_of(secret.begin(), secret.end(), [](uint8_t b) { return b == 0; })) crypto::randomBytes(secret.data(), secret.size());
        sc.memberId = network::memberIdFor(secret.data(), sc.code);
        crypto::wipe(secret.data(), secret.size());
        uint16_t tag = 0;
        if (!network::roomTagForCode(sc.code, tag)) return fail("room code: 12 hexadecimal digits");
        if (config_.discovery.paths) makePaths();
        secure_ = std::make_unique<network::SecureRoom>(sc, baseTransport(), config_.discovery.securityThread);
        if (!secure_->valid()) return fail("room security could not start");
        char name[16];
        std::snprintf(name, sizeof(name), "z%04x", static_cast<unsigned>(tag));
        networkRoom = name;
    }

    if (!paths_ && config_.discovery.paths && !config_.discovery.room.empty()) makePaths();
    network::AooSessionConfig aoo = config_.aoo;
    aoo.nodeId = config_.nodeId;
    aoo.sampleRate = config_.sampleRate;
    aoo.blockFrames = config_.blockFrames;
    session_ = std::make_unique<network::AooSession>(aoo, netTransport(), trace_, &clock_);

    std::string sessionError;
    for (const auto& ss : config_.sendStreams) {
        const auto* spec = findInput(ss.busInputId);
        if (!session_->addSendStream(ss.aooStreamId, ss.channels == 0 ? spec->channels : ss.channels, &sessionError)) return fail(sessionError);
        for (const auto& d : ss.destinations) {
            if (!session_->addDestination(ss.aooStreamId, d.peer, d.remoteSinkId)) return fail("addDestination failed");
        }
    }
    for (const auto& rs : config_.receiveStreams) {
        if (!session_->addReceiveStream(rs.sinkId, rs.channels, &sessionError)) return fail(sessionError);
    }
    uint32_t instance = config_.discovery.instance;
    if (instance == 0) instance = static_cast<uint32_t>(clock_.cycles() * 2654435761u) | 1u;
    if (config_.clockSync) {
        clockSync_ = std::make_unique<network::ClockSync>(config_.clockInstance != 0 ? config_.clockInstance : instance);
        clockStatus_ = clockSync_->status();
    }
    if (!config_.discovery.room.empty()) {
        discovery_ = std::make_unique<network::LanDiscovery>(instance, networkRoom, config_.discovery.localSinks, 1000, 3000,
                                                             config_.discovery.playerName);
        // Across networks: the room's AoO group on the room server; the name in the group only has to be unique there
        network::RoomServerConfig rs;
        if (!config_.discovery.server.empty() && network::RoomServerClient::available() &&
            network::parseRoomServer(config_.discovery.server, rs.host, rs.port)) {
            char suffix[16];
            std::snprintf(suffix, sizeof(suffix), "-%08x", static_cast<unsigned>(instance));
            rs.room = "jamzero-" + networkRoom;
            // In an encrypted room the server learns the tag and an instance, nothing else (the name travels encrypted)
            rs.user = secure_ ? std::string("member") + suffix : config_.discovery.playerName + suffix;
            rs.localPort = config_.discovery.port;
            roomServer_ = std::make_unique<network::RoomServerClient>(rs, transport_);
        }
    }

    // Planar scratch buffers; the audio path never allocates
    const uint32_t frames = config_.blockFrames;
    const uint32_t outChannels = std::max<uint32_t>(output_.channelCount(), 1u);
    captureStorage_.assign(static_cast<size_t>(config_.captureChannels) * frames, 0.0f);
    capturePtrs_.resize(config_.captureChannels);
    for (uint32_t c = 0; c < config_.captureChannels; ++c) {
        capturePtrs_[c] = captureStorage_.data() + static_cast<size_t>(c) * frames;
    }
    rxStorage_.assign(static_cast<size_t>(kMaxChannels) * frames, 0.0f);
    rxPtrs_.resize(kMaxChannels);
    for (uint32_t c = 0; c < kMaxChannels; ++c) rxPtrs_[c] = rxStorage_.data() + static_cast<size_t>(c) * frames;
    silenceStorage_.assign(static_cast<size_t>(kMaxChannels) * frames, 0.0f);
    silencePtrs_.resize(kMaxChannels);
    for (uint32_t c = 0; c < kMaxChannels; ++c) silencePtrs_[c] = silenceStorage_.data() + static_cast<size_t>(c) * frames;
    localStorage_.assign(static_cast<size_t>(kMaxChannels) * frames, 0.0f);
    localPtrs_.resize(kMaxChannels);
    for (uint32_t c = 0; c < kMaxChannels; ++c) localPtrs_[c] = localStorage_.data() + static_cast<size_t>(c) * frames;
    sendStorage_.assign(static_cast<size_t>(2) * frames, 0.0f);
    sendPtrs_.assign({sendStorage_.data(), sendStorage_.data() + frames});
    sendMixGain_.assign(config_.sendStreams.size(), 0.0f);
    trackStorage_.assign(static_cast<size_t>(2) * frames, 0.0f);
    trackPtrs_.resize(2);
    for (uint32_t c = 0; c < 2; ++c) trackPtrs_[c] = trackStorage_.data() + static_cast<size_t>(c) * frames;
    outStorage_.assign(static_cast<size_t>(outChannels) * frames, 0.0f);
    outPtrs_.resize(outChannels);
    for (uint32_t c = 0; c < outChannels; ++c) outPtrs_[c] = outStorage_.data() + static_cast<size_t>(c) * frames;

    // Device state mirrors the routing graph
    domain::DeviceState state;
    state.playerName = config_.playerName;
    state.roomsEditable = config_.roomsEditable;
    state.mode = config_.mode;
    state.presets = config_.presets;
    state.presetIndex = config_.presetIndex;
    state.rooms = config_.rooms;
    state.roomIndex = config_.roomIndex;
    state.volumeDb = config_.routing.masterGainDb;
    for (const auto& in : config_.routing.inputs) {
        state.streams.push_back(domain::StreamState{in.id, in.name, in.gainDb, in.muted, in.origin == audiobus::InputOrigin::Network, true});
    }
    // A slot of a local-network room is empty until a member takes it
    slotNames_.assign(config_.discovery.slotInputs.size(), std::string());
    for (size_t i = 0; i < config_.discovery.slotInputs.size(); ++i) {
        for (auto& s : state.streams) {
            if (s.id != config_.discovery.slotInputs[i] || s.id == 0) continue;
            s.present = false;
            slotNames_[i] = s.name;
        }
    }
    if (tuner_) {
        state.tuner.available = true;
        state.tuner.referenceHz = tuner_->referenceHz();
    }
    device_ = std::make_unique<domain::Device>(std::move(state));
    device_->addListener([this](const domain::Command& c, const domain::DeviceState& s) { applyCommand(c, s); });

    prepared_ = true;
    return true;
}

bool AudioNode::start() {
    if (!prepared_) return false;
    return session_->start();  // the room server client starts from the network thread (see networkPump)
}

void AudioNode::stop() {
    if (roomServer_) roomServer_->stop();  // leaves the group now: the next instance joins under the same name
    if (session_) session_->stop();
}

network::RoomServerStatus AudioNode::roomServerStatus() const {
    return roomServer_ ? roomServer_->status() : network::RoomServerStatus{};
}

void AudioNode::applyCommand(const domain::Command& command, const domain::DeviceState& state) {
    using domain::CommandType;
    const uint32_t block = static_cast<uint32_t>(blockIndex_);
    switch (command.type) {
        case CommandType::SetVolume:
            bus_.setMasterGainDb(state.volumeDb);
            break;
        case CommandType::SetMute:
            bus_.setMasterMuted(state.muted || state.tuner.active);
            break;
        case CommandType::SetTuner:
            // The tuner is silent to the player and to the room, and listens to the capture before any gain or effect
            if (tuner_) tuner_->setActive(state.tuner.active);
            tuning_.store(state.tuner.active, std::memory_order_relaxed);
            bus_.setMasterMuted(state.muted || state.tuner.active);
            break;
        case CommandType::SetGain:
            if (config_.inputTrimStream != 0) bus_.setInputGainDb(config_.inputTrimStream, state.inputGainDb);
            break;
        case CommandType::SetStreamGain:
        case CommandType::SetStreamMute:
            if (const auto* s = state.findStream(command.streamId)) {
                bus_.setInputGainDb(s->id, s->gainDb);
                bus_.setInputMuted(s->id, s->muted);
            }
            break;
        case CommandType::SelectPreset:
            if (trace_) {
                trace_->record(EventType::PRESET_CHANGE, clock_.nowNs(), config_.nodeId, block, metrics::kNoStream,
                               static_cast<uint32_t>(command.index));
            }
            break;
        case CommandType::SelectRoom:
            if (trace_) {
                trace_->record(EventType::ROOM_CHANGE, clock_.nowNs(), config_.nodeId, block, metrics::kNoStream,
                               static_cast<uint32_t>(command.index));
            }
            break;
        case CommandType::SetEffectEnabled:
        case CommandType::SetEffectParam:
        case CommandType::SetEffectType:
        case CommandType::SavePreset:
        case CommandType::ClonePreset:
        case CommandType::SetModel:
        case CommandType::SetCabinet:
        case CommandType::RescanLibrary:
        case CommandType::ImportPreset:
        case CommandType::MoveEffect:
            break;  // the node controller applies these to the guitar chain and the package
        case CommandType::PlayTrack:
        case CommandType::StopTrack:
        case CommandType::SeekTrack:
        case CommandType::SetTrackLoop:
        case CommandType::Record:
        case CommandType::RenameTrack:
        case CommandType::DeleteTrack:
            break;  // the node controller drives the track player and the recorder
        case CommandType::ChangeMode:
            break;  // mode specific graphs are introduced with the configuration milestone
        case CommandType::CreateRoom:
        case CommandType::JoinRoom:
        case CommandType::RenameRoom:
        case CommandType::ForgetRoom:
        case CommandType::LeaveRoom:
        case CommandType::SetPlayerName:
        case CommandType::SetScreenTurned:
            break;  // the node controller keeps the rooms, the player name and the screen
    }
}

void AudioNode::processAudioBlock() noexcept {
    const uint32_t frames = config_.blockFrames;
    const uint32_t block = static_cast<uint32_t>(blockIndex_);
    const uint64_t position = blockIndex_ * frames;
    const uint64_t ts = clock_.nowNs();
    const uint64_t c0 = clock_.cycles();

    if (trace_) {
        trace_->record(EventType::AUDIO_DMA_READY, ts, config_.nodeId, block);
        trace_->record(EventType::AUDIO_PROCESS_BEGIN, ts, config_.nodeId, block, metrics::kNoStream, 0, 0, c0);
    }

    // 1. Capture
    AudioBlock capture{capturePtrs_.data(), config_.captureChannels, frames, position};
    input_.read(capture);
    // The cost is the processing only: on a device the read and the write wait for the DMA, which paces the loop and is
    // not late (a block whose read waited a little longer would otherwise count as a missed deadline)
    const uint64_t processBegin = clock_.cycles();

    // 1b. Tuner: a ring write while it is on, nothing otherwise
    if (tuner_) tuner_->push(capturePtrs_[tunerChannel_], frames);

    // 2. Remote audio from the bounded receive queues
    for (const auto& rs : config_.receiveStreams) {
        AudioBlock rb{rxPtrs_.data(), rs.channels, frames, position};
        bool valid = false;
        if (session_->popReceiveBlock(rs.sinkId, rb, valid) && valid) {
            bus_.submitInput(rs.busInputId, ConstAudioBlock(rb));
        }
    }
    // The network thread makes the next received blocks while this one is processed: made when packets arrived (or after
    // the block), they were late now and then, depending on the phase between the two nodes' blocks
    if (!config_.receiveStreams.empty()) transport_.wake();

    // 3. Local audio
    for (const auto& li : config_.localInputs) {
        const uint32_t channels = [&] {
            for (const auto& in : config_.routing.inputs) {
                if (in.id == li.busInputId) return in.channels;
            }
            return uint32_t{0};
        }();
        const uint32_t taken = li.captureChannels == 0 ? channels : li.captureChannels;
        if (taken >= channels) {
            bus_.submitInput(li.busInputId, ConstAudioBlock(capturePtrs_.data() + li.firstChannel, channels, frames, position));
            continue;
        }
        // A mono guitar into a stereo input: the last capture channel fills the others
        for (uint32_t c = 0; c < channels; ++c) {
            std::memcpy(localPtrs_[c], capturePtrs_[li.firstChannel + std::min(c, taken - 1)], frames * sizeof(float));
        }
        bus_.submitInput(li.busInputId, ConstAudioBlock(localPtrs_.data(), channels, frames, position));
    }

    // 3b. Backing track: silence while nothing plays
    if (trackSource_ && config_.trackInputId != 0) {
        AudioBlock tb{trackPtrs_.data(), 2, frames, position};
        trackSource_->read(tb);
        bus_.submitInput(config_.trackInputId, ConstAudioBlock(tb));
    }

    // 4. Mix, then queue local streams for the network (never the mixed remote audio)
    AudioBlock out{outPtrs_.data(), static_cast<uint32_t>(outPtrs_.size()), frames, position};
    bus_.process(out);
    for (size_t s = 0; s < config_.sendStreams.size(); ++s) {
        const SendStreamConfig& ss = config_.sendStreams[s];
        ConstAudioBlock processed;
        if (!bus_.processedInput(ss.busInputId, processed)) continue;
        // While tuning, the room hears silence instead of the guitar
        if (tuning_.load(std::memory_order_relaxed)) {
            processed = ConstAudioBlock(silencePtrs_.data(), processed.channelCount, processed.frames, processed.samplePosition);
        } else if (ss.channels == 1 && processed.channelCount > 1) {
            // A mono stream from a stereo input: the mean of the first two channels
            for (uint32_t i = 0; i < processed.frames; ++i) sendPtrs_[0][i] = 0.5f * (processed.channels[0][i] + processed.channels[1][i]);
            processed = ConstAudioBlock(sendPtrs_.data(), 1, processed.frames, processed.samplePosition);
        }
        if (ss.channels != 0) processed.channelCount = std::min(processed.channelCount, ss.channels);
        processed.channelCount = std::min<uint32_t>(processed.channelCount, 2);
        // The track player goes into the stream at the level it has locally, ramped over the block like the bus's fader
        ConstAudioBlock mix;
        float target = 0.0f;
        if (ss.mixInputId != 0 && bus_.processedInput(ss.mixInputId, mix) && bus_.inputFaderGain(ss.mixInputId, target) &&
            (target > 0.0f || sendMixGain_[s] > 0.0f) && mix.frames == processed.frames && mix.channelCount > 0) {
            const uint32_t n = processed.channelCount;
            for (uint32_t c = 0; c < n; ++c) {
                if (processed.channels[c] != sendPtrs_[c]) std::memcpy(sendPtrs_[c], processed.channels[c], processed.frames * sizeof(float));
            }
            const float* ml = mix.channels[0];
            const float* mr = mix.channelCount > 1 ? mix.channels[1] : ml;
            const float g0 = sendMixGain_[s];
            const float step = (target - g0) / static_cast<float>(processed.frames);
            for (uint32_t i = 0; i < processed.frames; ++i) {
                const float g = g0 + step * static_cast<float>(i + 1);
                if (n == 1) {
                    sendPtrs_[0][i] += 0.5f * (ml[i] + mr[i]) * g;
                } else {
                    sendPtrs_[0][i] += ml[i] * g;
                    sendPtrs_[1][i] += mr[i] * g;
                }
            }
            processed = ConstAudioBlock(sendPtrs_.data(), n, processed.frames, processed.samplePosition);
        }
        sendMixGain_[s] = target;
        session_->pushSendBlock(ss.aooStreamId, processed);
    }
    // The network thread sends these blocks now, not at its next poll
    if (!config_.sendStreams.empty()) transport_.wake();

    // 5. Playback
    const uint64_t processEnd = clock_.cycles();
    output_.write(ConstAudioBlock(out));

    const uint64_t c1 = clock_.cycles();
    const uint64_t cost = processEnd - processBegin;
    cost_.add(static_cast<double>(cost));
    if (config_.deadlineTicks != 0 && cost > config_.deadlineTicks) deadlineMisses_.add();
    if (trace_) {
        const uint64_t te = clock_.nowNs();
        trace_->record(EventType::DAC_BUFFER_COMMIT, te, config_.nodeId, block);
        trace_->record(EventType::AUDIO_PROCESS_END, te, config_.nodeId, block, metrics::kNoStream, 0, 0, c1);
    }
    ++blockIndex_;
}

void AudioNode::serviceTuner() {
    if (!tuner_ || !device_) return;
    tuner::TunerReading r;
    if (!tuner_->service(r)) return;
    domain::TunerState state;
    state.voiced = r.voiced;
    state.note = r.note;
    state.octave = r.octave;
    state.cents = r.cents;
    state.frequencyHz = r.frequencyHz;
    device_->setTunerReading(state);
}

void AudioNode::setPlayerName(const std::string& name) {
    std::lock_guard<std::mutex> lock(nameMutex_);
    pendingName_ = name;
    nameChanged_.store(true, std::memory_order_release);
}

int64_t AudioNode::clockUs(uint64_t ntp) {
    if (clockBaseNtp_ == 0) clockBaseNtp_ = ntp & ~uint64_t(0xFFFFFFFFu);
    if (ntp >= clockBaseNtp_) return static_cast<int64_t>(network::AooSession::microsFromNtp(ntp - clockBaseNtp_));
    return -static_cast<int64_t>(network::AooSession::microsFromNtp(clockBaseNtp_ - ntp));
}

network::ClockSyncStatus AudioNode::clockStatus() const {
    std::lock_guard<std::mutex> lock(clockStatusMutex_);
    return clockStatus_;
}

void AudioNode::networkPump(uint64_t ntpNow) {
    if (!session_) return;
    lastNtp_ = ntpNow;
    uint64_t aooNow = ntpNow;
    pumpCalls_.fetch_add(1, std::memory_order_relaxed);
    const bool profiled = network::profiling();
    uint64_t t0 = profiled ? steadyNowNs() : 0;
    // Adds the time since t0 to a part and starts the next one
    auto lap = [&](PumpPart part) {
        if (!profiled) return;
        const uint64_t t = steadyNowNs();
        pumpNs_[part].fetch_add(t - t0, std::memory_order_relaxed);
        t0 = t;
    };
    // Housekeeping (clock pings, security, room server, discovery, connection state) at most every 2 ms: their deadlines are tens
    // of milliseconds or more, and the network thread pumps twice a block (on the P4 they cost about 50 us per pump)
    constexpr uint64_t kHousekeepingNtp = static_cast<uint64_t>(0.002 * 4294967296.0);
    const bool housekeeping = ntpNow - lastHousekeepingNtp_ >= kHousekeepingNtp || lastHousekeepingNtp_ == 0;
    if (housekeeping) lastHousekeepingNtp_ = ntpNow;
    if (clockSync_) {
        const int64_t now = clockUs(ntpNow);
        if (housekeeping) {
            // Pings go to every node whose audio we hear (local network, room server, fixed addresses alike)
            network::Endpoint peers[network::ClockSync::kMaxPeers];
            const size_t count = session_->heardPeers(peers, network::ClockSync::kMaxPeers);
            clockSync_->pump(now, peers, count, netTransport());
            if (std::unique_lock<std::mutex> lock(clockStatusMutex_, std::try_to_lock); lock.owns_lock()) clockStatus_ = clockSync_->status();
        }
        const int64_t aooUs = clockSync_->aooTimeUs(now);
        aooNow = clockBaseNtp_ + network::AooSession::ntpFromMicros(static_cast<uint64_t>(aooUs > 0 ? aooUs : 0));
    }
    lap(PumpClock);
    session_->pump(aooNow);
    lap(PumpSession);
    if (!housekeeping) return;
    if (secure_) {
        // Handshakes, keys and beacons; beacons also go to the members met through the room server
        network::Endpoint members[8];
        const size_t count = roomServer_ ? roomServer_->members(members, 8) : 0;
        secure_->pump(network::AooSession::microsFromNtp(ntpNow) / 1000, members, count);
    }
    lap(PumpSecurity);
    if (roomServer_) {
        // Started here, not in start(), once the node's socket is open: the client opens sockets of its own, and on the P4 the
        // audio starts before the network stack (a socket opened before lwIP is initialized asserts)
        if (!roomServerStarted_ && transport_.ready()) {
            roomServerStarted_ = true;
            roomServer_->start();  // its thread connects in the background; the local network works meanwhile
        }
        roomServer_->pump(network::AooSession::secondsFromNtp(ntpNow));
    }
    lap(PumpRoomServer);
    if (discovery_) {
        if (nameChanged_.exchange(false, std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(nameMutex_);
            discovery_->setName(pendingName_);
        }
        const uint64_t nowMs = network::AooSession::microsFromNtp(ntpNow) / 1000;
        // Our IPv6 paths: the public address the room server saw (behind NAT66 the only one a member can reach), then the
        // platform's own global addresses
        bool addressesDirty = false;
        if (addressesChanged_.exchange(false, std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(addressesMutex_);
            platformAddresses_ = pendingAddresses_;
            addressesDirty = true;
        }
        if (roomServer_ && nowMs >= nextPublicCheckMs_) {
            nextPublicCheckMs_ = nowMs + 1000;
            network::Endpoint e;
            const bool has = roomServer_->publicIpv6(e);
            if (has) e.port = config_.discovery.port;  // the node's UDP port (ASSUMED kept by a NAT66)
            if (has != hasPublicV6_ || (has && e != publicV6_)) {
                hasPublicV6_ = has;
                publicV6_ = e;
                addressesDirty = true;
            }
        }
        if (addressesDirty) {
            std::vector<network::Endpoint> all;
            if (hasPublicV6_) all.push_back(publicV6_);
            for (const auto& p : platformAddresses_) {
                if (std::find(all.begin(), all.end(), p) == all.end()) all.push_back(p);
            }
            discovery_->setAddresses(all);
        }
        if (paths_) {
            paths_->pump(static_cast<int64_t>(network::AooSession::microsFromNtp(ntpNow)));
            if (std::unique_lock<std::mutex> lock(pathStatusMutex_, std::try_to_lock); lock.owns_lock()) {
                network::PathSelector::MemberStatus st[network::PathSelector::kMaxMembers];
                const size_t k = paths_->status(st, network::PathSelector::kMaxMembers);
                pathStatus_.clear();  // capacity reserved at prepare(): no allocation
                for (size_t i = 0; i < k; ++i) {
                    if (st[i].paths > 1) pathStatus_.push_back(st[i]);
                }
            }
        }
        uint8_t announce[network::kLanAnnounceMaxBytes];
        const size_t n = discovery_->announceDue(nowMs, announce, sizeof(announce));
        if (n > 0) {
            // To the local network, and to the members met through the room server directly, through the path its handshake
            // opened; encrypted once for all of them in an encrypted room
            network::Endpoint to[9];
            to[0] = network::Endpoint{0xFFFFFFFFu, config_.discovery.port};
            const size_t count = 1 + (roomServer_ ? roomServer_->members(to + 1, 8) : 0);
            if (secure_) {
                secure_->sendToAll(announce, static_cast<uint32_t>(n), to, count);
            } else {
                for (size_t i = 0; i < count; ++i) baseTransport().sendPacket(announce, static_cast<uint32_t>(n), to[i]);
            }
        }
        network::LanDiscovery::Event event;
        while (discovery_->expire(nowMs, event)) applyDiscovery(event);
    }

    // Connection state is derived from the AoO session at a low rate (about every 100 ms)
    if (++pumpsSinceConnectionCheck_ >= 40) {
        pumpsSinceConnectionCheck_ = 0;
        const network::NetworkStats s = session_->stats();
        domain::ConnectionState state = domain::ConnectionState::Disconnected;
        if (session_->isStarted()) {
            if (linkUp_ && !linkUp_()) state = domain::ConnectionState::NoLink;  // nobody can be reached: no point waiting
            else state = (s.activeStreams > 0 || s.activePeers > 0) ? domain::ConnectionState::Connected : domain::ConnectionState::Connecting;
        }
        device_->setConnectionState(state);
    }
    lap(PumpDiscovery);
}

AudioNode::PumpProfile AudioNode::pumpProfile() const {
    PumpProfile p;
    for (uint32_t i = 0; i < kPumpParts; ++i) p.ns[i] = pumpNs_[i].load(std::memory_order_relaxed);
    p.calls = pumpCalls_.load(std::memory_order_relaxed);
    return p;
}

void AudioNode::networkSend() {
    if (session_) session_->sendPending();
}

void AudioNode::onPacket(const uint8_t* data, uint32_t size, const network::Endpoint& received, uint64_t ntpNow) {
    // Path probes are answered and taken here (plain in an encrypted room too); a datagram that came on one of a member's
    // other paths goes up as from the member's identity
    network::Endpoint from = received;
    if (paths_) {
        const uint64_t at = ntpNow != 0 ? ntpNow : lastNtp_;
        if (paths_->onDatagram(data, size, from, static_cast<int64_t>(network::AooSession::microsFromNtp(at)))) return;
    }
    if (secure_) {
        // Encrypted room: envelopes are opened and dispatched, security datagrams go to the engine, the room server's own
        // messages to its client, and nothing else gets in (a plain AoO packet, an announce or a clock ping is dropped)
        if (network::isEnvelope(data, size) || network::isSecurityDatagram(data, size)) {
            const uint64_t at = ntpNow != 0 ? ntpNow : lastNtp_;
            size_t n = 0;
            const auto r = secure_->receive(data, size, from, network::AooSession::microsFromNtp(at) / 1000,
                                            opened_, sizeof(opened_), n);
            if (r == network::SecureRoom::Inbound::Opened && !network::isEnvelope(opened_, n) && !network::isSecurityDatagram(opened_, n)) {
                dispatch(opened_, static_cast<uint32_t>(n), from, ntpNow);
            }
            return;
        }
        if (roomServer_ && roomServer_->handlePacket(data, size, from)) return;
        size_t n = 0;
        secure_->receive(data, size, from, 0, opened_, 0, n);  // counted as dropped plaintext
        return;
    }
    dispatch(data, size, from, ntpNow);
}

// A datagram from a member (opened if the room is encrypted): the clock, the room announces or AoO
void AudioNode::dispatch(const uint8_t* data, uint32_t size, const network::Endpoint& from, uint64_t ntpNow) {
    if (network::isClockDatagram(data, size)) {
        const uint64_t at = ntpNow != 0 ? ntpNow : lastNtp_;
        if (clockSync_ && at != 0) clockSync_->onDatagram(data, size, from, clockUs(at), netTransport());
        return;
    }
    if (network::isLanAnnounce(data, size)) {
        network::LanAnnounce announce;
        network::LanDiscovery::Event events[network::LanDiscovery::kMaxEventsPerAnnounce];
        if (discovery_ && network::decodeLanAnnounce(data, size, announce)) {
            const uint64_t nowMs = network::AooSession::microsFromNtp(lastNtp_) / 1000;
            const size_t n = discovery_->onAnnounce(announce, from, nowMs, events);
            for (size_t i = 0; i < n; ++i) applyDiscovery(events[i]);
            // A member's other paths: only for one in a slot (an announce of another room, or one with no slot, adds nothing)
            if (paths_ && discovery_->isMember(from)) paths_->setPaths(from, announce.addresses.data(), announce.addresses.size());
        }
        return;  // never handed to AoO
    }
    if (!secure_ && roomServer_ && roomServer_->handlePacket(data, size, from)) return;  // the room server and its peers
    if (session_) session_->onPacket(data, size, from);
}

bool AudioNode::securityStatus(network::SecureRoomStatus& out) const {
    if (!secure_) return false;
    out = secure_->status();
    return true;
}

// Our stream follows the sink each member reserved for us (receiving needs nothing: an AoO sink takes any source)
void AudioNode::applyDiscovery(const network::LanDiscovery::Event& event) {
    // The member's stream is named after it while it is in the slot
    using Kind = network::LanDiscovery::Event::Kind;
    const audiobus::StreamId input = event.slot < config_.discovery.slotInputs.size() ? config_.discovery.slotInputs[event.slot] : 0;
    if (input != 0 && (event.kind == Kind::Joined || event.kind == Kind::Named)) {
        device_->setStreamPeer(input, event.name.empty() ? slotNames_[event.slot] : event.name, true);
    } else if (input != 0 && event.kind == Kind::Left) {
        device_->setStreamPeer(input, slotNames_[event.slot], false);
    }

    const uint32_t stream = config_.discovery.sendStreamId;
    if (stream == 0 || !session_) return;
    // A route is removed only when no member still in a slot uses it: a member that restarted at the same address (new
    // instance, often the same sink for us) holds the route of the instance that leaves 3 s later
    auto remove = [&](const network::Endpoint& peer, uint32_t sink) {
        if (!discovery_->routeInUse(peer, sink)) session_->removeDestination(stream, peer, sink);
    };
    switch (event.kind) {
        case Kind::Joined:
            // A new instance (often a member that restarted at the same address): its paths are measured afresh
            if (paths_) paths_->removeMember(event.peer);
            break;  // nothing to send until it tells us its sink
        case Kind::Named: break;
        case Kind::Route:
            if (event.previousSink != 0) remove(event.peer, event.previousSink);
            if (event.remoteSink != 0) session_->addDestination(stream, event.peer, event.remoteSink);
            break;
        case Kind::Moved:
            if (paths_ && !discovery_->isMember(event.previous)) paths_->removeMember(event.previous);
            if (event.remoteSink != 0) {
                remove(event.previous, event.remoteSink);
                session_->addDestination(stream, event.peer, event.remoteSink);
            }
            break;
        case Kind::Left:
            if (paths_ && !discovery_->isMember(event.peer)) paths_->removeMember(event.peer);
            if (event.remoteSink != 0) remove(event.peer, event.remoteSink);
            break;
    }
}

void AudioNode::makePaths() {
    uint64_t seed = 0;
    crypto::randomBytes(reinterpret_cast<uint8_t*>(&seed), sizeof(seed));  // probe nonces: not guessable off the path
    paths_ = std::make_unique<network::PathSelector>(transport_, seed);
    pathStatus_.reserve(network::PathSelector::kMaxMembers);
}

void AudioNode::setIpv6Addresses(const std::vector<network::Endpoint>& addresses) {
    {
        std::lock_guard<std::mutex> lock(addressesMutex_);
        pendingAddresses_ = addresses;
    }
    addressesChanged_.store(true, std::memory_order_release);
}

std::vector<network::PathSelector::MemberStatus> AudioNode::pathStatus() const {
    std::lock_guard<std::mutex> lock(pathStatusMutex_);
    return pathStatus_;
}

metrics::Report AudioNode::buildReport(metrics::DataOrigin origin, metrics::DataOrigin costOrigin) const {
    metrics::Report r;
    r.title = config_.name;
    r.origin = origin;
    r.metadata["node_id"] = std::to_string(config_.nodeId);
    r.metadata["sample_rate"] = std::to_string(config_.sampleRate);
    r.metadata["block_frames"] = std::to_string(config_.blockFrames);
    r.metadata["cost_unit"] = config_.costUnit;

    r.distributions.push_back({"audio_process_cost", config_.costUnit, cost_.summarize(), costOrigin});
    r.counters.push_back({"audio_blocks_processed", blockIndex_});
    r.counters.push_back({"deadline_misses", deadlineMisses_.get()});
    for (const auto& in : config_.routing.inputs) {
        const auto s = bus_.inputStats(in.id);
        r.counters.push_back({"bus_input_" + std::to_string(in.id) + "_blocks_mixed", s.blocksMixed});
        r.counters.push_back({"bus_input_" + std::to_string(in.id) + "_blocks_missed", s.blocksMissed});
    }
    r.gauges.push_back({"master_peak", "linear", bus_.masterPeak()});
    r.gauges.push_back({"limiter_min_gain", "linear", bus_.limiterMinGain()});

    if (session_) {
        const network::NetworkStats n = session_->stats();
        r.counters.push_back({"net_packets_sent", n.packetsSent});
        r.counters.push_back({"net_packets_received", n.packetsReceived});
        r.counters.push_back({"net_bytes_sent", n.bytesSent});
        r.counters.push_back({"net_bytes_received", n.bytesReceived});
        r.counters.push_back({"net_malformed_packets", n.malformedPackets});
        r.counters.push_back({"net_blocks_dropped", n.blocksDropped});
        r.counters.push_back({"net_blocks_resent", n.blocksResent});
        r.counters.push_back({"net_blocks_xrun", n.blocksXRun});
        r.counters.push_back({"net_frames_resent", n.framesResent});
        r.counters.push_back({"net_jitter_buffer_overruns", n.bufferOverruns});
        r.counters.push_back({"net_jitter_buffer_underruns", n.bufferUnderruns});
        r.counters.push_back({"net_stream_starts", n.streamStarts});
        r.counters.push_back({"net_stream_stops", n.streamStops});
        r.counters.push_back({"tx_queue_overruns", n.txQueueOverruns});
        r.counters.push_back({"rx_queue_underruns", n.rxQueueUnderruns});
        r.counters.push_back({"rx_queue_overruns", n.rxQueueOverruns});
        r.gauges.push_back({"net_active_streams", "streams", static_cast<double>(n.activeStreams)});
        r.gauges.push_back({"net_active_peers", "peers", static_cast<double>(n.activePeers)});
        r.gauges.push_back({"tx_queue_depth", "blocks", static_cast<double>(n.txQueueDepth)});
        r.gauges.push_back({"rx_queue_depth", "blocks", static_cast<double>(n.rxQueueDepth)});
        r.gauges.push_back({"net_jitter_buffer_fill", "ratio", n.jitterBufferFill});
        r.gauges.push_back({"net_drift", "ppm", n.driftPpm});
        r.gauges.push_back({"net_reported_packet_loss", "ratio", n.reportedPacketLoss});
    }
    return r;
}

}  // namespace jamzero::node
