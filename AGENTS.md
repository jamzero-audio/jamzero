# AGENTS.md

JamZero: a low-latency guitar and audio-over-IP system. One set of portable C++ libraries, three products:

- **ESP32-P4 device** (`platforms/esp32p4`): a standalone pedal/node on a Waveshare ESP32-P4-ETH with a custom ES8388 shield, touchscreen,
  Ethernet and microSD; works without a computer.
- **Plugin** (`platforms/plugin`): CLAP, VST3 and AU (clap-wrapper, no JUCE) for DAWs.
- **Standalone app** (`apps/desktop`, `platforms/desktop`): the same node and UI on a computer's audio interface (macOS, Windows, Linux).

The simulators (`node_sim`, `ui_sim`, the ESP32-P4 emulator) are development tools, not products. The ESP32-P4 has the tightest CPU and memory
budget: DSP is sized for it, and latency or capacity claims need a measurement on it. This file is the project's brief (design, rules,
settings); the figures behind it, and what was tried and dropped, are in [doc/MEASUREMENTS.md](doc/MEASUREMENTS.md).

## Principles

- Portable real-time audio system first: the three products share the same audio, DSP, routing, network, configuration and UI libraries.
- Modular small libraries with clear responsibilities; no framework for its own sake; no JUCE; conservative abstractions.
- Testable without hardware (simulation is mandatory), instrumented (metrics are mandatory), explicit about CPU and memory budgets.
- Every reported number says whether it is simulated, estimated (ASSUMED) or measured, and where (host, emulator, silicon).
- Out of scope: MIDI (no MIDI library, no USB-MIDI, no keyboard or synth mode), loading arbitrary plugins or executable code, USB HID footswitches.
  The command model stays open to future controls.

## Conventions

- Use one-line comments, especially for function descriptions.
- Do not create README or explanation markdown files for a feature: features are documented here, their measurements in
  `doc/MEASUREMENTS.md`. The root `README.md` is the GitHub front page (logo in `assets/jamzero-logo.svg`) and `CONTRIBUTING.md`
  the guide for pull requests (tests, recordings before and after a change to the sound, how to add an effect): keep both
  short, and their status table and commands true when something changes.
- Do not build UI, USB or other hardware-specific code before the native simulation covers it.
- Measurements (figures, the runs behind them, what was tried and dropped) go to `doc/MEASUREMENTS.md`, under the heading of
  the part they measure, with where and on what they were taken. AGENTS.md keeps the design, the rules and the settings, plus
  at most the one figure a decision rests on and a pointer.
- Never describe a placeholder as functional. Label unmeasured numbers as ASSUMED in the code.
- Do not rewrite AoO, do not put JUCE in shared libraries, no MIDI library.
- Before a large feature: the CMake dependencies it adds, the public interfaces between libraries, external dependencies and versions, and the
  hardware assumptions it cannot verify yet. Keep the native build working throughout.
- Finish a feature with: what changed, the build commands actually run, test results, known limitations,
  performance assumptions, next step.

## Architecture

```text
 Device domain (modes, state, presets, commands)
        |                           |
     AudioBus  <---- commands ----  UI (presenter -> LVGL)
 (routing, mixing)
   |          |
  DSP       Guitar (amps, cab, stages)
   |
 Local audio (I2S / device callback / host)   Network (AoO over UDP, bounded queues)
        \___________ platform adapter ___________/
         ESP-IDF | desktop (RtAudio, sockets) | plugin host | simulator
```

- Dependencies point one way: platforms depend on libs, libs never depend on platforms; no circular library dependencies; one CMake target per
  library. The ESP-IDF project consumes the portable libraries through its CMake; never duplicate sources for a second build system.
- Hardware access goes through `libs/audio_core` and `libs/audio_device/include/jamzero/device/platform.hpp`.
- `domain`: modes (Guitar, Audio, Monitor), state snapshots, presets, rooms, streams, commands. Commands do not depend on their origin
  (touch, desktop, plugin, future controls). No model engines, AoO, LVGL or ESP-IDF here.
- `audiobus`: mono and stereo sources, per-stream gain, mute and pan, local monitoring, master gain, stereo mix, optional processor per input.
  Rules: no network feedback loops; local monitoring never goes through the network; guitar DSP only on the guitar input; gains smoothed;
  defined behavior for a missing block (concealed on a network input, below; a local one: the last block faded out once, then
  silence); bounded buffers; no allocation in `process()`; no virtual call per sample. It does not know how packets travel.
  Stress configurations (1, 4, 8, 16 sources) are tests, not P4 capacities.
- Packet loss concealment (`audiobus/concealment.hpp`, `Concealer`, every network input): a block that is missing (lost, late
  in AoO's jitter buffer, or not made in time by the network thread) is replaced by the last period of what was heard (lag
  2.5-25 ms whose past best matches the last 5 ms: a search on a copy decimated to 6 kHz, then at full rate around it),
  repeated from where the sound stopped, scaled at each repetition by the level change over a period, the step at the join
  spread over 0.67 ms. Held 10 ms, faded over 10 ms, then silence; the next real block comes in with a 1 ms crossfade (from
  silence after a long gap). It needs 7.5 ms heard. The figures are ASSUMED (no listening test). It used to replay the last
  block from its start with a fade-out and the next one came back at once: two steps in 1.33 ms, a click. History about 8 KB
  per channel and input. Cost: the search runs once per gap, about 30,000 multiply-adds (ASSUMED 0.1-0.2 ms on the P4, not
  measured). `test_concealment` (figures in `doc/MEASUREMENTS.md`). No redundancy or FEC on the network.
- `dsp`: portable processors (gain, bypass, gate, biquads, EQ, limiter, convolver, rate converter, the stage effects). No ESP-IDF, FreeRTOS,
  JUCE, LVGL, AoO or storage. Convolution: short FIR or partitioned FFT, never an unbounded direct FIR; it reports rate, IR length, memory,
  block size, latency and cost.
- `guitar`: the chain and its presets (see the sections below). Models and IRs are validated and prepared off the audio thread; switching is
  click-free; only explicitly supported model shapes load.
- `network_aoo`: the AoO library (sources, sinks, several streams, peers, rooms, jitter buffer, drift, retransmission). Local-network
  rooms (`lan_discovery.hpp`), without a server: a room peer whose address is `auto:port` is a receive slot (its
  `receive_sink`, gain, pan and mute; `send_sink` is not allowed there). Every node broadcasts an announce to that port each
  second (magic "JZLAN", version 2, random instance id, room id, the player name (at most 24 printable ASCII characters,
  others become '?'), and per member it holds a slot for: that member's instance and the sink reserved for it). A node hearing another instance of its room gives it a free slot; once that member's
  announce lists a sink for us, our stream goes there (`AudioNode::applyDiscovery`), so each node only ever sends to a sink
  the receiver reserved for it. A member silent for 3 s leaves and frees its slot; a new address moves the stream. A route is removed only when no member still in a slot uses it: a member that restarts at the same address comes back as a new instance, often with the same sink for us, and the old instance leaving 3 s later used to remove its route (heard, never sent to again). A node
  with no free slot ignores the newcomer (nothing flows either way; the newcomer keeps its own slots ready). At most 8
  routes per announce; announces are validated and never reach AoO. `SimNetwork` delivers 255.255.255.255 to every node on
  the port (`test_lan_room`: three nodes hear each other, one leaves, a fourth takes its slot; a full room leaves the
  newcomer out). A member's name renames its slot stream (`Device::setStreamPeer`; a slot stream is `present` only while a
  member holds it, and the screens hide the others).
- Rooms across networks (`room_server.hpp`, `RoomServerClient`): a node in a room with `auto` slots also joins the AoO group
  `jamzero-<room id>` on the room server (jamzero-relay: rooms and NAT traversal over TCP and UDP, its relay off, never the
  audio) as `<player name>-<instance>`; in an encrypted room the group is `jamzero-z<tag>` and the name `member-<instance>`
  (see Room encryption: the server learns neither the code nor the player names). The client is AoO's, on the node's own UDP socket (external socket), so the paths its
  handshake opens through the routers (hole punching) are the ones the room then uses: the node sends its room announces
  directly to every member reached, and the slots, sinks and names work as on a local network (both run side by side). Its
  own thread connects (DNS, TCP), joins and retries every 5 s; the network thread hands it the server and peer datagrams and
  lets it send. It starts once the transport is `ready()` (the P4 starts its audio before lwIP; a socket opened earlier
  asserted, and the board rebooted in a loop) and connects again when the node's address changes
  (`setRoomServerLocalAddress`: a board first on a 169.254 address, then given a lease, had told the members the old one).
  A member reached through a relay is ignored. Server: the package's `aoo.server` (`host[:port]`, empty = local network
  only), else `ControllerSettings::roomServer` (the P4: `CONFIG_JAMZERO_ROOM_SERVER`, `relay.jamzero.audio:7078`; `jamzero`:
  `--room-server`, same default; the simulators: none). The status (`AudioNode::roomServerStatus`: state, members reached,
  unreachable, datagrams in and out, the address) is in the P4's live log, not on the screens yet. AoO's
  `addInterfaceAddress` cannot work (it tests the address with port 0, which its parser refuses). `test_room_server`: two
  desktop nodes on loopback ports (so their announces never meet) find each other through AoO's server in process and
  one hears the other. Not tested: two members in different homes (only the hole punching then), a symmetric NAT on both
  sides (no relay fallback). Checks on the boards: `doc/MEASUREMENTS.md`.
- Member paths (`path_selector.hpp`, `PathSelector`, `DiscoveryConfig::paths`, on): a node's UDP transport carries IPv4 and
  IPv6 (desktop: an IPv6-only socket beside the IPv4 one, same port; the P4: one dual-stack raw pcb, its address by SLAAC: lwIP has no stateful DHCPv6, so a network that
  gives addresses only by DHCPv6 leaves the board on IPv4; live log `ipv6:` and `paths`), and each room member
  may be reached on several paths: its address (its identity: the one AoO, the clock and the room security know) and the
  global IPv6 addresses it announces (announce version 3, at most 2; `NodeController::setIpv6Addresses`). The selector sits
  below the room security and above the socket: datagrams to a member leave on its active path, those that come on any of
  its paths go up from the identity, so a switch never restarts an AoO stream. Every path of a member with two or more is
  probed 5 times a second ("JZPTH", 15 bytes, plain even in an encrypted room: an echo only counts for a nonce sent on that
  path; at most 200 echoes a second). A path wins by 0.5 ms of shortest round trip over 5 s, held for 10 s; a dead active
  path (1 s without an echo, under the security's 3 s peer timeout) hands over at once: about a second of audio is lost.
  A member that never echoes (an older node) keeps its identity. All these figures are ASSUMED. Why: Paris to Nantes,
  1.5 ms less round trip over IPv6 than IPv4 (`doc/MEASUREMENTS.md`). The room server stays IPv4 (Fly.io carries no UDP over
  IPv6); the room server client asks the server's address echo (jamzero-relay, TCP 7079, `address_echo.hpp`) for our
  public IPv6 address every 5 min (30 s after a failure) and the node announces it first, with its UDP port (ASSUMED kept
  by a NAT66): behind NAT66 it is the only address a member can reach, and a firewall (the Livebox) lets a member in only
  once we sent to the address it sees, which needs both ends to know each other's public address. Tests: `test_path_selector`, `test_device_rooms` (an encrypted room moves to IPv6 with no gap, back to
  IPv4 when it dies), `test_udp_socket` (AoO over ::1), `test_lan_discovery`, `test_sim_network`, `test_address_echo`.
- Network link: `ControllerSettings::linkUp` (the P4: `esp::ethernetLinkUp`, from the PHY's link events, or no link 3 s
  after the driver started) turns Connecting into `ConnectionState::NoLink`: the screens then hide the network status (the Home
  indicator, the state after the room's code) rather than say "connecting", and the Network row of Settings says
  "Cable unplugged"; the desktop does not report its link. Live mode on the P4 waits for an
  address as long as it takes, so a cable plugged in after boot brings the room up.
- Rooms of the device (`domain/room_code.hpp`, `NodeController` room commands): a room is made on the device
  (`CreateRoom`: a random code of 12 hexadecimal digits, 48 bits, shown "7E1F-2A9C-11B0", its id the code in lower case) or
  joined with a code (`JoinRoom`, dashes, spaces and case ignored; typed on a pad of 16 large keys, Backspace and OK, since
  the full keyboard was too small to type on); its name (at most 32 characters) is
  optional and local, never sent (`RenameRoom`); `ForgetRoom` drops one (leaving it when active), `LeaveRoom` plays alone.
  Every device room is three `auto` slots on the room port (`makeDeviceRoom`, sinks 1-3, "Player 2..4", two channels each): four musicians.
  At most 12 rooms are kept (the oldest that is not active makes way). The player name (`SetPlayerName`, 1 to 24
  characters, default "JamZero") goes into the announce at once, without a rebuild. Rooms, the active room and the player
  name are saved with the other settings (`known_room=CODE name` and `player=` lines) and the last room is joined again
  at boot. The package's `rooms` (fixed addresses) are still read, for the simulators, benches and tests; `device.name` is
  only a label in reports, never shown. `test_device_rooms`: codes, lifecycle and restart, two devices meeting by code.
  Rooms saved with 8-digit codes (before encryption) are dropped at load: they have to be made again.
- Room encryption (`room_security.hpp`, `secure_envelope.hpp`, `secure_room.hpp`, `libs/crypto`): every device room is
  end-to-end encrypted, its code the only credential. Package rooms without a code (fixed addresses, `lan`) stay in clear.
  - Code: 12 hexadecimal digits. The first 4 are the room's public tag (LAN beacons, the room server's group `z<tag>`, the
    discovery room id): members find each other by it. The other 32 bits are never sent in a form an observer could test.
  - Admission: CPace on Curve25519 (generator = Elligator 2 of SHA-256 of the code, the tag, the two member ids and a fresh
    nonce; Monocypher) and ML-KEM-768 (mlkem-native) in the same three messages (Hello1-3); the pair's keys come from both
    secrets through HKDF-SHA256 over the transcript, confirmed both ways by HMAC. A recorded handshake gives no way to test
    a code offline; an active attacker (the room server included) tests one guess per handshake, and each node admits at
    most 8 at once, then one every 6 s (counting those it starts and answers; refunded on success). The member with the
    smaller id starts. Member id = HMAC(device secret, "member" | code), 8 bytes: stable across reboots, unlinkable between
    rooms. The device secret (32 random bytes) is made at the first boot and saved (`device_secret=` line).
  - Pairwise channels (ChaCha12-Poly1305, one key and sequence per direction, replay window) carry the room keys and a 1 s
    ping (authenticated liveness; beacons themselves are not authenticated). The coordinator is the smallest member id among
    the members this node holds a channel with and itself: nobody has to stay online. After a change of the members it sees
    (held still 250 ms, so simultaneous joins make one key) and every 10 min, it draws a room key (id, epoch, 256-bit
    secret, RAM only), offers it to those members, and once they acknowledged (or 1.5 s) tells them to send with it. A
    member takes it only from its own coordinator, and only if its member list covers the members it hears (or after the
    coordinator insisted for the peer timeout). Old keys still open for 5 s. A member never goes back to an older epoch of its coordinator, except after a new handshake with it: a coordinator that restarted keeps its member id and counts epochs from 1 again (refused for good before, seen between a board and a desktop node). A key reaches only the members it was made for:
    a newcomer cannot read what was said before it joined, a member who left cannot read what follows the next key.
  - Data plane: every datagram the node sends (AoO, clock pings, room announces) is sealed once, whatever the number of
    recipients: "JZE" | version | key id (4) | sender (8) | sequence (6) | ChaCha12-Poly1305 | tag (16), 38 bytes more; the
    22-byte header is the additional data, nothing in it is secret. Sender key = HKDF(room secret, key id, sender); the
    sender id is random at each key adoption, so a reboot never reuses a nonce. Receivers keep a 1024-packet replay window
    per sender (16 senders cached, new ones derived at most 20 times a second). Anything else on the socket (a plain AoO
    packet, an announce) is dropped and counted, except the room server's own datagrams. The format does not depend on the
    path, so forwarding, redundancy or multipath could carry it unchanged (none is built).
  - Shared envelopes (`SecureRoom::endBatch`): AoO sends a block to every sink in datagrams that differ only in their
    header (sink id, the stream id it gave that sink). The session wraps each source's `send` in
    `IPacketTransport::beginBatch`/`endBatch`; datagrams of the same size, to members whose address the engine publishes
    (`RoomKeys::members`), differing in at most 16 bytes, leave as one envelope: "JZM" | version | per member its id and
    its patches (offset, byte) | the datagram. Each member applies its own patches and gets exactly its datagram; anything
    else leaves alone. One seal per block instead of one per member; sendto stays per member. Nothing changes in a room of
    two. Emulator, 4 members, per member and block: 693 -> 629 us (seals 150 -> 57 us, opens +17 us: the larger plaintext).
  - Threads: the handshakes (X25519 6 ms, ML-KEM 4 ms per operation on the P4) run on a thread of their own
    (`SecureRoom`, `ControllerSettings::securityThread`; the P4: `room-sec`, core 0, priority 3, 48 KB stack in PSRAM, about 19 KB used);
    the network thread only seals, opens and swaps the published keys. The simulators run it inline.
  - Primitives (`libs/crypto`): ChaCha12-Poly1305 (`chacha_poly.cpp`: RFC 8439's construction with 12 rounds instead of 20,
    a choice for live music: the best known attacks reach 7 rounds; envelope and channel version 2, a ChaCha20 node is
    refused), Poly1305, X25519 and Elligator 2 from Monocypher, ML-KEM-768 from mlkem-native,
    SHA-256/HMAC/HKDF and random numbers from PSA Crypto on the P4 (SHA engine, TRNG) and a BearSSL subset elsewhere.
    AES-256-GCM on the P4's AES engine was measured first and dropped: 166 us per stereo block through PSA, 61 us for
    Monocypher's ChaCha20-Poly1305, 51 us for ChaCha12-Poly1305 (`doc/MEASUREMENTS.md`, Room encryption). `test_crypto`
    checks the construction against RFC 8439 with 20 rounds and the 12-round keystream against its published zero-key block.
  - AoO in single precision (patch 0001 of `third_party/patches/aoo`): its resampler moved its read
    position in double at every frame and its int24 encoder scaled every sample in double, library calls on the P4. The
    loops now use an integer index and a float fraction (the double position still once per block) and an exact 2^23
    scale: the same output within one float rounding step, at most 1 LSB of 24 bits. Sent to AoO as an issue (it takes
    issues, not merge requests). Room bench in the emulator, per member and block: 2 members 499 -> 301 us, 4 members
    1013 -> 695 us; on the boards in a room of two the network task went from 61-68% to 46-55% of core 0 (`doc/MEASUREMENTS.md`).
  - Room bench (`tests/bench/room_bench.cpp`): an encrypted room of 2 to 4 members in one process on the simulated network,
    per member and block the time in the pump, the send and the received datagrams, AoO's parts
    (`AooSession::profile()`), seals and opens. `build/host/tests/bench/room_bench [members] [seconds] [bit depth]` on the
    host (its proportions are not the P4's: double arithmetic costs nothing there), `platforms/esp32p4/probes/room_bench/run.sh`
    in the emulator (within a few percent of the board for this code) or `run.sh flash` on a board. lwIP is not in it.
  - Capacity (P4, two boards measured in a room of two): core 0 without the screen 76% (A) and 62% (B) at first, now
    41% and 39% (AoO in single precision, the pump's housekeeping every 2 ms, raw UDP, time stamps in integers, profiling
    off; doc/MEASUREMENTS.md). Each more musician adds about 210 us per block (opening 55, AoO's sink 65 and message 20,
    the send 32, the Ethernet receive 50; ASSUMED from the parts measured): a room of four about 72% of core 0 on board A
    (ASSUMED, not measured: only two boards; a desktop `jamzero` on the boards' network would make the third and fourth).
    Live log: `core 0:` (per-task time), `net task:`, `sends:` and the tasks with under 2 KB of stack left.
  - What it claims: confidentiality and integrity of everything a member sends, against the network and the room server;
    no offline test of the code; forward and backward secrecy at membership changes; recorded traffic stays secret against
    a future quantum computer (ML-KEM). Not claimed: post-quantum authentication (a quantum attacker during a handshake
    could test codes), anonymity (the tag, member ids, sizes and timing are visible), denial of service (forged beacons
    spend admission tokens; a full mesh is assumed, a member that cannot reach another is not relayed). The online guess
    rate is ASSUMED enough for amateur music: one guess per 6 s per member, about 400 years on average for 32 bits.
  - Tests: `test_crypto` (known answers of every primitive), `test_room_security` (envelopes, replay and reordering,
    admission with a wrong code, rate limit, joins, leaves, coordinator failure, reboot, loss, rotation, the threaded
    wrapper), `test_device_rooms` (only sealed datagrams on the wire, a device with the wrong code gets no slot). Checked on
    two boards: a room made on one, joined by code on the other, audio both ways (`doc/MEASUREMENTS.md`).
  Measured jitter buffer (`latency_policy.hpp`, `AooSessionConfig::adaptiveLatency`, on in every mode): a stream starts at the
  configured depth (at most 5 ms), the sink pings each new source every 50 ms for 2 s, then the depth drops to
  (p95 - min of the round trips + one block) x 2, at least one block (the factor 2 and the block are ASSUMED margins); an
  underrun later raises it (x1.5 + one block, up to the configured depth), and each 30 s without one
  (`latencyQuietSeconds`, ASSUMED) lowers it a step back (the inverse) to the measured depth. With the recentering on (the
  default) a change only moves the recentering's target: AoO keeps the configured depth as its own and is never reset, so
  no gap. Without it a change resets the AoO stream (a short gap), underruns within 0.5 s are not counted, and it never
  comes back down.
  AoO stamps its pings with the computer's clock, not the simulated one: the simulator turns the measure off
  (`ControllerSettings::adaptiveLatency`) so a run gives the same output every time; `test_aoo_session` checks it. The network thread never
  calls the DSP graph: bounded queues in both directions. LAN without any Internet server; WAN through a configurable AoO server, without
  assuming NAT traversal works everywhere. Metrics: packets sent, received, lost, late, sequence gaps, resend requests, jitter buffer and queue
  depths, drift, active streams and peers (a peer counts while it was heard in the last 3 s,
  `AooSession::kPeerTimeoutSeconds`: it used to count forever, so a node showed Connected after its cable was pulled).
- Clock drift (`clock_sync.hpp`, `ClockSync`, `NodeConfig::clockSync`, on by default): every node stamps AoO with a clock from
  the quartz of its own audio (the P4: `esp_timer`), so AoO alone sees 0 ppm and its resampling compensates nothing. Each node
  pings (datagrams "JZCLK", 31 bytes, 20 per second per peer, never handed to AoO) the nodes whose AoO packets it hears and
  those that ping it, takes each second the offset of the shortest round trip to the reference (the smallest instance heard:
  the discovery instance, else random), fits a line through the last 128 (`ReferenceFit`) and stamps AoO at the reference's
  rate: only the rate, never the time, so a lock or a new reference never makes the stamps jump. No server: it works on a
  direct cable as through the room server's punched paths. AoO's sources and sinks are set up with `kAooFixedBlockSize`
  (without it AoO's dynamic resampling never runs). A reference that leaves makes the others run on their own clock for about
  4 s until they lock on the next. The 20 ppm quartz tolerance and the window are ASSUMED fine for every board. Tests:
  `test_clock_sync` (fit, election, malformed datagrams), `test_simulation` (`"sample_clock": true`, 200 ppm apart). The P4's
  live log prints the clock line. No blind packet duplication.
- Blocks between the audio and network threads (`AooSession`): the receive queue holds one block ahead (`rxPrefillBlocks`) and
  the audio thread drops the older blocks beyond it (`rxQueueTrimmed`; `test_aoo_session`). AoO is given the time the audio
  thread queued the block (send) or asked for it (receive), not the time the network thread runs. The audio thread wakes the
  network thread after it took its received blocks and after it queued its blocks to send (`IPacketTransport::wake`): on the
  P4 a task notification of the network task, which waits on it while the receive ring is empty (raw UDP, below); with
  `CONFIG_JAMZERO_RAW_UDP` off, a notification to `net-wake` (core 0, priority 11), which sends one byte to the node's own
  socket over the loopback interface (at most one waiting). The network task makes the received blocks before it sends. A
  wake also bumps a counter (`netWakes`) the network task reads after each datagram: it then makes the received blocks at
  once and leaves the rest of the socket for its next pass (draining up to 16 datagrams first, each opened in an encrypted
  room, made a block late about 15 times a second on one of two boards). Receive underruns count only while a source sends
  to the sink (`ReceiveStream::heard`): an empty slot, or a P4 before its address, counted every block. Live
  log: `handoff:`. Not a select() over the socket and an eventfd: with a 1 ms timeout the network task took all of core 0.
- Raw UDP on the P4 (`esp_raw_udp.hpp`, `CONFIG_JAMZERO_RAW_UDP`, on): the node's port is a pcb of lwIP's raw API, not a
  socket. A send runs `udp_sendto` under lwIP's core lock in the network task (`CONFIG_LWIP_TCPIP_CORE_LOCKING`); a datagram
  received is processed by the Ethernet receive task under the same lock (`..._CORE_LOCKING_INPUT`), whose callback copies
  it into a ring of 32 slots (in PSRAM) and notifies the network task. No message to the tcpip task and back, no socket
  mailbox, no second copy, no wake datagram. Room of two, two boards: core 0 without the screen 76 -> 49% (A), 62 -> 48%
  (B); a send 60 -> 32 us; idle 1.4 -> 30% (A). Live log: `sends:` (`raw input`, `ring full`). Other sockets (control
  TCP, the room server's TCP) are unchanged.
- Sound cards that work in packets (`AooSessionConfig::devicePackets`, on in `DesktopNode`, off on the P4): WASAPI's 10 ms, or any
  device buffer above a block, asks for 7 or 8 blocks in a row, and with one block ahead most of the room was silence on a Windows
  computer. The network thread measures the packets from the times of the audio thread's requests; the receive queue then keeps
  the usual packet and a block (one more after a miss, at most 5), made one by one at the pace of the sound, and the blocks to send
  leave at that pace too, so neither jitter buffer sees the packets. It adds about a packet to what is heard of the room
  and up to one to what is sent; the local monitoring does not change. A device that asks block by block keeps its single block. Its
  constants are ASSUMED. `test_aoo_session` (virtual clock), `test_desktop_node`.
- Bursts after a pause of the network task: AoO's jitter buffer room is the configured latency plus
  `AooSessionConfig::sinkBurstSeconds` (30 ms, adds no latency; AoO's fill ratio is of that room, so the live log's fill
  reads lower) and lwIP keeps 32 datagrams per UDP socket (`sdkconfig.defaults`; a build folder made before keeps its own
  value). A pause still plays as silence for its length. Not done: the received block could be made later and mixed after
  the chain (less age, a lost block if late).
- Desktop node wake (`DesktopNode`): its audio thread wakes the network thread through a self-pipe (one byte, at most one
  waiting) that the network thread `poll`s with the socket, 1 ms at most. It used to wait on the socket's `SO_RCVTIMEO`,
  which Linux rounds up to the kernel's tick (4 ms on the Nantes server): a received block was made only when the next
  datagram came, and about one block in 75 was late (10 clicks a second heard from a board). macOS kept 1 ms, so
  `test_desktop_node` cannot show it there (it only reports the blocks not ready).
- Housekeeping of the pump (`AudioNode::networkPump`): the clock pings, the security engine, the room server and the discovery
  run at most every 2 ms (their deadlines are tens of milliseconds or more), the AoO session and its time stamp at every pump.
  The parts' time is `AudioNode::pumpProfile()` (live log: `pump parts`, room bench). Every time per part (the pump's, AoO's
  calls, seals, opens, the transport's sends) is behind `network::setProfiling` (`profiling.hpp`): on by default, off on the
  P4 unless `CONFIG_JAMZERO_NET_PROFILE` (the clock reads and the 64-bit atomics, emulated there with a critical section,
  cost about 6% of core 0 in a room of two). Packet counts stay. The security engine's time never goes
  back (`RoomSecurity::monotonic`): its thread ticks with the time of the last pump and stamps datagrams when they arrive, and
  a handshake started at a datagram's time timed out at once on an older tick (seen once the pump ran less often).
- Core 0 in a room (P4): the network task hands each datagram to AoO and pumps only on the audio task's wake or after 1 ms, and
  `AooSession::sendPending` does nothing until a source has a new block or 1 ms passed. The task watchdog does not watch core
  0's idle task (`sdkconfig.defaults`; its register dump stopped core 0 for 13.5 ms); core 1, the audio, stays watched.
  Tried and dropped: skipping the AoO sinks of empty slots, lwIP's task on core 1.
- Jitter buffer recentering (`AooSessionConfig::recenter`, on): the fill a stream settles at depends on how it started, and
  nothing else moves it. The pump averages each received stream's fill over 1 s (AoO's fill ratio times its room, read every
  8 blocks), and when it is more than 0.5 ms from the stream's depth (until it is back within 0.15 ms) stamps that sink's
  clock (only the sink's) 50 ppm fast or slow per ms of the error expected 3 s later (`recenterLeadSeconds`: the average
  plus its slope over the last second), at most 300 ppm (0.5 cent, ASSUMED inaudible), so AoO's resampler drains or fills
  it without a gap. Steering on the error itself drained the fill 0.5 ms below the depth on a board, and its jitter then
  underran. Nothing for 1 s after a stream starts. A higher gain oscillates (AoO's rate estimate lags 3-4 s); an integral
  term was tried and dropped (it overshot). Tests: `test_aoo_session` (a 4 ms step of the path's delay), `test_simulation`.
  Live log: `fill`, `min` (the lowest fill of the last whole 5 s window, kept by the network thread), `depth`, `recentering`.
- Only the network thread calls into AoO; `AooSession::stats()` (any thread) reads what that thread publishes (active
  streams, fill ratio, drift). Never ask an AoO sink anything from another thread: on ESP-IDF a sink's per-source lock is a
  pthread rwlock whose try-lock fails while another thread is inside it, and AoO's process then leaves that block silent and
  skips the next one, counting nothing (heard as clicks). The live log has `xrun blocks` (AoO's empty blocks) and `sink
  silent` (a sink with a stream that made no block).
- `config`: versioned JSON (schemas in `schemas/`), packages as plain folders (see Library and preset folders).
- `ui`: see UI. `metrics`: preallocated trace buffers, the same logical events on every platform (`AUDIO_PROCESS_BEGIN/END`, `AOO_PACKET_*`,
  `AUDIO_UNDERRUN`, `PRESET_CHANGE`, ...), JSON and CSV export; reports give min, mean, p50, p95, p99, p99.9, max, deadline misses, underruns,
  buffer occupancy and the estimated margin.

## Hardware (ESP32-P4 device)

- Waveshare ESP32-P4-ETH: dual-core RISC-V, FreeRTOS SMP, 100 Mbit Ethernet, PSRAM, I2S with DMA, I2C, SPI, microSD. Check clocks, memory and
  pin mappings against the board revision; not every peripheral is on the expansion connectors.
- Audio shield: hardware definition in the separate `board` repository (tscircuit): ES8388 at I2C 0x10, I2C on GPIO7/8, I2S on
  GPIO14 to 18, LINE_MODE on GPIO20 (high = line: 12 kohm behind a -16.3 dB attenuator; low = instrument: Hi-Z, about 1 Mohm, 0 dB;
  pulled up, so the shield boots in line). The input follows the active mode (`node::instrumentInput`: Guitar is
  instrument, Audio and Monitor line): `ControllerSettings::onModeActive` is called on the control thread after every
  activation and the P4 switches the pin through `AudioShield::setInputMode` (ADC muted, pin, settle, unmuted). The shield
  starts in line until a mode is active. A line source played in Guitar mode (a guitar through a preamp) would need a manual
  setting, not built. The board model numbers come from the ngspice report in that repository;
  keep them in sync when the board changes. Codec ADC/DAC delays and the I2S block latency: see the audio path latency (ESP32-P4 section).
- Audio: 48 kHz, 24-bit, full duplex; float32 inside; conversion at the codec and network boundaries; the PCM depth on the wire is negotiated with
  AoO (`audio.bit_depth`: 16, 24 or 32 float).
- Display: Waveshare 2.8inch DSI LCD (480x640, held in landscape 640x480 with the panel's native top edge on the right, or
  turned by 180 degrees for a case that holds it the other way up: `SetScreenTurned`, the Screen card of Settings, saved
  with the other settings; `esp::setScreenTurned` takes it between two frames and draws the whole screen again) on
  the dev board's DISPLAY connector (J2; J1 next to it is the camera's, same 22 pins). `esp_display.cpp`: its power and
  backlight MCU at I2C 0x45 on the shield's bus gets Waveshare's six undocumented writes (from their `esp_lcd_dsi` v2.0.0),
  then MIPI DSI 2 lanes at 1250 Mbit/s, PHY on LDO 3 at 2.5 V, RGB565 frame buffer in PSRAM refreshed by the DPI DMA (48 MHz
  pixel clock, Waveshare's timings); no panel answering = the node runs headless. `esp_ui.cpp` (live mode): the LVGL screens
  of `libs/ui` on a task of their own (core 0, priority 2, 48 KB stack in PSRAM). LVGL draws RGB565 in bands of 16 lines
  (`UiConfig::flushBand`), each band is rotated and copied into the frame buffer by the 2D DMA (never the whole frame drawn
  and copied by CPU: through the shared L2 cache it slowed the audio core). The LVGL pool (500 KiB) is in PSRAM through
  `jamzero_lvgl_pool_alloc`. Commands from the screen run on the control task (see P4 threads): flash reads and writes switch
  the cache off, which a task with a PSRAM stack must not be running (a flash write from the UI task reset the board in a
  loop). A full screen takes 100-140 ms to draw (slow; not in LVGL's code generation).
- Touch: GT911 at I2C 0x14, read every 10 ms by its own task (`touch`, priority 3) so a tap during a redraw is not lost; a
  press released before LVGL reads the pointer still clicks (`UiView::setPointer` latches it). Its reported size (480 x 640)
  does not match its axes: x runs along the 640-pixel side, both reversed, scales 1.36 and 0.70. The mapping is a fixed
  affine fit per way up, measured on the first panel (ASSUMED the same for every panel of the model); the turned fit is its
  own (the normal one turned by 180 degrees missed every tap). Turned, the lowest 29 lines all read as screen y = 451 (a
  control there must be taller than that); the normal way up loses the same edge of the glass.
  There is no calibration on the device: nobody would know to start one, and a screen touched at boot must not open it.
- AoO's 64-bit atomics: by default AoO emulates `double` and `int64` atomics with a global spinlock that spins without
  yielding. On a board in a room the network task (priority 10, core 0) spun on it for good while a lower-priority task of
  the same core held it (task watchdog, `aoo::source_desc::try_decode_block`, after joining a room). The P4 build sets
  `ESP_PLATFORM` for AoO, and AoO's CMake then takes ESP-IDF's `__atomic_*_8` (a critical section with interrupts off:
  the holder cannot be preempted; patch 0002, its own test linked without ESP-IDF's libraries and failed); no call to
  AoO's spinlock is left. Patch 0003 makes that spinlock a critical section on FreeRTOS and a priority-inheritance mutex
  on POSIX, for the platforms that still emulate the atomics.
- Cache arbiter livelock (all P4 revisions, confirmed by Espressif in esp-idf#19369, not fixed in IDF 6.1): with the L1 D-cache
  preload arbitration that `cache_hal_init()` sets ("arbitrary"), one core spinning on a cached address while the other misses can
  livelock, seen as a store/load access fault at a valid address (at boot, in the ROM memset of `prvInitialiseNewTask`).
  `esp_platform.cpp` sets the L1 D-cache back to round-robin in a constructor (Espressif's recommendation; L2 unchanged; it
  costs a few percent on the heaviest presets). Drop the constructor once ESP-IDF ships its fix.
- Platform layer responsibilities: codec over I2C, I2S and DMA, Ethernet and lwIP, microSD, settings storage (none yet), display and touch, cycle
  timing, startup. Boot: hardware, codec and I2S, Ethernet, configuration, models and IRs validated, graph prepared, audio started, room joined,
  UI and control services. Rules: a network failure must not stop local processing and monitoring; audio must never need the UI; a missing
  card, a bad configuration, a failed model, Ethernet loss, missing peers, an underrun, low memory and a display failure each need a defined
  behavior, keeping the last valid configuration (not all of these are implemented on the P4 yet).

## Real-time

- Block: 64 frames at 48 kHz (1.333 ms) by default; 32 and 128 also supported. Block length is a processing interval, not the analog latency.
- Budget: the cost model plans 360 MHz (`CycleModel::cpuHz`), the emulator models 400 MHz. Target: DSP under 60% of its core (provisional,
  to be set by measurement). Two cores do not speed up one sequential DSP chain.
- P4 threads (`platforms/esp32p4/main/main.cpp`): audio on core 1 at the highest priority; network (priority 10), player (8) and control (5) on
  core 0. Placement stays configurable for benchmarks. ISRs only notify tasks and count: no DSP, JSON or networking there.
  In live mode every command (screen, USB cable, TCP) runs on the control task (`esp_commands.hpp`: the others hand it
  over and wait), the only task with a large internal stack (40 KB). The serial and TCP control threads keep 16 KB, in PSRAM; the
  screen has no worker of its own (a large internal stack created late fails once internal RAM is fragmented). The live
  status prints every control-side stack's unused bytes. Never `uxTaskGetSystemState` (nor `vTaskList` or
  `vTaskGetRunTimeStats`) in live mode: it scans every task's stack under the kernel lock (3.4-4 ms), and the audio task
  waits for that lock when it wakes the network task (a block at 250% every status line in a room). The `core 0:` line
  reads the tasks of a list by name (`kTaskNames` in `main.cpp`; a new task shows as `unlisted` until added).
- Internal RAM on the P4: `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` is 1024 (blocks under it go to internal RAM first).
  `NodeController::build` frees retired node instances before it builds a new one, and the live loop does it every 5 s (three
  instances at once exhausted internal RAM). AoO is built with `AOO_CUSTOM_ALLOCATOR` and allocates in PSRAM
  (`aooPsramAlloc`, `initAooRuntime`): its many small blocks exhausted internal RAM with stereo streams. The first blocks
  after a mode or preset change are late (cold caches). The LP SRAM is not part of the heap
  (`CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP` off): once internal RAM was short a NAM buffer landed there, and the PIE
  kernel faulted on it (load access fault in `piePlanar3` on a preset change, the board reset).
  A node is built while the previous one runs: a room change keeps the guitar chain (`NodeInstance::chain`, shared, with its unsaved
  edits), and the rest of the node takes PSRAM but for blocks of 64 bytes or less (`ControllerSettings::onNodeBuild`). Under 24 KB
  free, small FreeRTOS objects go to PSRAM (`__wrap_pvPortMalloc`, `esp_platform.cpp`; count in the live log's `heap:` line): a
  std::mutex that could not be made was locked through a wild pointer and the board reset (leaving a room, every time). Known: internal
  RAM still touches 0 for a moment during these changes.
- In the audio hot path: no heap allocation, no blocking mutex, no filesystem, no sockets, no logging, no JSON parsing, no model loading, no UI
  updates, no unbounded loops, no waiting on another task. Prepare every resource before processing starts; parameters and graph changes go
  through bounded, lock-free handoffs.
- Audio safety: smooth volume changes, no pops on preset changes, lost input becomes silence or a fade, no positive feedback through routing,
  output within the configured limits (limiter).

## Operating modes

One firmware; the mode is configuration (it selects the audio graph, controls and UI), never a different build.

- Guitar: guitar input -> chain -> output and the room stream, local monitoring with no network round trip, the room always
  heard. It replaces the former Jam mode: `"jam"` in a package or saved settings reads as
  guitar, and `monitor.remote` is ignored.
- Audio: transparent line in/out over AoO, stereo, no neural processing required.
- Monitor: receives several streams, per-stream levels, stereo mix, master and mute, connection health.
- In a room every mode plays live: a short jitter buffer (at most 5 ms, then measured; the package's `aoo.latency_ms` only
  lowers it) and a 0.1 s resend window. Audio and Monitor used to keep the package's 10 ms. The settings only matter in a
  room: alone, nothing goes through the network.

## Security and stability

- Validate all external data: JSON, packages, models, WAV IRs, network messages. Reject path traversal, oversized files, unsupported model
  formats, invalid JSON, incompatible schema versions and executable content.
- Bound stream counts, buffers, model sizes, IR lengths, total memory and configuration size (`limits` in the package).
- Remote control is open to the local network by default (private, link-local and loopback addresses only) and behind a password when
  the package sets one (see Control protocol). Room credentials are provisioned,
  not stored in shared presets. Device rooms are end-to-end encrypted (see Room encryption).

## Simulation and performance

- The simulators run the real shared libraries (real AudioBus, guitar chain, AoO, domain, config); no fake DSP or AoO. The simulated network
  replaces the socket boundary only.
- `node_sim`: several virtual nodes, WAV and synthetic inputs (sine, impulse, silence, recorded guitar), a deterministic virtual clock per node
  with adjustable drift (`clock_ppm`; `sample_clock` makes the node's clock follow it, as on a board, instead of a shared NTP time), seeded randomness, and a packet scheduler with delay, jitter, loss, bursts, duplication, reordering and bandwidth limits.
  Scenarios in `tests/scenarios/` (two nodes, four-piece band, remote studio, stress); stream counts there are not P4 capacities.
- Real UDP mode: nodes over localhost or the LAN (`udp_peer`, `test_udp_socket`, `test_desktop_node`); not deterministic.
- ESP32-P4 emulator: boots the real ESP-IDF firmware and FreeRTOS; no I2S (synthetic audio), the ES8388 is a register file. Its time is not
  silicon time: it counts one cycle per instruction, whatever the memory. From version 1.0 it has I2S: with 1.6.0 the pedal's own image
  (`make esp32`, merged) plays a 32-bit stereo WAV (`--i2s-wav-in`, `--i2s-wav`, `--psram-size 32M`).
- Cost of an effect on the board, without the board: `tools/p4_cost.py` follows two blocks of each in the emulator instruction by instruction
  and adds the waits measured on a board (4.5% rms and 8% at worst from the board on 24 effects; the emulator alone is 13 to 59% under).
  Run it on a new or changed effect. Its figures come from `probes/core`, its effects from `probes/stages`; both run on a board too
  (`./run.sh flash`: they replace the firmware, `make flash` puts it back). What to write for this core: a division costs 17 cycles and holds the next one, a float result is ready after 3 or 4,
  a line that is only in PSRAM costs 160 (`doc/MEASUREMENTS.md`, Emulator and board).
- Cost of a whole preset: `tools/p4_preset.py <id> ...` runs the pedal's firmware (`make esp32`, esp-emu 1.0 or later) with a guitar on its I2S and
  passes five blocks through a model of the caches, at rest and while the other core empties them (a screen being drawn); it lists the functions whose
  code or data come from the PSRAM. It is low: 4 to 5% beside a board without a room, 10 to 17% beside one alone in its room, 13 to 19% while the
  screen draws, and it gives a mean, not the worst block. Good to compare two versions or to find what to move, not to say that a preset fits.
- Costs per processor: operations and MACs per sample, estimated cycles per block, working and model memory, latency (`estimateCost`). MAC counts
  are not cycles; memory and cache effects are uncertain. When boards exist: measure codec round trip, DSP and model cycles, convolution,
  Ethernet and AoO overhead, PSRAM contention, scheduling delays and underruns, and version the calibration by board, commit, ESP-IDF, clock,
  flags and codec.
- Test categories: unit (mixing, smoothing, DSP, commands, configuration, routing), integration (AoO, multistream, chain, presets, rooms),
  simulation (loss, jitter, drift, disconnection, underruns), golden audio, UI screenshots, safety (invalid configurations, corrupted packages,
  oversized models, malformed network data). Sanitizers on host builds; the firmware build is a separate target.

## Layout

- `libs/`: portable libraries (no platform includes). `audio_core` (audio interfaces), `audio_device` (ES8388 driver, shield, I2S adapter),
  `audiobus`, `dsp`, `guitar`, `player` (MP3 and WAV playback, recording), `update` (the pedal's firmware updates), `tuner` (pitch detector and note logic), `domain`, `config`, `metrics`, `crypto` (the room encryption's primitives), `network_aoo`, `node_runtime`,
  `control` (the control model every controller drives a node through: stable identifiers, describe; see Control protocol), `testkit`,
  `ui` (`ui_core`: presenter and view model without LVGL; `ui`: LVGL 9 screens rendered into a framebuffer), `notices`
  (the third-party licenses of the build, generated; see UI).
- `platforms/sim/`: simulation only, no real I/O (virtual audio devices, virtual time, simulated network, ES8388 + analog board model in `board/`); namespace `jamzero::sim`, target `jamzero::sim_platform`.
- `platforms/desktop/`: a real computer. `jamzero::desktop_io` = files, settings file, PNG and live audio rings (shared by the simulators and the node);
  `jamzero::desktop` = the standalone node (RtAudio duplex device, UDP network thread, service thread); `desktop_window` = the window loop (Pugl + OpenGL, vendored in `third_party/pugl`, no system dependency).
- `platforms/esp32p4/`: ESP-IDF project (platform layer only; the portable libs are pulled in by its CMake).
- `platforms/plugin/`: the CLAP / VST3 / AU plugin (see Plugin).
- `platforms/web/`: the WebAssembly node and its TypeScript package `@jamzero/engine` (see Web).
- `apps/`: `node_sim` (scenario simulator), `ui_sim` (touchscreen UI controlling a simulated node), `desktop` (`jamzero`: the standalone node), `udp_peer` (remote node process, the room peers of `run_emu.sh`).
- `tests/`: `unit`, `integration`, `scenarios` (JSON for the simulator), `fixtures`.
- `third_party/`: AoO (develop branch), LVGL, etc. Do not edit. The changes AoO needs are `third_party/patches/aoo/*.patch`,
  as sent upstream (AoO takes issues with a patch, not merge requests; each patch is also a branch of the AoO clone they were
  made in): `cmake/ThirdParty.cmake` copies `third_party/aoo` into the build folder (`third_party/aoo-src`), applies them in
  order with `git apply` and builds the copy, again when a patch or `VERSIONS.txt` changes; a patch that no longer applies
  stops the configure. Once AoO merges one, update the vendored AoO and delete the patch. `JAMZERO_AOO_DIR` builds another
  AoO checkout as it is, without the patches. The series: 0001 single precision (resampler, int24 encoder), 0002 ESP-IDF's
  64-bit atomics, 0003 no busy-waiting lock for the emulated atomics, 0004 builds where int32_t is `long`, 0005
  `addInterfaceAddress` (rejected every address; not called by the node), 0006 ESP-IDF's lookup of a host with an
  AAAA record (lwIP ignores `AI_ALL` and gave the IPv6 addresses only: the board reached the room server over IPv6 alone,
  and lost it once IPv6 failed; the IPv4 addresses are now asked for too, and AoO tries them first), 0007 `AooClient::run()` after a server ping timeout (the timer's wait of -1 became
  poll's timeout: run() blocked for good, the disconnect was never delivered, and a node whose router restarted stayed
  out of its room until a reset; `test_room_server` freezes a server in a child process), 0008 no SIGPIPE on TCP sockets
  (writing to a connection the other side had closed killed the process: one client could stop AoO's server, about one run
  in five of that test; `jamzero-relay` fetches AoO without our patches and needs the same protection).


## Neural models

- `libs/guitar` runs two kinds of models on native engines: Neural Amp Modeler A2-Lite WaveNet (`.nam`, 3 channels; a
  SlimmableContainer selects its smallest submodel) and FIR amp profiles (`.json` with `"format": "fir-amp-profile"`). The
  loader goes by the content, not the extension. Every supported shape is validated explicitly.
- LSTM models (the RTNeural / Keras format, and RTNeural itself as a host reference) were dropped: little
  used, and NAM covers the same need. Such a model file is refused at load ("unsupported model"), so a preset on one fails
  when chosen. The `activation` key a preset's model used to carry is still accepted and ignored (saved presets have it),
  never written.
- The NAM engine (`native_wavenet.hpp`) is checked against NeuralAmpModelerCore via `tests/fixtures/guitar/golden_nam_a2_lite.f32`
  (input then output, float32; generated with NAMCore commit 0b3d3c97, generic path).
- Load-time results are computed once (`design_cache.hpp`): a NAM network's calibration ranges and a FIR amp's two filters are
 kept in a process-wide cache (32 networks, 64 filters, least recently used first) keyed by a 128-bit fingerprint of
 what they come from (the network's shape and weights and the rate; the profile's tables, the cab knobs and the rate), so
 a preset chosen again, or two presets on one model file, do not compute them again; `modelCacheStats()` counts hits and
 misses. Checking a package (`loadPackage`'s dry run, `ModelLoad::Check`) builds the models with unit ranges and silent
 filters of the right length: same cost and memory estimates, nothing playable, nothing computed. Not kept across a reset
 yet (the first choice of each preset after boot pays it again).
- FIR amp design (`fir_amp_design.cpp`): the rate conversion's grid (unit steps and band limit per bin) and the FFT twiddles are
 computed once per rate and size, and the design's transforms of real signals go through a half-size complex FFT and a split
 step (`RealFft`). No double precision trigonometry per call (software double on the P4).
- NAM models run on the portable int16 engine (`wavenet_int16.hpp`, power-of-two requantization, scales calibrated at load from the
 float engine on a built-in signal) when `JAMZERO_WAVENET_INT16` is ON (default; host). `loadNeuralModel(..., WaveNetPrecision::Float32)`
 gives the float reference (golden tests use it). The layer and head loops run through a kernel registry
 (`wavenet_int16_kernel.hpp`: portable reference kernel, platform kernels must be bit-exact). On the ESP32-P4 the PIE kernels
 (`platforms/esp32p4/main/wavenet_int16_pie.cpp`, 3 and 8 channels, registered in `app_main`) run them.
 `platforms/esp32p4/probes/wavenet_pie/run.sh` checks the PIE kernels against the portable ones (must print 0 samples differ) and prints cycles;
 the same probe flashed on the board (`idf.py flash` in its folder) is the check that counts, since the emulator differs from silicon (below).
 PIE load/store need 16-byte aligned buffers (`AlignedI16`); avoid double and int64 per sample (no double FPU; 64-bit ops are soft).
- Planar layout (`NativeWaveNetInt16<C, Planar>`, the default up to 4 channels): the layer histories, the residual stream and
 the head sums are kept per channel over time, so a vector holds 8 samples of one channel instead of the 3 channels of one
 sample (5 lanes of 8 were zero for A2 Lite). Same arithmetic and weight layouts; `WaveNetInt16PlanarLayer`, portable
 reference `waveNetInt16PlanarPortable`, PIE kernel `piePlanar3` (unaligned windows: `esp.ld.128.usar.ip`, aligned load,
 `esp.src.q`; groups of 8 samples, up to 7 computed into padding). `test_wavenet_int16` checks the planar engine against
 the row one sample for sample (A2 Lite fixture, saturating random networks, uneven blocks).
- PIE on silicon (rev v3.2): the last operand of `esp.srcmb.s16.qacc` is its `sat` field (ESP32-P4 TRM v1.0, 4.7.2.331): 1
 clamps the shifted value to int16, 0 keeps its low 16 bits; either way the QACC is shifted in place. The emulator clamps
 regardless, so a kernel passing 0 is right there and wrong on the board: the kernels pass 1. `vadd.s16` and `vmul.s16`
 saturate. Cost per instruction is not one cycle there: a dependent load adds about 2 cycles, srcmb about 2.5, vmul.s16
 about 2.9, a taken loop branch about 5.
- L2 cache: it caches both the flash code and the PSRAM data; `sdkconfig.defaults` sets 256 KiB (at 128 KiB the NAM history,
 about 110 KiB in PSRAM, evicted the code) and 128-byte lines (fewer misses once the screen's drawing emptied it).
- Fast memory (`audio_core/fast_memory.hpp`): the history of the NAM model that plays sits in one 62 KiB block of internal RAM
 (`kFastMemoryBytes` in the P4's `main.cpp`: all of an A2-Lite's), out of reach of the screen's redraws. The block is taken
 once at boot and lent: the audio thread moves one history per block into it, shortest first, and the next model (preset or
 mode change) takes it over, so nothing is allocated twice. It needs a single thread running every model: the desktop and the
 plugin set none. A longer model keeps the rest in PSRAM. Room for it came from the raw UDP ring, the serial control stack and
 the card trace (now in PSRAM) and a smaller control stack. Figures: `doc/MEASUREMENTS.md`, NAM history in internal RAM. Both NAM presets are above the 60% target: they fit, without margin for stages.
- Code from PSRAM (`CONFIG_SPIRAM_XIP_FROM_PSRAM`): the firmware is copied from the flash (DIO at 80 MHz) to PSRAM at boot
 (0.4 s, about 3 MB of PSRAM) and runs from there, so a chain whose PSRAM data evicts code lines does not pay flash misses.
 The stages' code in IRAM and the FIR amp's taps and histories in internal RAM gained nothing on top.
- The ESP32-P4 emulator charges about one cycle per instruction and its timing moves by several percent with code layout, so
  compare variants on the same build and quote p99 from `run_emu.sh`; it is not silicon timing.
- FIR amp (`fir_amp.hpp`, `fir_amp_design.hpp`): input FIR -> tube stage (gain computer, saturation curve at 16x, or 8x in two bands
  when Clarity is on) -> output FIR (amp x cab), with EQ, compressor, pick and noise gate stages (the noise gate is
  `dsp::NoiseReducerCore`, the chain's noise reduction). A profile is three tables of 256
  gains (bin k at k x 86.13 Hz: `amp_input`, `amp_output`, optional `cab`), 21 knob positions 0..1 and three scalars; unknown keys
  and out-of-range values are rejected.
  - Resonance of the cab (`low_cut_hz` 20 to 400, `low_cut_q` 0.4 to 4, 0.71 by default; optional, none without the first): a second-order
    high-pass after the amp, ours, not the reference model's. The tables have one point per 86 Hz, too few for the bump and the slope of a
    closed 4x12 near 100 Hz. A profile without the keys sounds as before; a version before them refuses a profile that has them.
    Figures in `doc/MEASUREMENTS.md`. Cost on the P4 not measured (one biquad, ASSUMED under 0.5% of a block).
  - Knobs are live. A model that has knobs returns a `ModelControls` from `NeuralModel::controls()` (networks return nullptr):
    values in display units (Gain 0..10, Bass -5..5, Volume in dB), set from the control thread. For the FIR amp the control thread
    computes the complete settings (`FirAmp::Settings`; the output FIR is designed again only when a cab knob moved) and hands
    them over through `Handoff`; the audio thread takes the newest at the top of a block (`FirAmp::apply`: taps swapped, no
    allocation). The three gains glide over 10 ms (a design choice), a stage that switches on starts from a cleared state, and
    settings that arrive before the first sample are taken as they are. 20 knobs (`kKnobs` in `fir_amp.cpp`); `clean_gain` stays
    as the profile has it.
  - In a preset the knobs are `"model": {"path": ..., "knobs": {"gain": 6.5, "bass": -2}}` (display units; unknown keys and
    out-of-range values are rejected, and so are knobs on a model that has none). `preparePreset` takes the knobs a preset does not
    set from the model file; a saved preset holds all of them. They live in `GuitarPreset::amp` and are the parameters of the Amp
    row of the effect table (`ampKnobsInfo()`), so `SetEffectParam`, revert and save work as for any effect. The first six (Gain,
    Bass, Middle, Treble, Presence, Volume) are the main ones (`EffectInfo::mainParams`, `EffectState::mainParams`): the Effects
    screen shows those and a "More settings" button for the others (`UiPresenter::toggleEffectDetails`).
  - `tests/fixtures/packages/guitarist` has a preset on a synthetic profile ("Amp with knobs") to try them on the desktop node.
  - Limits: the cost estimate is the one of the profile as loaded (turning Clarity on or off changes the oversampling, the estimate
    does not follow); the profile's cabinet cannot be switched off. Measured on the host control thread: a knob set takes about
    10 us, a cab knob 3 ms (the output FIR is designed again). ASSUMED: not measured on the ESP32-P4, where a cab knob may be slow
    enough to lag behind a dragged slider.
  - The two FIR are designed at load on the control thread (256 and 512 taps at 44.1 kHz, the rate of the tables), then converted to
    the device rate in the frequency domain (311 and 590 taps at 48 kHz, padded with leading zero taps to 312 and 592).
    `loadNeuralModel(..., sampleRate)` takes the rate; 44100 and 48000 are supported.
  - `FirAmp::Fir` has two forms over one linear history. Calls made of whole blocks of 64 samples (the P4, the desktop, the
    plugin) go through a partitioned FFT convolution, without any delay; any other size goes through the direct form, a
    group of four samples at a time. They differ by rounding only, and the filter may change from one to the other at any group
    (the first block after another size stays direct: the past has to be transformed again). At 32 samples per block the P4
    pays the direct form: about twice the share of the core.
  - The curve runs at 16x (8x with Clarity), then two low-passes: their state after a whole sample is computed in one step
    from the state before and the 16 values (`firamp::Decimator`: the same filter, nothing approximated). `fir_amp_stage.cpp` is
    the portable reference; the P4 has an assembly kernel (`platforms/esp32p4/main/fir_amp_stage_p4.cpp`, registered by
    `setStageKernel` in `app_main`, one input only: Clarity stays portable): a change of one goes to the other.
  - `platforms/esp32p4/probes/fir_amp/run.sh [flash]` prints the cycles per block, the error against the reference model and
    the kernel against the portable stage (must say OK).
  - Samples are processed in groups of four (the envelopes look at the last sample of each group), so the output is 3 samples late
    at any block size (`FirAmp::kLatencySamples`); the rate conversion adds about one sample of delay per FIR at 48 kHz.
  - `tests/fixtures/guitar/fir_amp_*.json` are synthetic profiles (tables from formulas) and `golden_fir_amp_*.f32` hold the input
    then the output (float32, 44.1 kHz) of the double precision reference model for them. They are generated outside this
    repository, not by `guitar-fixture-gen`. Measured: -70 dB error against the reference at 44.1 kHz, harmonics of a steady note
    within 0.08 dB between 44.1 and 48 kHz.
  - Cost on the P4 (model alone, 64-sample blocks): 13.9% of a block, 15.4% with the profile's noise gate (16 of the pedal's first 17 amps),
    17.7% with Clarity. It was 37 to 39%. `estimateCost` stays ASSUMED.

## Audio files and recording

- One file at a time, on demand (no playlist): `.mp3` and `.wav` anywhere in the media folders (`config::listMedia`: every folder of the
 package up to 4 levels except `models/`, `impulses/` and `presets/`; hidden files left out; at most `limits.maxTracks` = 256). The media
 source is the package, or `ControllerSettings::media` when set (the P4: the package in flash, the files in `/JamZero` of the microSD card).
 Commands `PlayTrack` (index), `StopTrack`, `SeekTrack` (ms; a finished track restarts there), `SetTrackLoop`, `Record` (start/stop),
 `RenameTrack` (index, new name) and `DeleteTrack`; state in `DeviceState::tracks` (`folder`, `recording`), `player` (`loop`) and `recorder`.
- Loop: the whole file. At its end the decoder seeks to 0 and the resampler keeps its history, so there is no seam (an MP3 keeps its encoder
 padding, a short gap). Turning loop off takes effect once the decoded ring has played (up to 0.7 s, it may already hold the next pass).
- WAV (`player::WavStream`, `decoder.hpp` `openDecoder`): PCM 16, 24 and 32 bit, float32, WAVE_FORMAT_EXTENSIBLE, any channel count (the first
 two are played, one is doubled); played at int16. A file whose data size is wrong (a recording cut by a power loss) is read to its end.
- Recording (`player::Recorder`): what is heard, the node's output after the fades (`NodeHost::setOutputTap` on `FadingOutput`, so a mode or
 preset change is in the file as it was heard), stereo 24-bit WAV at the node rate, to `recordings/rec-NNN.wav` (NNN one past the highest
 number there). The audio thread copies each block into a 2.7 s int32 ring (1 MiB, PSRAM on the P4; lock-free, no allocation); the service
 thread writes 4096-frame chunks and rewrites the header every 2 s with an fsync, so a power loss keeps all but the last 2 s. A card too slow
 for the ring drops frames (counted, `RecorderState::droppedMs`, shown in red); a write error stops the recording with the reason; a file
 stops at 4 GiB (the WAV limit). The ring size is ASSUMED to cover a card's write stalls (not measured on the P4).
- Rename and delete apply to files of `recordings/` only (names: at most 64 characters, no `/`, no leading `.` or space; `.wav` is kept);
 the file being recorded is refused; a file that plays is stopped first; a name taken is refused. Both rescan the list.
- In a room: the playing file is mixed into every stream the node sends (`SendStreamConfig::mixInputId`, the track input at its fader
 gain, ramped per block), in stereo in every mode. A track is never a stream of its own on the network. The local mix
 hears it at the same fader.
- UI: the Player tab shows when there are files or the card can be recorded to. One folder at a time (Back, subfolders with their file
 count, files), opening where the loaded track is (on a computer, listed again every 2 s); Loop and Record (elapsed time, red while recording) next
 to Play; Rename (keyboard dialog) and Delete (confirmation) on the loaded track when it is a recording. ui-sim edits a copy of the
 package, so recording works there.
- `libs/player`: `Mp3Stream` (minimp3 in `third_party/minimp3`, streams through `IFileSource::readRange`, ID3v2 skip, exact duration from a Xing/Info frame else a CBR
 estimate shown with "~"), `Resampler` (exact rational polyphase, 32 taps, int16, kernel registry `setResampleKernel`), `TrackPlayer` (decodes into a stereo int16 ring; the audio
 thread only reads it).
- The decoder runs on a control/service thread: the owner must call `NodeController::service()` (player and tuner; `servicePlayer()` alone still works) every few ms (the simulator does it per block; on the P4 it is
 `playerTaskMain` in `main.cpp`: its own task on core 0, priority 8, 5 ms period, 24 KiB stack, 17.5 KiB measured). If it is late the player counts an underrun and outputs silence.
 A read error mid-track ends the track.
- Seek: `Mp3Stream::seek` lands on the sample asked for in a file of constant bitrate (from the size of its frames, restarting 4 frames earlier for the bit
 reservoir); with a variable one it uses the Xing table, else bytes proportional to time (accurate to a few frames), restarting 2 frames earlier. `TrackPlayer::seek` fades out, moves the same stream when the audio thread is silent, and fades in; the UI bar is a slider that sends the jump on release.
- The resampling filter bank is designed in float (the P4 has no double FPU): starting a 44.1 kHz track costs about 3M cycles (7 ms) instead of over a second in double.
- The track is a stereo local input (`domain::kTrackStreamId` = 50); the track level is its stream gain.
- `ui-sim --tap nav_player --tap track_row_0 --tap track_row_1 --wait 2000 --screenshot out.png` opens the `tracks` folder and plays its file headless.
- The PIE resampling kernel (`platforms/esp32p4/main/resample_pie.cpp`) must stay bit-exact:
 `platforms/esp32p4/probes/resample_pie/run.sh` must print 0 samples differ.

## Tuner

- `libs/tuner`: `PitchDetector` (std only, ported from the motp project: YIN on a 12 kHz decimated copy finds the period, a difference search at the full
  rate refines it; analysis every 42.7 ms over an 85 ms window; 40 Hz to 1 kHz; silence below -54 dBFS, ASSUMED) and `TunerEngine` (sample ring written by the audio
  thread, analysis on the service thread, median of 3, note hysteresis, 0.4 s hold, A4 = 440 Hz).
- The node taps the capture channel of `NodeConfig::tunerInputId` (the guitar input of Guitar) before any gain or effect. `SetTuner` (`Command::setTuner`)
  turns it on: the master output and the stream sent to the room go silent (`AudioNode::tuning_`), `DeviceState::tuner` carries the reading
  (`available`, `active`, `voiced`, note 0-11, octave, cents, Hz). `Device::setTunerReading` ignores a reading when the tuner is off.
  `carryState` keeps the tuner on across a preset or room change; a mode without a guitar input refuses it (`Unsupported`).
- UI: `Screen::Tuner` has no tab, the Home screen has a Tuner button (`home_tuner`). `ViewModel::tuner*` holds the note text, the cents, a hint and
  `tunerBubblePermille` (1000 = the ring; 1.2% per cent). In tune = within 3 cents (a UX choice). Opening sends `SetTuner(true)`, every other screen sends `SetTuner(false)`.
- Monophonic only: a chord gives the common period (a power chord reads two octaves low). Pluck one string and let it ring; the first 100 ms after the attack
  are less stable (the pitch of a plucked string glides).
- Cost: not measured on the ESP32-P4 (ASSUMED 5-6% of one core); on the P4 it runs on the service task (`playerTaskMain`:
  `NodeController::service()`, core 0, priority 8, 5 ms).

## Effect stages (pitch, delays, drive, reverbs)

- Noise block (row `gate`, "Noise reduction", on by default; `dsp::NoiseReducer`): the noise reduction of the FIR amp
  profiles for every preset, then a hard gate when really needed (`Hard gate`, off by default: the former noise gate,
  `dsp::NoiseGate`, its threshold and release). The reduction never turns the level down: while the signal is quiet it
  cancels mains hum (the signal minus itself one mains period earlier: 50 Hz, or 60 Hz in More settings, and all their
  harmonics) and a sliding low-pass takes the treble away, opening at once on a pick attack and closing slowly. Its
  `Reduction` knob (0..10, 0 = off, default 6) is the FIR profiles' noise gate law (knob / 10); the level it treats as
  quiet also follows the gain of what comes after it: the chain measures it on quiet blocks (-90 to -40 dBFS at the noise
  block, power after the amp over power before the free stages, averaged over about 130 ms; `GuitarChain::followingGainDb`),
  and the threshold rises 0.5 dB per dB above 24 dB (at most 24 dB either way). A FIR profile whose own noise gate knob is at 1 or
  more (of 10) keeps its own, and the chain's stands aside (no double reduction); below 1 it hardly acts (the Marshall 1959
  conversions hold 0.12) and the chain's runs. The default 6, the 24 dB reference and the 0.5 slope
  are ASSUMED (set from the user's FIR profiles, whose gate is 0 or about 7 on a high-gain one; to be set by ear on the
  board). Preset file: `"noise": {"reduction", "mains_hz"}`, `processors.noise` (default true) and `processors.gate` (the
  hard gate, default false), so older presets get the reduction and keep their gate. Measured on the host: the NAM fixture
  amplifies quiet noise by 23 dB; at full reduction hum at -66 dBFS and the treble of hiss at -70 dBFS drop by more than 40
  and 20 dB, a note at -12 dBFS passes at 80 dB SNR. Known: a lone click in silence comes back inverted and low-passed one
  mains period later (the hum canceller), as in the FIR profiles; the reduction itself costs 1.3% of a
  block on the P4 (`probes/fir_amp`), the gain measurement after it is not measured alone. Tests: `test_dsp` (`NoiseReducer`), `test_guitar_chain`.
- Chain order: trim, noise block (reduction, then hard gate), 4 free stages (before the amp), amp, cab, EQ, 4 free stages (after the amp), output gain. A free stage is a type (`dsp::StageType`)
  with up to 27 parameters (`dsp::kMaxStageParams`), or an empty slot; the effects list shows the used slots plus an "Add effect" row per zone while the zone has room.
- `libs/dsp`: `StageEffect` (interface), `PitchEffect`, `DelayEffect` (kinds Single, Dual, TwoTap, Serial, Rhythm), `StageSlot` (the audio-thread owner of one slot: the control thread
  builds a new effect and hands it over through `Handoff`, the audio thread cross-fades old to new in 10 ms, parameters travel in atomics tagged with the type) and
  `stage_registry` (`makeStageEffect`, `estimateStageCost`). Adding a type = a `StageType` value, an effect class, a registry case and a row in the table below.
- Effect types, parameters and ranges live in `libs/guitar/effect_table.cpp` (`kStages`, with the preset key and the default of each parameter). The table also
  builds the row layout (`effectLayout`) that device state, commands and the Effects screen index.
- What each effect and each parameter does, in plain words, and the real product an effect takes after (`inspired_by`, empty for our own designs) are in
  `libs/guitar/src/effect_notes.cpp` (`effectNotes`, `paramNote`; a line without an effect is shared by every effect that has the key). `describe` sends them, for a
  client that sets effects without hearing them; the screens do not show them. A new type needs its lines there (`test_control` fails without).
- Pitch (the whammy, ported from the motp project; `PitchShifter` is a variable-speed delay line whose read head jumps by one period of what is played): two
  independent voices (interval -24..24 semitones, fractional allowed, level 0..100%) plus the dry level, so one stage gives a double voice such as -12 and +24. A voice
  at level 0 is not run. No glide: a new interval is reached within one block. Unison goes straight through the dry path. Single precision only (the P4 has no double FPU).
  - Period: one `PeriodTracker` per stage, shared by the two voices, follows the period of the input: the correlation of the newest 10 ms with the signal before
    them on a four-times decimated copy, one lag per input sample, so a full measurement takes 6 ms and no block pays for it alone. The first strong peak wins
    (one period, not several) and the measurement ends there when nothing can beat it. The period measured last is kept while it still matches, unless a shorter
    one comes within 0.02 of the best (ASSUMED figure: a plucked fifth has shorter peaks at 0.945 to 0.951 against 0.999, which a plain 0.05 rule takes now and then).
  - Jumps: going up the head jumps back one period when it is one period from the write head; going down it jumps forward once it lags one period plus 4 samples.
    Either way the matching spot is searched at the head, only within 8 samples of the tracked period (17 windows of 10 ms, every second sample). A match under 0.5
    is not trusted: going down the head waits for the next measurement as long as the line allows, going up it jumps anyway.
  - Fade: the old and the new head are crossfaded until the next jump is due (at most 100 ms), so two heads always play and nothing steps at the jump rate.
  - Pick attack: when the input power over 1 ms exceeds 8 times the power over 30 ms (a step of about 12 dB), the head goes next to the write head with a 1 ms fade
    (going down, a fade still running from an earlier jump is cut to 1 ms instead when the head is already there) and the tracker measures afresh from 2.5 ms later.
    For 10 ms the long average then follows the short one up, so the crests of the new note do not pass for further attacks. These figures and the fade length are
    ASSUMED (set from measurements, not tuned by ear).
  - `test_stages` checks the precision of a tone, chords, the delay of a note after a pause and after an attack, and the tracker.
  - Limits: a chord is one common period late (24 ms for E2+B2) and its notes are pulled towards that period (a few cents, by construction of a period-long
    jump, not measured note by note); an attack less than about 12 dB above what rings is played by both heads, one period apart; the search covers periods
    up to 27.5 ms (chords with a longer common period were not measured). Until the tracker has a new note (after a slur, or the first 20 ms after an attack) the
    jumps still use the period of the note before: in the 50 ms after a slur the energy outside the new note's partials is up to 3.3 dB above what a search at
    every jump gave, and the same from then on (throw-away measurement, not in the tests).
  - At 48 kHz a voice holds a 4096-sample delay line and two match windows (20 KB), the tracker 5 KB. The search is spread over
    blocks and shared, windows are copied out of the ring before the dot products, and the read has no 64-bit to float
    conversion nor division per sample: each of these was costly on the P4.
- Pitch sequencer (`PitchSequencerEffect`, `StageType::PitchSequencer`, key `pitch_sequencer`, category Pitch, model "Sequencer"; ported from the motp project): one
  `PitchShifter` voice with its own tracker whose interval steps through up to 16 steps (`step_1`..`step_16`, -24..24 semitones), `steps` of them used, each step
  one note `division` long (0 = 1/4, 1/8, 1/8T, 1/16, 1/16T, 5 = 1/32) at `tempo` BPM; the interval glides linearly to the next step over `glide_ms` (the whole
  jump, as in motp), unison steps play the dry signal (no comb filter) and `mix` crossfades dry and shifted. The node has no clock: the pattern runs free from
  the moment the stage starts (no host tempo or transport, also in the plugin). The default pattern is motp's (Map of the Problematique octaves, 16ths).
  `EffectParamInfo::labels` names choice values (Division shows 1/16) and `guitar::stageSteps` marks the list of steps: the effect page shows the used steps
  only, with Add step / Remove step (`UiPresenter::addStep`). The shifter's input low-pass is set once for the highest step
  (`PitchShifter::setFilterFloor`; following the ratio it rang at every step change), fully wet the shifted signal stays on
  unison steps, and each step restarts the head next to the write head with the shortest fade (`PitchShifter::restart`; a fade
  sized for the step before let the head run into the write head and play the note unshifted). `test_stages` checks the
  tempo at any block size, transparency, clicks and every octave step of the pattern on a sustained note.
- Synth sequencer (`SynthSequencerEffect`, `StageType::SynthSequencer`, key `synth_sequencer`, category Pitch, model "Synth Sequencer"): the pitch
  sequencer's steps played through synth voices, after the intro of Map of the Problematique. A step at 0 opens the direct voice, a step below 0 adds
  the shifted voice under it, a step above 0 plays the shifted voice alone, held. Each voice has a resonant low-pass (Resonance 0..10: Q 0.7 to 11; Cutoff)
  and an envelope (Decay) that start again at every step; Snap adds level and a filter sweep in the first 12 ms. `Synth` (%) mixes the voices with
  the plain sequenced sound. One `PitchShifter`: only one shifted voice is open at a time. The pattern starts over with the first note after half a second of silence.
  - Fat (0..10) saturates the voices, relative to the level played, and keeps the guitar's lows (under 380 Hz) below them, most under a high step.
    Punch (0..10) closes the sound over the last 12 ms of a step and opens it again with an accent; an amp after the stage flattens most of it.
  - The defaults are the settings chosen by ear with a guitar before a high-gain FIR amp (D4 Lead), on the P4 without a fuzz: 125 BPM, Snap 2.2,
    Resonance 4, Cutoff 8350 Hz, Decay 80 ms, Octaves +6 dB; Fat and Punch at 0. Such an amp flattens Octaves: its Direct mix (1) makes the synth stand out. The
    voices' fixed figures (attack, release, sweep, sustain, levels, gap, body) are ASSUMED. Octaves (-12..12 dB) moves the level of the shifted voices against the direct one. 27 parameters, the most a stage can have.
  - Cost on the P4: about 16% of a block with a guitar played, before Fat and Punch were added (not measured with them). `test_stages`; figures in `doc/MEASUREMENTS.md`.
- Songs (`config/sequence.hpp`, `dsp/song_map.hpp`): a preset may name a sequence file (`"sequence": {"path": "sequences/x.seq", "autoplay": true}`),
  which names an audio file of the media folders. Choosing the preset plays it (not at boot; a preset without it stops it), and while that file plays,
  whoever started it, both sequencers take their steps and timing from the sequence; otherwise they run their own pattern.
  - The place comes from the player at every block (`IPlayhead`: frames played since the start of the file, read on the audio thread before the
    guitar is processed), so there is no second clock: no drift, and jumps, loops and underruns are followed. A jump in an MP3 of variable
    bitrate is not exact (`IDecoder::exact`): the sequencers then run free until the file starts over. Constant bitrate and WAV are exact.
  - The file is plain text, one statement per line, `#` for comments: `file tracks/song.mp3`, `tempo 125.02`, `bar 1 at 1.1386` (seconds; several
    lines for a tempo that moves), `offset 0` (ms, positive = later), `level -6`
    (dB, the audio file, on top of the track's fader), `steps 16`, `A = down dry up*2 -5 -` (a step: semitones, down, dry, up, or
    `-` for the effect's own), `play A*4 (A B)*8`. At most 64 KB and 16384 steps. A broken file fails the preset with its line number.
  - It is read again when the song starts and, on a computer, every second while the node runs (`ControllerSettings::watchSequence`): an edit
    is heard at once, a broken one is reported (stderr) and the old one keeps playing. No editor on the screen.
  - `tools/song_sync.py` measures the tempo and the first bar of an audio file and writes them; `tools/pitch_patterns.py` reads the patterns of a
    recording. Times are those of our player, which keeps the silence an MP3 encoder adds at the start.
  - The steps follow the file at the output; the guitar comes the round trip later (a few ms), as any live playing. Not measured on the P4.
- Delays (`DelayEffect`, six kinds, one shared character block): Single (one tap), Dual (two lines with cross feedback and a balance), TwoTap (two taps of one line),
  Serial TwoTap (two taps, then a second line fed by the first tap) and Rhythm (four taps with their own ratios and volumes). Parameter names and grouping follow common multi-effect practice; the sound is our own model.
  Every kind ends with the same 11 parameters: low cut, high cut (Hz, on everything written to a line, so the first echo is shaped like the repeats), modulation (slow wobble, up to 3 ms),
  flutter and flutter rate (fast, up to 0.6 ms), grit (saturation, linear for small signals), ducking (echoes lowered while the input is loud), swell (the input rises
  over up to 800 ms after a pause), reverse (blend of a backwards-read echo: two windowed heads, window = delay time capped at 0.6 s), infinity (feedback 100%) and freeze (input off,
  loop held, cuts bypassed). Mix is additive: the dry signal is always unity. Times 20..1000 ms, feedback up to 95%, ratios 25..100% of the time, smoothed over 30 ms (a change bends the echoes).
  A line is 2 s of float (about 390 KiB, two lines for Single, Dual and Serial: PSRAM on the board); a reset clears none of it, nothing is read
  beyond what was written since.
  - Tempo: `note` (Off, 1/2 to 1/16 with dotted and triplet; Dual has one per line) replaces the time at `tempo` (40..300 BPM), halved while longer than
    2 s. A preset has one tempo: every stage with a `tempo` parameter (the delays, the pitch sequencer) has the same, `NodeController` copies a change to
    the others and a new stage takes it (a file with several keeps them until one is set). The page has a Tap button beside the tempo
    (`UiPresenter::tapTempo`: the mean of the last 8 beats at most, a pause of 2 s or a beat 25% off starts again; it counts when the finger lands; the first
    tempo tapped puts a delay whose note is off on 1/4); moving the time turns the note off. The tempo only sets a length: no beat phase, no host tempo in the plugin.
  - `width` (0, the default, to 100%): the echoes leave the middle, at the same power. Single: one side then the other (ping-pong, through a second line that
    runs only then); Dual: line 1 left, line 2 right; the taps of the others in turn, the shortest on the left; the serial line stays in the
    middle. The dry signal keeps its own two sides (`perChannel`); before the amp everything is folded to mono. Analog or tape character is a setting of the cuts, flutter and grit, not a type.
  Not built: a pan per tap, smear, Chorus, Dual Crystal, Quad and Legacy delays, anything with chromatic voices.
  `estimateStageCost` is ASSUMED. Per-block cost does not depend on the delay time.
  - Crystal (`Kind::Crystal`, key `delay_crystal`, category Delay): a TwoTap whose echoes play backwards, faster or slower, inside the loop, so each repeat moves by
    the interval again (an octave: 400 Hz comes back at 800, 1600, 3200 Hz). The principle is the Kemper manual's; the sound is our own. Pitch 1
    and Pitch 2 (one per tap, -24..24 st, both +12 by default; +7 is the other usual choice), and `reverse` (100% by default) is its share against the
    plain echoes. Each tap reads slices under two complementary windows, the middle of a slice its time back, so a slice reaches twice the
    time: 1 s at most (a longer note is halved). Infinity and freeze hold the loop without the transposition. Linear reads: what passes
    24 kHz once transposed folds back (the high cut, 7 kHz by default, holds it). No smear (a diffusion), no second crystal loop. Cost on the P4: 14.3% of a block.
- Fuzz Maker (`FuzzMakerEffect`, `StageType::FuzzMaker`, key `fuzz_maker`): a transient circuit simulation of a fuzz pedal, vendored from the separate fuzz-maker project
  (`cpp/fuzzcore` at commit b8efb76, in `libs/dsp/src/fuzz_maker/`; the local changes are `EngineT::recover()`, so a diverged circuit restarts on the audio thread without allocating, and the tracks of the pots).
  3 transistors (2N3904 + two AC128 germanium), 17 nodes, port-reduced Newton solver in single precision at 2x oversampling, knob laws and parts fitted on the real pedal by that project.
  Parameters: Volume, Gate, Comp, Drive, Stab (the five knobs, 0..10; defaults 6/0/5/5/3.7 are those of the fuzz-maker `Knobs` except Volume, which is 0 there (silent) and 6 here),
  then Input and Output levels in dB (the circuit sees 4 V for a digital full scale of 1.0; the output volts are scaled by Output, default -12 dB as in the fuzz-maker app: ASSUMED, set by ear in that project).
  The drive pot is linear, Stab and Gate follow a power law, set on the self-oscillations of a video and on captures (2026-12-22, both engines). A preset
  made before then sounds the same with its drive at 10 x (drive / 10)^2.22 (5 becomes 2.1, 8 becomes 6.1).
  Knobs glide in the engine (30 ms); the level changes ramp over the block. Not modelled: temperature and battery voltage (fixed at 25 C and 9 V), a stereo pedal chain.
  The pedal gates and self-oscillates by design (Gate, Stab): a silent input can sound.
  This full solver does NOT fit one core of the P4 (see `doc/MEASUREMENTS.md`) and `estimateCost` (ASSUMED 9000 cycles per sample) says so.
  Not run on the P4 firmware or the board. About 31 KB of state.
  The P4 firmware builds the same stage on a light engine instead (`JAMZERO_FUZZ_MAKER_LIGHT`, `libs/dsp/src/fuzz_light/ffl.hpp`,
  `fuzz_maker_light_effect.cpp`): the same circuit reduced to six junction unknowns, at 48 kHz without oversampling (more aliasing than the full
  solver). Measured on the board, the engine alone: 28-30% of a block played, 55% (worst block 140%) at 6/2/5/7/8, 68-70% self-oscillating. With a FIR
  amp some settings still give late blocks. From drive 8.5 to 9 the last transistor's base-collector capacitance doubles (`Core::slowed`): it switched
  too fast for a 48 kHz step and the whistle had spikes up to 20 V; the output is also held within the 9 V supply. `test_fuzz_light` runs it on the host against the full
  solver (level, harmonics, whistle, silence, knob grid, refused steps, recovery); its solver figures are not P4 timings. The declared `stageLoad` 0.45 is a choice, not a measured bound.
- Reverb (`ReverbEffect`, `StageType::Reverb` / `Ambience`, keys `reverb` / `ambience`, category Reverb): our own design. Input low cut and high cut, pre-delay
  (0..200 ms), four Schroeder allpasses (0.7, Ambience 0.6), then an eight-line feedback delay network (Hadamard mix, a one-pole damping at the high cut in
  the loop, half the lines modulated up to 0.5 ms). Reverb: Mix, Decay (0.2..20 s, the time of the lows and mids to fall 60 dB; the highs die sooner),
  Size (lines 30..100% of 31.7..73.7 ms), Pre-delay, Width, High cut, Low cut, Modulation. Ambience: Mix, Size, Pre-delay, Width, High cut, Low cut; 12 early
  reflections (4..64 ms at full size, each from a left or a right wall) over a room tail at half level whose decay follows the size (0.15..1 s, a design
  choice). Mix is additive (dry at unity). The tail level is (1 - g^2)^(1/4) of the loop gain, so noise comes out within 3 dB of the input level from 0.5
  to 20 s (a design choice).
  - Stereo: the room hears the mean of the first two channels; the side is a second sum of the same lines (signs orthogonal to the mid's) and the
    reflections' walls. Each side is (mid +- Width x side) / sqrt(1 + Width^2): the level of a side does not move with Width, Width 0 is the one-channel
    output on both sides sample for sample. Measured on noise at Width 100%: L/R correlation of the wet signal under 0.2, each side within 1.5 dB of the mono room.
  - `test_stages` checks the decay, the pre-delay, mix 0 and no allocation. State 125 KB (Reverb) and 90 KB (Ambience). Not
    built: freeze, plate or shimmer models.
  - The loop runs in chunks of up to 64 samples (`processChunk`): input and early reflections sample by sample (the pre-delay may be
    shorter than a chunk), each allpass over the chunk, then the eight lines side by side one sample at a time in local variables.
    Every line and allpass is longer than a chunk, so a chunk reads them before writing them; the output is identical to the
    sample-by-sample version, sample for sample. On the P4 (an in-order core: a dependent float result waits 4 to 7 cycles, a
    taken branch about 5) the lines side by side give the FPU independent work.
- Spring reverb (`SpringReverbEffect`, `StageType::Spring`, key `spring`, category Reverb): the parametric spring model of Valimaki, Parker and Abel (JAES 2010)
  in the efficient form of J. Parker, "Efficient dispersion generation structures for spring reverb emulation" (EURASIP JASP 2011, article 646134).
  - Clf (the loud chirps below the transition frequency fC): a feedback loop at fs/4 (Butterworth order 8 decimation, `designBiquad` sections; the paper
    uses a Chebyshev), a Linkwitz-Riley 8 crossover at fC/2, the band above it through 50 allpasses (c + z^-3) / (1 + c z^-3) with c negated ("chirp
    straightening"), the band below through an integer delay and a first-order allpass that match the chain's group delay at the crossover (the paper's
    eq. 4 and 6), random modulation of the loop read with cubic Lagrange interpolation, then x4 back through a Butterworth order 8 at 1.05 fC (Hlow).
    fC = (fs/4)/3: 4 kHz at 48 kHz, fixed so the stretch is an integer (no interpolated allpass); the decimation factor is fs/12 kHz rounded.
  - Chf (the faint wide-band chirps): a full-rate loop, Linkwitz-Riley 4 at fs/4, the band below through 24 allpasses (c + z^-2) / (1 + c z^-2), c = -0.6.
    The paper has 100 and says this part is at least 30 dB under Clf and may be dropped; ours is about 24 dB under in level (-17.6 dB per hertz measured).
  - Two Clf springs (the second with a 0.87 loop and 0.9 times the coefficient) make the two sides, Chf is shared; Width 0 sums them on both sides.
  - Parameters: Mix, Decay (0.5..6 s, the lows), Dwell (0..10: -12..+12 dB into a cubic soft clip, unity at 5, like the input knob of an amp reverb),
    Size (loop 25..75 ms), Dispersion (allpass coefficient 0.35..0.75: a sharper and longer bend at fC), Width, Low cut (default 150 Hz). Every constant
    (fC, chain lengths, coefficients, loop lengths, Chf level and decay, modulation depth, output gain 2) is ASSUMED: the paper gives the structure only.
  - `test_stages` checks the chirp delay at fC, the echo period, the decay, the level, the L/R correlation, mix 0 and no
    allocation. A one-channel output is the mean of the two springs. Known: the crossover leaves the small notch at fC/2 that
    the paper describes. State about 20 KB; the three full-rate order 8 low-passes and the Chf chain cost the most.
- Compressor (`CompressorEffect`, `StageType::Compressor`, key `compressor`, category Dynamics, the first of possibly several): Intensity,
  Attack and Volume, and Mix (parallel compression) in More settings. Our own design, meant to be simple: the rest is fixed.
  - Intensity (0..10) lowers the threshold from 0 to -40 dBFS (4:1, 12 dB knee; the ratio grows from 1:1 up to intensity 2, so 0 does nothing)
    and makes the level up, so a steady peak at -12 dBFS keeps its level at any setting. Attack: 0.5 to 50 ms. The release is the slower of two:
    80 ms after a pick, 500 ms once a sustained passage has charged it (150 ms). All these figures are ASSUMED (no listening test).
  - The makeup never pushes a pick past full scale (times the volume): what comes before the gain follows, at most 16 samples, is clipped.
  - Gain computed every 8 samples in dB, ramped over the next 8, the same at any block size; no latency, 88 bytes of state. One channel (a
    stereo input is folded to mono). It raises the noise between notes by the makeup; the noise block before it counts that gain
    (`followingGainDb`). Cost on the P4: 2.2% of a block. `test_stages`.
- Treble booster (`TrebleBoosterEffect`, `StageType::TrebleBooster`, key `treble_booster`, category Drive): Boost, Tone (0..10), Volume (dB), and in
  More settings Transistors (Germanium, the default, or Silicon) and Bias (0..10): the one-transistor booster of the sixties, after its published
  schematic. The whole circuit and the guitar's pickup in front of it, which its low input loads.
  - Boost is the pedal's pot (its audio taper): the level of what the transistor made, not its drive. Tone is the input capacitor: 5 is the original
    5 nF, 0 is 30 nF (nearly full range), 10 is 0.8 nF. Bias is R2: 5 is the original 68 kohm, from 46 to 185. At boost 10 it leaves several times full
    scale, as the pedal does.
  - At twice the rate, around the quiescent point (silence is exactly zero). One equation, the base-emitter voltage, solved by Newton steps (1 to 1.7 on
    average, at most 8): the forward current is one exponential table, the saturation another one that depends on no knob, so the bias only moves
    a few numbers. A change of transistor fades the sound out and back.
  - From NAM captures of a real pedal with both transistors (`doc/MEASUREMENTS.md`): the schematic's parts as they are, the germanium transistor's gain
    (100) and collector capacitance (36 pF), the silicon one's gain (200), the pot's taper.
  - ASSUMED: a single coil pickup (7 kohm, 2.5 H), as for the Round Fuzz; the saturation currents. Left out: the output's load on the pot (1%), the
    germanium's leakage and drift with temperature. Best as the first effect. No listening test.
  - Until 2026-12-22 it was a behavioural model: a preset made with it keeps its keys but does not sound the same (`tone` most of all).
  - Checked against ngspice: `tests/fixtures/treble_booster/reference.py`, `test_stages`. Cost on the P4: 7.4% of a block (7.3 predicted by `tools/p4_cost.py`).
- Centaur (`CentaurEffect`, `StageType::Centaur`, key `centaur`, category Drive): Gain, Treble, Output (0..10), the overdrive whose gain knob also
  mixes the clean sound in, after its published schematic (two independent analyses agree on every part value). The whole circuit but the input
  buffer (a 1.6 Hz high-pass, left out) and the bypass.
  - Linear networks: solved by hand with trapezoidal capacitors, one state per capacitor, so a knob can move at any time (stepped every 16 samples
    over 20 ms). Gain op amp: the same at twice the rate, saturating with its capacitors (the output stuck at the supply drives them). Diodes: a wave
    digital filter at twice the rate whose root, the antiparallel pair, is a 512-step table (its port resistance never changes): no exponential or
    iteration while it plays.
  - The two clean paths go through `HalfBand::through`, the exact delay of the half-bands (`dsp/half_band.hpp`, shared with the treble booster), and
    meet the saturated one in phase. The treble of the diodes that R15 and C11 bring back to the second half of the gain pot counts: without it the
    middle of the knob loses 2 to 6 dB above 1 kHz.
  - Three departures from the schematic, from recordings of two pedals (a KTR, a DIY clone; `doc/MEASUREMENTS.md`): the gain pot follows an S
    (`gainTrack`: little below 2, nearly all of it by 8), and C7 is 180 nF instead of 82 (the bass of the gain stage at high gain), and
    the gain op amp reaches one supply first (+2.8 and -3.6 V, the KTR only): loud notes at high gain get a second harmonic.
  - Full scale is 1.414 V (the codec's 1 Vrms). Output 10 is the pedal's own maximum, about 18 dB above its input at gain 0: the default is 2.5.
  - ASSUMED: the diodes (Is 2.6 uA, N 1.6, 6.5 ohm: 0.25 V at 1 mA, as those picked for this circuit measure) and the other op amps' swing (1.5 V short
    of the supplies). Not modelled: part tolerances, the op amps' speed and noise. No listening test.
  - Checked against ngspice: `tests/fixtures/centaur/reference.py` holds the netlist and writes the reference runs; `test_stages`. Cost on the P4:
    7.4% of a block.
- Screamer and Super Drive (`ScreamerEffect`, two kinds: `StageType::Screamer` and `SuperDrive`, keys `screamer` and `super_drive`, category Drive):
  the two overdrives with a mid hump, the same three knobs on both (Drive, Tone, Level, 0..10), after the published schematics of the green 808 and
  of the yellow SD-1 (the OD-1 with a tone knob), from the input capacitors to the tone stage and the level pot. Only what is above 720 Hz
  gets the full gain, silicon diodes in the op amp's feedback round it, and the clean sound is always added to it. Screamer: one diode each
  way. Super Drive: two one way and one the other (even harmonics), more gain (47 dB against 41), less lows, another tone stage.
  - One code, one table of parts per pedal (`ScreamerEffect::Parts`). Linear networks: trapezoidal capacitors at the node's rate. The feedback
    (its capacitor, the drive pot, the diodes) at twice the rate: a 512-step table each way made for drive 0, corrected for the drive by two
    Newton steps on the same table, so no exponential while it plays.
  - Full scale is 1.414 V, as for the Centaur. The default levels give a loud note back at its level at the default drive.
  - From NAM captures of two real SD-1 (`doc/MEASUREMENTS.md`), on the Super Drive: C3 is 15 nF (18 on the schematic), the drive pot 0.7 Mohm (1 there),
    linear with little at its two ends, and the output has an 18 Hz high-pass (its coupling capacitors), which the waveform needs more than the ear.
  - From 49 NAM captures of a TS808 reissue, on the Screamer: the schematic's parts as they are, the drive pot as the square of the knob, the tone pot
    slow towards both ends (`toneBend`: linear, nearly all it does was in the last twentieth of each end) and a 10 Hz high-pass at the output. It
    also matches recordings of a TS9.
  - ASSUMED: the Screamer's level pot turns as the square of the knob, the Super Drive's tone and level are linear; the diodes are the 1N4148's
    usual model. Left out: the buffers (but for their high-passes), the op amp's speed, swing and noise. No listening test.
  - Checked against ngspice: `tests/fixtures/screamer/reference.py`, `test_stages`. Cost on the P4: 6.9% of a block each
    (measured on the Screamer). Its two Newton steps are needed: one gives 7 to 13 dB more aliasing.
- Big Fuzz (`BigFuzzEffect`, `StageType::BigFuzz`, key `big_fuzz`, category Drive): Sustain, Tone, Volume (0..10), the sustaining four-transistor fuzz,
  after its published schematic (the values of the modern reissues). The whole circuit: booster, sustain pot, two transistor stages with a
  diode pair in their feedback, the tone control (a fade from a low-pass to a high-pass: the mids dip in the middle), the output stage.
  - Everything up to the tone control runs at twice the rate, around the quiescent point solved in `prepare` (so silence is exactly zero). Each of the
    three stages is one equation in one unknown (base less collector) from two tables (`dsp/curve_table.hpp`, shared with the Screamer: the
    transistor with its emitter resistor, the diodes with the feedback) and one Newton step from the half sample before (more give the same output and cost twice as much). A stage sees the next
    one's base half a sample late; the coupling capacitors are explicit (time constants of 1 ms or more).
  - From NAM captures of three real pedals (44 settings; `doc/MEASUREMENTS.md`): the coupling capacitors before the second and the third transistor (C4, C7)
    are 470 nF, not the schematic's 100: more lows go into the clipping. The three differ (one fits 1 uF); the pots are linear.
  - ASSUMED: the transistors (Is 1e-14, gain 590) and diodes are the usual models, the volume pot is linear; the booster saturates 0.6 V from
    base to collector; the output stage is linear. Left out: the transistors' own capacitances and noise. No listening test. It brings up whatever is quiet, noise included: keep the noise reduction on.
  - Checked against ngspice: `tests/fixtures/big_fuzz/reference.py`, `test_stages`. Cost on the P4: 17.5% of a block.
- Round Fuzz (`RoundFuzzEffect`, `StageType::RoundFuzz`, key `round_fuzz`, category Drive): Fuzz and Volume (0..10), Transistors (Germanium,
  the default, or Silicon) and Bias (0..10) in More settings: the two-transistor fuzz in a round case, after its published schematic. The whole circuit and the guitar's
  pickup in front of it, which its low input loads (the treble goes down, as with the pedal).
  - At twice the rate, around the quiescent point solved in `prepare` (silence is exactly zero). One equation for the loop of the two transistors, from
    tables of each with its collector resistor (when the first saturates the second is off, so one variable is enough), solved by Newton steps
    kept between two bounds: 1.3 to 1.8 on average, at most 10 (`kMostSteps`). Plain Newton jumps from one side to the other for good. A change of
    transistors fades the sound out and back.
  - From NAM captures of four real pedals, two silicon and two germanium (`doc/MEASUREMENTS.md`): C1 is 1 uF (2.2 on the schematic), and R3 5.6 kohm with the silicon
    pair (8.2 there, kept for the germanium one, whose real values go from 8 to 15): builders trim it to their transistors.
  - Bias is that R3: 5 (the default) is the values above, a unit is 12.7% (4.5 to 15 kohm in germanium, 3.1 to 10.2 in silicon); lower is louder (0.60 V at 0, 0.22 at 10 in germanium, fuzz 6).
    The tables of the second transistor are made again on the audio thread, one point every 16 samples into a spare set, then faded in over 10 ms inside the equation
    (only at the output it clicked), at most 2 units at a time: 0.1 s for a small move, half a second from one end to the other.
  - ASSUMED: a single coil pickup (7 kohm, 2.5 H); the transistors (germanium: Is 1e-7, gains 80 and 120; silicon: Is 1e-14, gain 300); linear pots.
    Left out: their capacitances, the germanium's drift with temperature. The guitar's volume knob only lowers the level here: on the pedal it
    also adds resistance in front of the input, which cleans the sound more. Best as the first effect. No listening test.
  - Checked against ngspice: `tests/fixtures/round_fuzz/reference.py`, `test_stages`. Cost on the P4: 11.7% of a block at rest,
    up to 16.9% on loud noise.
- Remy Drive (`RemyDriveEffect`, `StageType::RemyDrive`, key `remy_drive`, category Drive): Distortion, Filter, Volume (0..10; the filter takes the treble away as it goes
  up, as on the pedal), the hard-clipping distortion of the rat pedal, after its published schematic (two netlists that agree but for one coupling
  capacitor, 4.7 uF here). The whole circuit: the op amp and its two legs to ground (67 dB, more above 1.5 kHz), the diodes to ground, the filter, the JFET follower.
  - The op amp (an LM308) is slow and that is part of the sound: its input pair (a tanh) can give 0.3 V a microsecond at most, so 0.9 MHz of gain-bandwidth,
    400 Hz of bandwidth at full gain. One equation per half sample, u + K tanh(u) = q, one Newton step from the larger of its two
    straight lines (a second one changes nothing). The step's weights follow the loop's speed (`setDistortion`): the trapezoidal rule at full gain,
    nearly implicit at low gain, where the loop is 60 times faster than a step and would ring.
  - Everything from the op amp to the filter's capacitor runs at twice the rate; the diodes as in the Screamer (a table for the filter
    open, one Newton step for the others). The follower is its curve's first three terms.
  - From NAM captures of two real pedals (RAT 2, 69 settings; `doc/MEASUREMENTS.md`): the op amp reaches one supply first (+4.2 and -3.5 V: loud notes at
    high gain get a second harmonic), and the distortion and filter pots have the usual audio taper (`audioTaper`: two straight lines, 16% at half a turn).
  - ASSUMED: the op amp's other figures, the volume pot (the square of the knob). Left out: noise, the output's load. No listening test. The default volume
    gives a loud note back at its level.
  - Checked against ngspice: `tests/fixtures/remy_drive/reference.py`, `test_stages`. Cost on the P4: 9.5% of a block.
- Metal 2 (`Metal2Effect`, `StageType::Metal2`, key `metal_2`, category Drive): Distortion, Low, Mid, Mid freq, High, Level (0..10; 5 is flat for the low,
  mid and high), the high-gain distortion with a sweepable mid, after its service schematic of 1991. The whole circuit: a hump at 800 Hz (40 dB), the
  gain op amp (up to 48 dB), diodes to ground, two narrow peaks (105 Hz and 4.9 kHz), the low and high controls, the mid's Wien bridge. Left out:
  the switching, the buffers, two capacitors above 30 kHz; the coupling capacitors are one high-pass before the clipping and one after.
  - Every op amp saturates and its capacitors go on from there: each stage has two linear regimes solved by hand, no iteration. The op amps and the
    diodes (one table read, the conductance around them never changes) run at twice the rate, the rest at the node's, its resonances kept in place.
  - From 32 NAM captures of two pedals (`doc/MEASUREMENTS.md`): the op amps reach one supply first (+4.0 and -3.3 V), and the pots' tracks:
    distortion as the power 2.5 of the knob, low, mid and high steep in the middle, the mid's frequency a reversed audio taper. The schematic's parts are kept.
  - ASSUMED: the transistors' gain (300), the 1N4148's usual model for the diodes, the level pot as the square of the knob. No listening test.
  - Checked against ngspice: `tests/fixtures/metal_2/reference.py`, `test_stages`. Cost on the P4: 9.1% of a block predicted by `tools/p4_cost.py`, not measured.
- Morning Drive (`MorningDriveEffect`, `StageType::MorningDrive`, key `morning_drive`, category Drive): Drive, Tone, Volume (0..10), and in More settings High gain
  and High cut (off, on): the open-sounding, low-gain overdrive of 2010s boards, itself after a Marshall pedal of 1991. After its published schematics (two that agree,
  of the third version) and captures of the fourth. A gain op amp whose drive pot also feeds the next one, an inverting op amp with 6.8 kohm and two
  silicon diodes each way in its feedback, a passive tone control, a plain gain at the end.
  - The op amps, the diodes and the tone control run at twice the rate, the high-passes behind them at the node's. The diodes: one Newton step from the nearest of
    five tangents of their curve (`clip`), whose divisions are done when a knob or a switch moves. A switch fades the sound out and back (10 ms).
  - From 29 NAM captures of three pedals of the fourth version (`doc/MEASUREMENTS.md`): the first op amp's leg is 10 kohm and 10 nF alone, R5 12 kohm, C8 6.8 nF,
    less lows at the end (59 and 38 Hz), and no trace of the third version's JFET stage. The pots are linear, the knobs as marked.
  - High gain: its circuit is not published. What the captures show: 8.3 dB more before the diodes, nearly nothing in series with them (400 ohm), a high-pass
    at 80 Hz after. It fits less well than the normal mode. High cut is the schematic's 470 pF, not compared with a real pedal.
  - ASSUMED: the diodes (the 1N4148's usual model), the op amps' swing (+-4 V, seldom reached), the volume pot (the usual audio taper) and the last gain (5.6, from the
    volumes marked on one pedal). No listening test. The default volume gives a loud note back about at its level.
  - Checked against ngspice: `tests/fixtures/morning_drive/reference.py`, `test_stages`. Cost on the P4: 8.2% of a block predicted by `tools/p4_cost.py`, not measured.
- Phaser 90 (`PhaserEffect`, `StageType::Phaser90`, key `phaser_90`, category Mod): after its published schematic (three agree: ElectroSmash,
  GEOFEX with Nero Rox's mods, a DIY layout). Input high-pass (10 kohm, 10 nF, 470 kohm, 33 Hz), four allpass stages (47 nF into 22 kohm
  in parallel with a 2N5952 JFET, an op amp with 10 kohm and 10 kohm), dry and wet in equal parts, the output's high-pass (50 nF into
  150 kohm). Speed (0.1 to 8 Hz) is the only control shown; Version and Bias in More settings. Version: Script (no feedback) or Block
  (default: the last stage back into the first one's inverting input through 22 kohm, R28; the sources give 22, 24 or a 25 kohm trimmer).
  Bias is the trimmer of the gates: at 7 (the default) the triangle goes from Vgs 0 down to cutoff, the widest sweep; lower, the JFETs
  stay cut off for part of each sweep; higher, the sweep never reaches the bottom.
  - The gates follow a triangle; a JFET's conductance grows in proportion to Vgs above cutoff, so the corner moves linearly in hertz: the
    notches leave the bottom (64 and 372 Hz, 22 kohm alone) at once and climb evenly to the top. The former model swept evenly in octaves.
  - Each JFET is a square-law channel (ngspice's NJF, LAMBDA 0) with the signal across it, solved by three Newton steps per stage and
    sample (trapezoidal capacitors); in the block version the stages after the first are linearised where they were to solve the loop,
    which has no delay, then solved again. A loud note bends.
  - ASSUMED: VTO -2 V (the 2N5952 cuts off between -1.3 and -3.5 V), BETA 1.07e-4 so that Vgs 0 puts a corner at 1.6 kHz (notches up to
    660 Hz and 3.9 kHz): the sources give neither the LFO's swing at the gates nor the JFETs' IDSS, and the trimmer is set by ear on every
    pedal. The speed law, the LFO as a pure triangle (the gate network's 0.05 uF may round it), and the mixer as an exact sum (its PNP
    stage, its gain and the block version's treble cut are left out). Not compared with a real pedal, not listened to.
  - Checked against ngspice: `tests/fixtures/phaser_90/reference.py`, `test_stages`. Cost on the P4: 9.0% of a block (the former model 2.2%).
- Chorus (`ChorusEffect`, `StageType::Chorus`, key `chorus`, category Mod): Speed (0.1 to 8 Hz) and Depth, Mix in More settings (equal power; 50%
  = as much of each, 100% a vibrato). One delay line around 7 ms, a sine sway of at most 4 ms either way, shortened at fast speeds so the detune
  never passes Depth's (40 cents at 10), cubic interpolation, a 7 kHz first-order high cut on the copy. Stereo: the two sides sway in opposite
  directions; folded to mono (a stage or the amp after it) it is a two-voice chorus. Latency: none on the dry signal. Cost on the P4: 3.0% of a block. `test_stages`.
- Tremolo (`TremoloEffect`, `StageType::Tremolo`, key `tremolo`, category Mod): Speed (1 to 12 Hz) and Depth (10 = down to silence), Wave (sine or square,
  its edges rounded over 3 ms) in More settings. The loudest moment keeps the input's level, so the average goes down with Depth (no makeup).
  One channel. No tempo sync. Cost on the P4: 0.8% of a block. `test_stages`. The constants of both are ASSUMED (no listening test).
- Stereo spread (`SpreadEffect`, `StageType::Spread`, key `spread`, category Mod, model "Stereo Spread"): Width (0 to 100%), Tilt (-100 to 100%) and Low cut
  (50 to 2000 Hz): the two sides get a different tone, as two amps or two microphones give. No delay, no movement.
  - Left = input + S, right = input - S. S is the sound through a first-order low cut, then 24 first-order allpasses (300 Hz to 6 kHz, evenly in octaves) times
    Width, plus one allpass at 160 Hz times Tilt (above 0 the right side is the brighter one). So the two sides always sum to the input: nothing is lost in
    mono, and it does nothing before the amp. At 0 both sides are the input, sample for sample. It keeps the two sides of an effect before it. The
    treble comes out up to 3 dB louder on two speakers, since S adds power there.
  - Set on the guitar of one live recording whose two sides differ that way (Width 60, Tilt 75, Low cut 1200): how alike they are in each octave and which
    is the brighter. The defaults are 60, 50 and 1200. ASSUMED: the allpasses' range and number, the 20 ms glide. No listening test.
  - Cost on the P4: 3.6% of a block predicted by `tools/p4_cost.py`, not measured. `test_stages`; figures in `doc/MEASUREMENTS.md`.
- Equalizer (`EqualizerEffect`, `StageType::Equalizer`, key `equalizer`, category EQ): an EQ to place anywhere, before the amp or after it (the
  chain's own EQ stays where it is, after the cabinet). Low, Mid, High (+-15 dB) and Volume; in More settings the middle's frequency (200 to
  5000 Hz), a low cut and a high cut (12 dB per octave, off at 20 Hz and 20 kHz). Shelves at 150 Hz and 3 kHz, bell Q 0.8: ASSUMED (no listening
  test). State variable filters whose knobs glide with a time constant of 8 ms; a flat band is not run, so a flat equalizer changes no sample.
  It keeps the two sides of a stereo effect before it (`StageEffect::perChannel`) and runs one channel otherwise. Cost on the P4: 1.1% of
  a block flat, 3.0% with everything on. `test_stages`.
- Stereo chain: `StageEffect::perChannel` marks an effect that keeps the two sides it is given (the equalizer, the delays, the stereo spread). `StageEffect::stereoOutput` marks an effect whose first two output channels differ (the three reverbs, the chorus, the stereo spread, a delay with some width). `GuitarChain` runs the fixed stages
  (trim, gate, amp, cab, EQ) on the first channel alone; the stages get two channels, and `StageSlot::setStereoInput` / `stereoOutput` tell whether they
  differ. A mono effect after a stereo one hears their mean (`StageSlot` writes it into the first channel and copies the effect's output to the others),
  and so does a fixed stage. The output gain runs on two channels while
  they differ. The node's guitar input has two channels fed from one capture channel (`LocalInputMap::captureChannels`); the stream sent to the room
  is stereo in every mode (`SendStreamConfig::channels` 0: the input's), so a stereo effect or a track on the card reaches
  the room as it is heard here. A room slot has two channels and a mono stream (an older node, a one-channel line input) is
  copied to both (`AooSession`, from AoO's format event: AoO's sink silently drops the channels it lacks; `test_aoo_session`).
  The cost: about 2.3 Mbit/s of audio per stream at 24 bits (plus about 0.4 of headers), and twice each slot's jitter buffer
  memory; the packet count does not change.
- Preset file: `"stages": {"pre": [...], "post": [...]}`, each stage `{"type", "enabled", "params": {key: value}}` (at most 4 per zone, unknown keys and out-of-range values rejected);
  absent keys take the type's defaults. The older `whammy` and `processors.whammy` keys are gone.
- Commands: `SetEffectType(row, type id)` puts a type on an empty slot, replaces the type of a used slot (defaults restored) or removes the stage (empty id);
  `MoveEffect(row, ±1)` moves a stage one place (`guitar::moveStage`: within its zone, across the amp at the edge when the other zone has room). The rows
  then change; `EffectState::zone` / `position` let a surface follow a stage. Types belong to a category (`guitar::stageCategories`: Drive (Fuzz Maker, Treble Booster, Centaur, Screamer, Super Drive, Big Fuzz, Round Fuzz, Remy Drive, Metal 2, Morning Drive), Delay, Pitch (Pitch, Sequencer and Synth Sequencer), Reverb (Reverb, Ambience and Spring), Mod (Phaser 90, Chorus, Tremolo, Stereo Spread), Dynamics (Compressor; "Dyn" on the screen), EQ (Equalizer);
  `EffectTypeInfo::category`, `categoryName`, `model`) and the controller lists them grouped by category; `stageMainParams` gives the controls a page shows
  first (a delay's own, the Fuzz Maker's five knobs, the Round Fuzz's fuzz and volume, the Morning Drive's drive, tone and volume, the Treble booster's boost, tone and volume, the Compressor's three, the Phaser 90's speed, the Chorus's and the Tremolo's speed and depth, the
  Equalizer's three bands and volume).
- The Fuzz Maker is left out of the P4 firmware (`JAMZERO_FUZZ_MAKER` OFF in its CMake; `dsp::stageTypeBuilt`): it does
  not fit a core there, and preparing it needs about 20 KB of stack (`CircuitT::dc_point()`), which overflowed the control
  task. Without the option the type is in no list, `describe` or command, and a preset naming it is refused at load. Known,
  not fixed: `recover()` runs the same `dc_point()` on the audio thread (12 KB stack on the P4), so the stage would need that
  state preallocated before it could run there.
- The cost of each stage on the board is a table in `doc/MEASUREMENTS.md` (Effect stages); `stageLoad` in the P4's `main.cpp`
  holds it rounded up.
- Stage guard: `ControllerSettings::audioLoad` (the audio thread's load, a fraction of a block smoothed over about 0.5 s) and
  `stageLoad` (the cost of a type on this platform) make `SetEffectType` and switching a bypassed stage on answer `Overloaded`
  ("Not enough processing power for ..." on the screen, `overloaded` 1005 in the protocol) when the load plus the stage's cost,
  less the one it replaces, would pass `loadLimit` (0.80, ASSUMED: at a 74% mean the board had 1 to 2 blocks over per 5 s). The
  stages accepted in the last 2 s count until the smoothed load shows them. The P4 sets both (`stageLoad` in `main.cpp`: the
  stage cost table, rounded up); the desktop and the plugin leave the guard off. Not guarded: a preset whose stages do not fit
  (selected as saved), a model or cab change (`SetModel`, `SetCabinet`).
- Not built: a flanger, a rotary speaker, an expression pedal, other circuit simulations than the Fuzz Maker, the Treble Booster, the Centaur, the Screamer, the Super Drive, the Big Fuzz, the Round Fuzz, the Remy Drive, the Metal 2 and the Morning Drive.

## Editing and saving presets

- The effects of the guitar chain are described once in `libs/guitar/effect_table.hpp` (id, name, switch, parameters with min/max/step);
 `DeviceState::effects`, the effect commands and the Effects screen are driven by it. New effect types (each with its own
 parameters) are added to the table, not to the command enum (see Effect stages).
- Commands: `SetEffectEnabled`, `SetEffectParam`, `SetEffectType` (applied to the running chain by `NodeController`), `SavePreset` (overwrite) and `ClonePreset`
 (new preset, empty name = next numbered name). `DeviceState::presetModified` marks unsaved edits; selecting a preset again reverts, a mode
 change drops them, a room change keeps them.
- Files: `config/authoring.hpp` serializes a preset, adds it to `config.json` and writes through `IFileSource::write` (temp file + rename on
 `DirectoryFileSource`). The preset file is written before `config.json`, so an interrupted save leaves a file that the next load finds in the
 presets folder (see below).
 A read-only source (the emulator mount) refuses saves; `DeviceState::presetsWritable` tells the UI.
- The Effects screen is the chain in two lines of coloured blocks (colour = category; Noise, Amp, Cab, EQ, Input and Output are fixed blocks;
  "+" is an empty place): before the amp (input, gate, stages) and the amp and after (amp, cab, EQ, stages, output). A block opens
  `Screen::EffectPage` (switch, parameters with More settings, the model or IR file, Change type and Remove for stages); "+" opens
  `Screen::EffectPicker` (category, then model; the new stage's page opens). A long touch on a stage shows the move bar (◂ ▸ Done) under the
  chain; no drag and drop (small touch screen). Tests: `block_<row>`, `page_*`, `picker_*`, `move_*`.
- The Effects tab shows only when the device reports effects; the clone name dialog uses `lv_keyboard` (ASCII, 64 characters). Tests drive the
 keyboard through `UiView::keyboardKeyBounds`.

## Control protocol (steps 1 to 4 built)

- One control model for every way of driving a node: the touch screen, footswitches, the desktop app driving a pedal, a web page,
  a MIDI bridge or an MCP adapter on a computer. It lives in a portable library (`libs/control`, above `NodeController`, which
  stays the only place commands are executed). Local clients (the pedal's own screen and controls) call it directly, without
  encoding; remote clients speak JSON-RPC 2.0 to it. MIDI stays out of scope on the device: a MIDI bridge is a client on a
  computer. Not in this protocol: the audio between nodes (AoO), the local-network room announces (binary UDP) and large files
  (models, impulse responses, firmware: their own chunked transfer, which this protocol only starts and follows).
- Transport (v1): TCP port 9001 (AoO keeps 9000), one JSON object per line (UTF-8, at most 64 KiB; a longer line closes the
  connection), at most 4 connections. The same messages later over a WebSocket (web page) or the USB serial link.
- Session: `hello` {`protocol`: 1, `client`} answers {`protocol`, `device`, `firmware`, `password`: whether one is needed}.
  Open by default: without a password any client on the local network controls the node, and the server then accepts only
  private, link-local and loopback source addresses (a node exposed to the Internet by mistake is not open to it). An optional
  password, `control.password` in the package's config.json (kept on the device's card, never in a preset): the client sends
  `auth` {`password`} first, and until then nothing but `hello` and `auth` is answered; with a password any source address is
  accepted. Passwords are compared in constant time; 5 wrong ones close the connection and refuse that address for 10 s.
  Plain text: no encryption (not needed on the local network).
- Stable identifiers, translated to the node's indices at the boundary: presets, rooms and tracks by id; streams by their
  number; effects by `trim`, `gate`, `amp`, `cab`, `eq`, `output` for the fixed stages and `pre.N` / `post.N` (1-based place in
  its zone) for the free ones; a parameter by `<effect>.<key>` (`amp.gain`, `pre.1.tempo`, `gate.threshold`). Stage parameters
  and amp knobs already have their key (the preset file's); the fixed stages get keys in the effect table (`trim.level`,
  `gate.reduction`, `gate.hard_gate`, `gate.threshold`, `gate.release`, `gate.mains`, `eq.low`, `eq.mid`, `eq.high`, `output.level`). A free stage's place moves when stages are
  moved: a client that must not follow moves (a MIDI mapping) also accepts `stage:<type>` (the first stage of that type).
- Methods (v1), one per existing command, plus reading: `describe` (modes, limits, effect types and every parameter with its key,
  name, unit, min, max, step, labels, default and description; the amp's knobs have no default, theirs come from the model file), `state.get` (the device state with the identifiers above, and its revision),
  `subscribe` {`topics`: `state`, `health`, `tuner`, `player`}, `mode.set`, `preset.select`, `room.select`, `volume.set`,
  `mute.set`, `gain.set`, `stream.set`, `effect.enable`, `param.set`, `effect.set_type`, `effect.move`, `preset.save`,
  `preset.clone`, `preset.import` {`preset`: a preset file's object}, `model.set`, `cabinet.set`, `library.rescan`, `track.play`, `track.stop`, `track.seek`, `track.loop` {`loop`}, `record.start`, `record.stop`, `track.rename` {`id`,
  `name`}, `track.delete` {`id`}, `tuner.set`, `room.create` {`name`?}, `room.join` {`code`},
  `room.rename` {`id`, `name`}, `room.forget` {`id`}, `room.leave`, `player.set_name` {`name`}, `screen.turn` {`turned`}
  (`unsupported` on a node without a screen of its own). The state carries `player_name`, `rooms_editable`,
  `screen_turnable`, `screen_turned`, each room's `code` and `local_name`, and each stream's `present`. A
  result is `ok` or `clamped`; errors use the JSON-RPC codes for malformed requests and, for the command statuses,
  `invalid_argument`, `unknown_stream`, `unsupported`, `failed`, `overloaded` (a stage the processing budget has no room for),
  plus `unauthorized` and `unknown_id`.
- Notifications to subscribers: `state` (the whole state on a change, at most 10 per second, coalesced, with its revision: a
  client that sees a gap calls `state.get`), `health` (once a second), `tuner` (while it listens, up to 25 per second),
  `player` (while a track plays or a recording runs, 10 per second; with `loop` and a `recorder` object). The library lists go out only when they change.
- Continuous controls (a knob, a MIDI controller): `param.set` values for one parameter are coalesced on the device (the last
  one wins at each pass of the control thread), so a fast stream of values cannot queue up behind a preset load; the audio
  side already smooths every change.
- Threads: the server runs on the control core of the P4 (the network thread of the desktop node), never on the audio thread;
  a command waits like a touch on the screen (a preset or mode switch prepares first).
- Versions: `protocol` is an integer; additions keep it, a breaking change raises it, and `hello` tells both sides' numbers.
- Built (step 1): `libs/control` (`control::Api` with one method per command taking the identifiers above, `describe`,
  `findEffect` / `findParam` / `effectAddress` / `findPreset` / `findRoom` / `findTrack`, `NodeTarget` over a node's host and
  controller); every `EffectParamState` carries its `key` (the fixed stages got theirs in the effect table). An unknown
  identifier is refused before the node sees anything (`Error::UnknownId`); the node's statuses pass through. Leaving a room
  is not a command of the node yet, so `selectRoom` needs a room id. `test_control` drives a real controller on the standard
  package (describe, keys on every parameter, a stage added at `pre.1`, found as `stage:pitch_sequencer`, its tempo set,
  moved and removed, unknown identifiers).
- Built (step 2): `control::Session` (`session.hpp`), the JSON-RPC side without a transport: a server hands it the lines
  of one connection (`LineReader` splits them, 64 KiB at most) and writes back what it returns; `poll` gives the due
  notifications. `isLocalAddress` and `AuthGuard` (per address, at most 64 tracked) carry the access rules above. Errors:
  -32700 / -32600 / -32601 / -32602, then 1000 `unknown_id`, 1001 `invalid_argument`, 1002 `unknown_stream`, 1003
  `unsupported`, 1004 `failed`, 1005 `overloaded`, 1010 `unauthorized`, the name in `error.data.name`. A request without an id is run and not
  answered. Coalescing: the `param.set` of one parameter among the lines of one read run once, the last value (the others
  answer `merged`). The `state` notification leaves out the tuner and the player (their own topics) and adds `library` only
  when the lists changed; a revision that changed only the tuner or the player sends nothing there. Effects in the state
  carry their `address`. `test_control_session`: lines, addresses, password and lock-out, malformed requests, every method
  with every parameter type (answered, never thrown; a request whose `method` was a number used to throw), JSON nested
  30,000 deep, coalescing, notification rate.
- Built (step 3): `control/codec.hpp` holds the JSON forms both ways: the encoders the session uses, and for a client
  `decodeState` (applies whichever parts a message holds), `decodeDescription`, `effectTypes` (a client lists them only
  while the state has effects, as a node does), `encodeCommand` (a UI command by row and index becomes a request by
  identifier; an index that names nothing is not sent) and `decodeStatus`; decoders never throw. `config.json` takes
  `"control": {"port", "password"}` (port 0 = no server). `platforms/desktop` (`jamzero::desktop_control`):
  `ControlServer` (one thread, `poll` every 20 ms, 4 clients, a fifth or a refused address is closed at once, a client
  more than 4 MiB behind or past its 64 KiB line is dropped, a closing one gets 2 s to flush) and `RemoteBackend`, a
  `ui::IUiBackend` over TCP: handshake (hello, auth, describe, state.get, subscribe), state from the notifications, a
  command waits for its answer (15 s), sliders (param, volume, gain, stream gain) are shown at once and everything else
  reads the state again; a lost node is retried every second, the last state stays, commands fail meanwhile. `jamzero`
  starts the server on the node (`--control-port`, else the package's port; a failure leaves the node playing) and
  `jamzero --remote host[:port] [--password p]` is the window alone driving that node. `test_remote_control` (loopback):
  the remote state equals the node's field by field, commands both ways, password, client and line limits, the node
  going away and coming back. Checked by hand: a headless `jamzero` queried from a Python client, and the remote window
  on it.
- Built (step 4): the server is `control/tcp_server.hpp` (`network/sockets.hpp`: POSIX, Winsock or lwIP; the desktop and the P4 build the same
  file). The P4 (`esp_control.cpp`, live mode only) serves the protocol on the console UART, i.e. the board's USB cable
  (a WCH CH343 bridge on UART0; the console runs at 921600 baud from `sdkconfig.defaults`, the ROM's own lines stay at
  115200), as a local client, with its log lines in between (a client keeps the lines starting with `{` and shows the
  rest); and on TCP once Ethernet is up (`control.port`). Both on core 0, priority 4, 16 KB stacks. `jamzero --remote
  /dev/cu.usbmodem...` drives a board on its cable and prints its log (`node| ...`). Opening the port without touching
  DTR/RTS does not reset the board (pyserial's dtr/rts settings did). The port is opened exclusively (`TIOCEXCL`):
  macOS lets several programs open it, and two readers (a second window, a monitor, a flash) stole each other's bytes, so
  the board's replies went missing ("no answer from the node") while its log lines still showed. A flash that fails half
  way leaves the board in download mode: silent and deaf until the next flash. Commands run on the control task (see P4
  threads). Live mode starts the audio before the network, which comes up in a task of its own (`net-up`, core 0, priority 3).
  The serial thread writes each JSON line in one `uart_write_bytes` call (the driver holds the UART for the whole line), so a
  log line of another task cannot cut a long reply. Not measured: TCP on the board, the cost of a notification burst on the
  audio.
- Plan: (1) `libs/control` (model, identifiers, describe) with host tests: done; (2) the JSON-RPC encoding and dispatch,
  with malformed, oversized, unauthorized and unknown-method tests: done; (3) a remote `ui::IUiBackend` for the desktop app, tested against a
  simulated node over a loopback socket: done; (4) the server in the P4 firmware: done (serial and TCP). Later, on the same protocol: the web page, the MIDI
  bridge, the pedal's LVGL screen as a local client, discovery (the room announce carrying the control port;
  v1 takes an address).

## MCP server (the app)

- An AI assistant on the same computer lists the effects and builds presets. The app (`jamzero`, with `--remote` too: the assistant then drives
  that pedal) serves it as soon as it is open, without a command or a setting: `http://127.0.0.1:9002/mcp`, shown in Settings and at startup
  (`--mcp-port`, 0 = none). Not in the plugin, nor on the pedal itself. A port already taken (a second JamZero) leaves the app running without it.
- `platforms/desktop` (`jamzero::desktop_control`, `mcp.hpp`): `McpService` (the protocol and the tools over `control::Api`, no socket),
  `McpServer` (HTTP, one thread, one request per connection, 16 clients, 16 KB of headers, 1 MiB of body, 10 s), `BackendTarget` (a
  `control::Target` over a UI backend). No new dependency.
- Protocol: Streamable HTTP, one JSON answer per POST, no stream (GET answers 405), no session. Revision 2026-07-28 (each request carries its
  version, `server/discover`, headers checked against the body) and 2025-03-26 to 2025-11-25 (`initialize`) on the same address.
- Access: loopback only, and a `Host` or an `Origin` that is not this computer is refused (a web page could otherwise reach it). With
  `control.password` in the package, or `--password` with `--remote`, a client sends it as `Authorization: Bearer`; 5 wrong ones lock it for 10 s.
- Tools (14): `get_state`, `list_effects` and `describe_effect` (the texts of `effect_notes.cpp`), `list_presets`, `list_library`, `select_preset`
  (refused over unsaved changes unless `discard_changes`), `add_effect`, `remove_effect`, `move_effect`, `set_effect_enabled`, `set_params` (every
  parameter is checked before one is set), `set_amp_model`, `set_cabinet`, `save_preset_as`. None overwrites a preset or deletes a file, and there
  is none for the rooms, the player or the master volume. A failure is a sentence the assistant can act on.
- `test_mcp`: both generations, malformed requests, origins, password, every tool with arguments of every type, HTTP cut in pieces. Checked by hand:
  a headless `jamzero` with the official TypeScript client. Not checked: Windows, a real assistant, the remote window on a pedal.
- Claude Code: `claude mcp add --transport http jamzero http://127.0.0.1:9002/mcp`, once.

## Library and preset folders

- `sequences/` (`.seq`) is not listed: a preset names its file.
- The package folders `models/` (`.nam`, `.json`), `impulses/` (`.wav`) and `presets/` (`.json`) are listed with their subfolders (up to 4 levels,
  `config/library.hpp`, `IFileSource::listFolders`; hidden files are left out). `LoadedPackage::models` / `cabinets` and `DeviceState::models` /
  `cabinets` hold them (at most `limits.maxLibraryFiles` = 256 each); `DeviceState::modelPath` / `cabinetPath` are the files of the edited preset.
- Presets: the ones `config.json` lists come first (validated with a dry run at load, as before), then `presets/**.json` it does not list
  (`PresetRef::discovered`, `folder`). Found presets are only parsed at load: a broken model shows when the preset is chosen (`SelectPreset` fails,
  the sound stays). A found file that does not parse is skipped with a warning; one whose id is taken
  gets a number after it (`x-2`). `maxPresets` is 128.
- Commands: `SetModel(path)` and `SetCabinet(path)` put a library file (or none: empty path) in the edited preset (prepared on the control thread,
  installed like a preset; the amp knobs take the new model's values; a broken file is `Failed` and nothing changes); `RescanLibrary` lists the
  folders again (new files appear, found presets whose file is gone leave the list, except the active one). `NodeController::working_` is the edited
  document (model, cabinet, knob count); the other edits live in the effect rows. Overwrite and Clone save the chosen files; Clone writes into the
  folder of the preset it was made from.
- UI: the Presets screen shows one folder (Back, subfolders with their preset count, presets with their number in the whole list) and opens where
  the active preset is. The Amp and Cabinet cards of the Effects screen show their file and a Change button that opens `Screen::Library` (no tab:
  Back, subfolders, None at the root, files; choosing one applies it and returns to Effects). On a computer (`canOpenFolders`) both screens, and the Player, send
  `RescanLibrary` when they open and every 2 s while shown; never on the pedal, where reading the card's folders held the screen for
  0.7 s each time, nor from a remote window. `IUiBackend::canOpenFolders` / `openFolder` (desktop node and ui-sim: `desktop::openInFileBrowser`, Finder / Explorer /
  xdg-open, no shell) show the "Open folder" button (on the Player too): drop files into the folder and they appear. The device has no such button.
- Package paths accept ASCII letters, digits, space and `._-/()[]+,'&#!~@=` (model file names); nothing beyond ASCII yet.
- Limits: a found preset's model and IR are not checked before it is chosen, and it is not counted in the memory estimate of the package; files
  are not watched (a computer's screens poll); dropping files into the folders of the card while the P4 runs is not a use case (no screen button there).

- Factory files (`IFileSource::factory`): what comes with JamZero is always there. The pedal has the amps and the presets of `packages/pedal` in its
  flash; the app and the plugin have its 31 amps only, compiled in (`desktop::factoryPackage`, beside the user's own package: not with `--package`
  nor `JAMZERO_PLUGIN_PACKAGE`), listed with the user's models. `OverlayFileSource` reads them before the user's files and refuses to write, rename
  or remove them, and the lists keep them however many files the user has. On the pedal an edited factory preset (`PresetInfo::factory`) is saved as a
  copy (Overwrite is greyed, `SavePreset` answers `Unsupported`), and a card file that hid one (saved by a version before this) becomes
  "<name> (mine)" beside it at start (`keepEditedFactoryPresets`; not tried on a real card).
- Default amps of the pedal (`packages/pedal`): 31 presets on FIR amp profiles: Fan (Super Clean, Crunch, Drive), Mars (M45 Clean,
  Crunch, Treble, Blues Crunch, Drive, 59 Crunch, Drive, 800 Crunch, Lead), Voice (30 Crunch, Drive, 15 Clean, Crunch, Drive, 64 Edge), Deez (D3 Drive, D4 Lead), Amp (V4 Crunch, Fuzz, Bass Clean, Drive), Supo (Supro),
  Oran (120 Crunch, 100 Lead), Misa (Dual Drive, Lead), Wyatt (100 Clean, Crunch). Amps only: no artist or song presets. Input trim -17 dB (-4 to -14 on the last 14), output
  gains set so that a recorded guitar comes out at the same level (Super Clean 3 dB lower, at the 12 dB limit; Wyatt 100 Clean too, its picks would clip). The first 17 profiles are converted from Kemper
  rigs made by others (toomi for most), the last 14 (800, 15, 64 Edge, Bass, Oran, Misa, Wyatt: amp, cab and microphone together) trained on what NAM captures
  made by others give: not covered by the MIT license of the code.

## Build and test

Short commands (`Makefile`; `make` lists them): `make mac`, `make run`, `make install` and `make test` for the computer (the `host` preset);
`make setup` (ESP-IDF 6.1, once), `make flash`, `make esp32` (build only) and `make log` for the board, through `tools/esp32.sh`, which
loads ESP-IDF itself and finds the board's port (`PORT=` when there are several). The pedal's firmware is `sdkconfig.defaults` +
`sdkconfig.pedal` (live audio) in `platforms/esp32p4/build-pedal`; a plain `idf.py build` is the benchmark for the emulator. Its
generated sdkconfig is named after a checksum of its sources, so a changed default is never missed; change settings there, not
in menuconfig. `PACKAGE=` is the package baked into the flash (default: `packages/pedal`, below; a plain `idf.py build` bakes `p4bench`); `local.mk` (git-ignored) keeps personal values.
Flashing leaves the saved settings (`nvs`) alone. Below is what these commands call.

Every native build lives under `build/<preset>` (git-ignored), configured by `CMakePresets.json`; the presets are `host` (Release), `asan` (Debug at `-O1`, sanitizers in our code and AoO, warnings as errors; its tests run 3 at a time, 600 s each at most)
and `release` (universal macOS binaries, no tests):

```sh
cmake --preset host && cmake --build --preset host && ctest --preset host
```

Sanitizers (run over new tests before committing): `cmake --preset asan && cmake --build --preset asan && ctest --preset asan`.

Scenario simulator: `build/host/apps/node_sim/jamzero-sim <scenario.json>` (examples in `tests/scenarios/`).

UI simulator, run from the repository root:

```sh
build/host/apps/ui_sim/ui-sim                      # 640x480 window, touch = mouse, S saves a screenshot
build/host/apps/ui_sim/ui-sim --tap nav_presets --tap preset_row_1 --screenshot out.png   # headless
build/host/apps/ui_sim/ui-sim --size 1200x700       # a computer's window; with --screenshot, --density 2 draws it as on a Retina display
```

`ui-sim` drives a packaged node through the real `NodeController`, so effects, Save and Clone work. It edits a temporary copy of the package
folders (`--edit-in-place` writes the fixtures).

Real audio in `ui-sim` (window mode only, RtAudio duplex device like `jamzero`): `--audio` plays the node on the speakers (input = the scenario capture, or `--input-wav f.wav`),
`--audio-in` also takes a live capture device (device names match by substring); `--audio-list`, `--audio-out-device`, `--audio-in-device`, `--audio-in-channel`, `--audio-buffer`,
`--audio-margin` tune it. The other simulated nodes are silent unless `--audio-peers` (otherwise the bass peer's 110 Hz sine is heard through AoO).
- `sim::LivePump` (`apps/node_sim`) runs one node from the device output callback: it advances the simulation by exactly the blocks the callback
  needs, so the node adds about one block (1.33 ms); `desktop::LiveInput` (device thread -> audio thread ring, silence while priming or starved, oldest
  frames dropped when the device runs ahead) and `desktop::LiveOutput` are window-free and unit-tested. The card player is serviced by its own thread.
- The scheduler and `SimNetwork` are mutex-protected so the UI thread can submit commands while the audio callback runs the simulation.
- One duplex callback pushes the capture and renders the output (`apps/ui_sim/src/sim_audio.cpp`), on the output's clock; RtAudio asks CoreAudio for the
  64-frame buffer itself (an earlier SDL2 audio path left macOS at 512 frames).
- The startup text and the end summary report buffers, callback time, underruns and drops; a `levels:` line every 2 s shows input and output peaks.
  Round-trip numbers there are computed from buffer sizes (ASSUMED); converter and driver latency are not measured. Virtual drivers such as BlackHole
  have unrealistic capture timing and say nothing about hardware.


CI and releases: `.github/workflows/ci.yml` (the host suite on an Intel Mac, GitHub being short of the others: run it on Apple silicon before a release, the asan suite on Linux with clang and libc++, the Windows plugin and its tests, the npm package (`make web`), ESP32-P4 firmware build in `espressif/idf:v6.1`) on every push to
`main` and pull request, unless only documentation changed; `.github/workflows/release.yml` on a `v*` tag that must equal `project(jamzero VERSION ...)`: it runs no test itself but publishes only once the CI passed on the tagged commit (push `main` with the tag, or before), the
`release` preset (universal arm64 + x86_64, macOS 12+, no tests), `tools/package_macos.sh` (app, CLAP, VST3, AU and INSTALL.txt in one zip;
signed and notarized only when the repository secrets exist), the Windows app and plugins in another zip (`tools/package_windows.ps1`, not signed), the Linux app as `JamZero-linux-amd64.deb` and `-arm64.deb`, the pedal's firmware, then a GitHub release and the npm package. The app's icons are `apps/desktop/macos/JamZero.icns` and `apps/desktop/windows/JamZero.ico`: the logo on a red rounded square, its three
bars alone at 16 and 32 pixels. On macOS the standalone is `JamZero.app` (Info.plist
with the microphone text in `apps/desktop/macos/`, audio-input entitlement for the hardened runtime); the plugin's version comes from
`PROJECT_VERSION`. Not verified: a run on GitHub (the repository has no remote yet), signing (no certificate), the Intel slice (built,
not run: no Rosetta on the development Mac).
## Desktop standalone node (macOS first)

- `build/host/apps/desktop/JamZero.app/Contents/MacOS/JamZero --package tests/fixtures/packages/guitarist` (or without `--package`: the user package, see Plugin) runs a real node: RtAudio duplex device (callback = audio thread), a
  `network::UdpSocket` thread with a real monotonic clock, a service thread (player decoder, retired objects) and the LVGL window (or `--headless`).
  Options: `--control-port`, `--mcp-port`, `--remote host[:port]` and `--password` (see Control protocol), `--list-devices`, `--input-device`, `--output-device` (substring), `--input-channel`, `--input-channels`, `--no-input`, `--no-audio`, `--buffer`,
  `--device-rate` (default: the device's own rate), `--margin`, `--port`, `--settings`, `--portrait`, `--light`, `--scale`, `--exit-after-ms`, `--no-update-check`. Settings default to `~/.config/jamzero/<package>.settings`.
- `platforms/desktop`: `DuplexAudio` (RtAudio, vendored in `third_party/rtaudio`; the only class that knows it), `DriftRing`, `DuplexBridge` (device callback of any size -> node blocks, unit-tested),
  `DesktopNode` (threads and wiring), `RateAdapter` (device rate <-> node rate, below), `runWindow` (window loop shared with `ui-sim`). `apps/desktop/desktop_backend` is its `ui::IUiBackend`.
- One device for input and output is one RtAudio stream. Two devices (a Mac's microphone and speakers; always with WASAPI, whose
  inputs and outputs are separate) are two streams on two clocks, the capture at its own rate: `DriftRing` joins them, its reader moving at most
  0.2% faster or slower, so the drift makes no click; it costs 2.4 ms more at 64 frames. RtAudio alone has nothing between two devices.
  A device may work in packets larger than its callbacks (WASAPI's shared mode: 10 ms, which RtAudio cuts into callbacks in a row): the
  ring measures the packets of both sides, silent for the first 0.1 s, and keeps one of each in reserve; a capture that came too late adds
  a callback of margin (at most 20 ms). With the fixed reserve the sound broke up all the time on a Windows computer. The latency printed at startup does not count the packets; `jamzero` prints the packets measured on each side once
  known (`audio packets:`, `DuplexAudio::packets`, `PacketMeter`). RtAudio's WASAPI already asks each endpoint for the smallest period of
  its shared engine (`IAudioClient3`, Windows 10 and later: 128 frames where the driver allows it), else the default 10 ms; a
  driver that refuses (`AUDCLNT_E_ENGINE_PERIODICITY_LOCKED`) fails the open, without a fallback. Not measured on a Windows computer.
  The ring's margin (48 frames) and time constants are ASSUMED. `jamzero` prints the gaps (capture too late) at the end.
- RtAudio replaced miniaudio: half the round trip on a Mac with one device (`doc/MEASUREMENTS.md`, Audio library), and it can do ASIO.
  It opens WASAPI in shared mode only (miniaudio also had the exclusive one, never used here). Never pass `RTAUDIO_MINIMIZE_LATENCY` (it takes the
  driver's smallest buffer, 15 frames on a Mac). On Linux it needs the ALSA headers at build time; without them there is no audio device.
  Its repository's ASIO files are Steinberg's: not vendored until their license is checked.
- Tests: `test_duplex_bridge`, `test_drift_ring`, `test_desktop_node` (two nodes over loopback UDP with a fake device thread; guitar -> bass audio, 0 starved frames).
- Audio devices: Settings has an "Audio devices" button (`IUiBackend::canSelectAudioDevices`, only `DesktopBackend` with a device) that opens
  `Screen::Audio` (no tab): Output and Input lists (System default, each device; No input), the input channel (- / +) of a multichannel input.
  A choice applies at once through `desktop::AudioSession::select` (old device stopped and closed, new one opened at its own rate, rings reset;
  a device that cannot be opened brings the previous one back) and is saved to `~/.config/jamzero/audio-devices.settings` (`--audio-settings`);
  the next launch opens it, the device options of the command line win over it, and a saved device that is gone falls back to the system defaults.
  Devices are listed when the screen opens (reopen it after plugging a card in). Checked on a MacBook: speakers -> BlackHole -> speakers and a
  missing device, 0 frames starved. Not wired in `ui-sim` (its `--audio-*` options stay).
- Windows (the plugin builds and its 16 tests pass in the CI job `windows`, Visual Studio 2026; never opened in a DAW): the `windows` preset
  builds the plugin (VST3, CLAP) and the tests that matter there with clang-cl, the static runtime and Ninja, from a Visual Studio
  command prompt: `cmake --preset windows && cmake --build --preset windows && ctest --preset windows`. Visual Studio's own clang-cl
  (`VC\Tools\Llvm\x64\bin`) must come first in PATH: its standard library refuses an older LLVM. The job keeps the plugins as an artifact.
  - Sockets go through `network/sockets.hpp` (`SocketHandle`, `pollSockets`, errors, options): POSIX, lwIP or Winsock. Include
    `jamzero/windows_api.hpp`, never `windows.h`: its macros rename our types (`DeviceCapabilities`).
  - The network thread is woken by `desktop::WakeSignal`: a pipe, or on Windows a loopback UDP socket connected to itself (WSAPoll takes
    sockets only). The thread asks for a 1 ms system timer while it runs.
  - Without zlib (Windows, unless CMake finds it) there are no PNG screenshots. Serial ports (`--remote` on a board's cable) are not built there.
  - `JamZero.exe`: a windowed program (its messages go to the console it was started from, a failure to start shows a box). Settings in
    `%APPDATA%\JamZero`. CI starts it, without and with its window, on a machine that has no sound card: the window opens all the
    same. Never tried with a real audio device, nor by hand.
  - Not done: an installer, code signing, ASIO (WASAPI's latency is unknown), a user folder whose name the system code page cannot
    write, a real DAW session.
- Linux (the app only, no plugin): the `linux` preset, then `cpack` in `build/linux`, writes `JamZero-linux-<arch>.deb` (`cmake/LinuxPackage.cmake`:
  `/usr/bin/jamzero`, menu entry, icon). Built on Debian 12 (the CI job `linux`, which installs and starts it), it installs on Ubuntu 22.04 and 24.04,
  Debian 12 and 13 (tried in containers, arm64: window, clicks, an ALSA stream into a virtual PulseAudio device). Sound goes through ALSA, so through the
  desktop's sound server. Window: X11 (XWayland on Wayland); Pugl has no timer there without the XSync extension, so `runWindow` makes the frames itself.
  GCC's library includes less than Clang's: a header names `<cstddef>` when it uses `size_t`.
  - Not done: the plugin, the update check (no HTTPS client there), a real sound card or guitar, a real desktop session, an apt repository.
- The latency printed at startup is computed from buffer sizes (ASSUMED).
- Sample rate: the node always runs at the package rate (48 kHz: the rate the models, IRs and measurements use). The device opens at its own rate
  and `RateAdapter` converts both directions with `dsp::RateConverter` (exact rational polyphase, Kaiser-windowed sinc, float, linear phase; any pair of
  8-384 kHz rates whose reduced ratio has at most 1024 phases), about 0.5 ms per direction. The adapter adds a 4-frame FIFO
  (rounding of the two converters); `jamzero` prints the computed round trip.
  `ui-sim --audio` still opens the device at 48 kHz: on a Mac this changes the rate of the device itself.

## Plugin (CLAP, VST3, AU)

- `platforms/plugin`: one CLAP (`src/plugin.cpp`, static library `jamzero::plugin_impl`), wrapped by clap-wrapper (`make_clapfirst_plugins`) into
  `build/host/plugins/JamZero.clap`, `.vst3` and (macOS) `.component` (AUv2, type `aufx`, manufacturer `JmZr`, subtype `JzGt`). Built by
  `cmake --build --preset host --target jamzero_plugin_all`; `-DJAMZERO_PLUGIN_INSTALL=ON` copies them to the user's plugin folders after each
  build. `JAMZERO_BUILD_PLUGIN` (default ON on macOS and Windows); the asan preset builds the implementation and its test, not the bundles.
- Each instance is a `DesktopNode` with `network = false` (no socket, no network thread: no room in the plugin yet), `fixedLatency` (the bridge
  always holds block - 1 frames) and `forceGuitarMode`. The host's rate goes through the same `RateAdapter` as the standalone; the latency reported
  to the host is the bridge plus the converters (measured within 1 frame at 44.1, 48 and 96 kHz with any buffer size; 63 frames at 48 kHz). The
  chain's own latency (FIR amp: 3 samples) is not reported. A host rate the converter does not take passes the sound through.
- Audio: one stereo input (the guitar is the mean of its two channels) and one stereo output; 32-bit float only; no parameters for the host to
  automate yet. State: JSON with the active preset id, the volume and input gain, and the unsaved edits as a preset document
  (`NodeController::editedPreset` / `restoreEditedPreset`).
- Package: `~/Library/Application Support/JamZero` (Windows: `%APPDATA%\JamZero`, Linux: `~/.local/share/jamzero`), created on first use with one plain preset (`desktop::ensureUserPackage`) and the factory amps, or
  the folder in `JAMZERO_PLUGIN_PACKAGE`. `jamzero` without `--package` uses the same folder, so a preset saved in one is found by the other.
  The plugin does not write the standalone's settings file. Not ~/Documents: macOS (TCC) denies it to `AUHostingService`, the sandboxed process
  GarageBand and Logic load Audio Units in, which then had no package and no editor (seen in the system log as a `System Policy ... deny
  file-read-data` on config.json). Plugin errors go to the system log (`log show --predicate 'subsystem == "org.jamzero.jamzero"'`).
- Editor: the LVGL UI in a Pugl child view (`desktop::EmbeddedView`, OpenGL; Cocoa on macOS, Win32 on Windows), 640 x 480 logical, resizable
  with the panel's aspect ratio (the panel is drawn at 640 x 480 and scaled). Several `UiView`s now share LVGL (one display and pointer each,
  `UiConfig::realTimeClock` for the editors; the LVGL pool is 4 MiB when the plugin is built). Pugl's Objective-C classes carry a JamZero prefix.
- Tests: `test_plugin` drives the CLAP in-process (latency at three rates and odd buffer sizes, state round trip, several instances and editors,
  unsupported rate). Checked on macOS: `auval -v aufx JzGt JmZr` succeeds; Steinberg's VST3 validator (built from the SDK's hosting examples)
  passes 47/47; the editor shows and resizes inside a throw-away Cocoa CLAP host. Not checked: clap-validator, a real DAW session, Windows (see
  Desktop standalone node), code signing and notarization.

## Web (WebAssembly and the TypeScript package)

- Goal: try the pedal, its presets and effects in a web page, and download a preset, from a site or an app that imports the
  npm package `@jamzero/engine` (`platforms/web/package`). Not a fourth product of its own; no room (below).
- `platforms/web` (Emscripten only, preset `wasm`, run through `emcmake`): two standalone modules, no Emscripten JavaScript,
  the package instantiates them with 8 WASI imports (`src/wasi.ts`), so one file loads in a page, a worker, an AudioWorklet and
  Node.js. `jamzero.wasm` (1.5 MB): the node (`WebNode`: `NodeHost`, `NodeController`, `control::Session` over a
  `MemoryFileSource` package; `rooms` off, a transport that drops everything). `jamzero-ui.wasm` (2.5 MB): the same plus the
  pedal's screens (`libs/ui`). C interface `jz_*` (`src/web_node.cpp`, `src/web_ui.cpp`); the TypeScript speaks the control
  protocol's JSON-RPC to it, so commands, statuses and the state are the pedal's. Native WebAssembly exceptions
  (`-fwasm-exceptions`), SIMD (`-msimd128`), no threads: AoO's `-pthread` is filtered out in `cmake/ThirdParty.cmake` (a
  shared-memory module would need a cross-origin isolated page).
- One thread: the AudioWorklet (`src/worklet.ts`, bundled alone into `dist/jamzero-worklet.js`) runs the audio per render
  quantum (128 frames: two blocks), the service every 2 quanta and the notifications every 4, and the page's commands between
  quanta. A command that loads a model runs on the audio thread (a short gap under the node's fade). The AudioContext must
  run at the package's rate (48 kHz: `new AudioContext({ sampleRate: 48000 })`); no rate converter in the page.
- API (`src/index.ts`): `createJamZero(context, { package, ui? })` (an AudioWorkletNode, one input mixed to mono, a stereo
  output, and a `JamZeroClient`), `createOfflineEngine({ wasm, package })` (same thread: renders a recording through the chain
  faster than real time, also in Node.js), the client's methods one per protocol method (`selectPreset`, `setParam("amp.gain",
  7)`, `setEffectType("post.1", "reverb")`, ...), `exportPreset()` (the edited preset, unsaved edits included, in the preset
  file format), `downloadPreset()`, the files of the package in memory (`listFiles`, `readFile`, `addFiles`). Saved presets
  and recordings live in memory: the page keeps them if it wants (IndexedDB). A package is one file for a site: `jamzero-pack
  <folder> <file.jzpk>` ("JZPK", a JSON index and the bytes), read by `fetchPack`.
- Headless, a play button on a page (`src/player.ts`, `PresetPlayer`): `new PresetPlayer({ library: "/jamzero/" })`, then
  `play({ preset, source })` from a click. The preset is a preset file (its object, a path of the library or a URL), the source a
  dry recording (URL, bytes, `AudioBuffer`), a live `MediaStream` or an `AudioNode`. `pause`, `resume`, `stop`, `volume`, `position`,
  `duration`, `on("change")`, `dispose`; `jamzero.client` edits what plays. No `config.json` and no package: nothing is
  downloaded before the first play, then only the files the preset names, once each, from the library folder. A new `play` replaces
  the one before, even while it loads. After a stop what rings fades out (time constant 0.7 s, ASSUMED: the Fuzz Maker can whistle for good without a guitar), and the player's own AudioContext sleeps 6 s later. The
  `sequence` of a preset is left out: its song is not played, the sequencers run their own pattern.
  - `load(preset)` prepares without playing, `openScreen({ canvas })` shows the pedal's screens on what is loaded, edits included (they can come
    and go while it plays; `start: "effects"` opens them on the chain; `responsive: true` lays them out for the canvas
    as the desktop window does, in the display's own pixels, with the wheel), and `play({ source })` without a preset plays it as it was tuned there.
  - A live guitar: `openGuitar({ id })` (`src/input.ts`: the browser's voice processing off), `guitarInputs()`, `play({ source: stream, channel })`
    (one input of the interface; the mean of the first two otherwise), `inputGainDb`, `inputPeak`, `outputLatency` (what the browser says of
    the way out; the way in is not known). Tested with a fake interface only.
  - Below it: `client.loadPreset(preset, files)` (`jz_load_preset`, `NodeController::openPreset`) adds a preset file to the package's list,
    or replaces the one with its id, and chooses it: a revert brings it back. It rejects with the node's reason and the sound stays.
    `createJamZero` and `createOfflineEngine` without a `package` start on an empty one (`emptyPackage`).
  - A site built with Vite or Nuxt: `new URL("./jamzero.wasm", import.meta.url)` stays a whole literal in the sources (bundlers look for
    it); the development server needs `optimizeDeps: { exclude: ["@jamzero/engine"] }` (checked in Nuxt 4, development and production).
- The pedal's screens (`ui: { canvas }`): `jamzero-ui.wasm` on the page's thread draws them (LVGL, 640 x 480) into the canvas,
  pointer events as touches. The screens need each command's status at once, which the AudioWorklet cannot give: the page
  runs a replica of the node (same package, no audio) that executes every command first (the screen's and the client's), then
  the same request goes to the node that plays, by identifier (`control::encodeCommand`). The replica is the controller of
  record; the tuner, the player, the recorder and the health come from the playing node (`jz_ui_feed`). A command the playing
  node refuses after the replica took it is logged (they no longer agree). Memory: the package and its models twice.
- No rooms in a browser (decided 2026-12-15): a page has no UDP, no broadcast and no hole punching; reaching the pedals would
  need the audio through a server (a WebTransport to UDP gateway in jamzero-relay) or WebRTC on the P4. AoO is still linked
  (`AudioNode` is built around `AooSession`) but never started; taking it out needs the network part of `AudioNode` split off.
- Tests: `npm test` in the package (Node.js: the 31 default presets sound, an edit and its export, a clone read back, a
  refusal); `npm run test:browser -- <pack> <page> <browser> [flags]` (`test/browser/run.mjs` serves the package and collects
  what the page posts): `player.html` (the headless player on the files of `packages/pedal`: two clicks in a row, pause, end, live source, missing file), `smoke.html` (sound out, a preset, a stage, the export) and `screen.html?taps=x,y;...` (screenshots of
  the screens; taps choose a preset and move the amp's gain, and the playing node is asked what it plays). Checked in headless
  Chrome 159 and Firefox 159 on macOS. Not checked: Safari, a phone, a real browser's audio latency, a long session.
- `make web` (Emscripten: `brew install emscripten`; Node.js 20 or newer) builds both modules and the package and runs the
  Node tests; `make web-demo` serves `platforms/web/package/demo` (the screens, the audio input or a looped DI file, Download
  preset) on http://localhost:8080/demo/ with `PACKAGE` (default `packages/pedal`). The amp profiles of `packages/pedal` are not
  under the MIT license (see Default amps): the npm package carries no package; publishing one on a site is the owner's call.
- Publishing: on npm since 0.4.1. Its version is JamZero's, checked by the build: raise both together. The release workflow
  publishes it after the GitHub release, without a token (npm trusts `release.yml` of this repository, OIDC: renaming the file
  breaks it; not run yet, 0.4.1 was published by hand). The CI builds and tests it (`web`). The archive holds `dist/`, `bin/`, the MIT license and the notices of the libraries
  in the binary (`THIRD_PARTY_NOTICES.txt`, from `cmake/Notices.cmake`): 1.6 MB; a page downloads 0.6 MB of wasm once compressed.
- Cost (`doc/MEASUREMENTS.md`, Web): 1.25% of a core for a FIR amp preset in WebAssembly, measured in Node.js on Apple silicon.

## UI

- Data flow: device snapshot -> `UiPresenter` -> `ViewModel` -> LVGL view; touch -> intent -> `UiPresenter` -> `ControlCommand` -> `IUiBackend`.
  The UI never calls the audio, model or AoO code, and never runs in the audio path.
- Add behavior in the presenter (unit-testable, `tests/unit/test_ui_presenter.cpp`); the LVGL view only draws the view model.
- LVGL callbacks only queue intents; the presenter is called after LVGL returns, so widgets can be rebuilt safely.
- Screenshot tests compare against `tests/fixtures/ui/*.png`. After an intended visual change, regenerate with
  `JAMZERO_UPDATE_GOLDEN=1 build/host/tests/integration/test_ui_screens` and look at the images before committing them.
- The default display is the 480x640 DSI panel in landscape (640x480); portrait is `UiConfig` width/height swapped.
- Every length and font of the screens is in units of the panel: `px(n)` and `font(n)` in `ui_view.cpp` multiply them by
  `UiConfig::density` (1 on the pedal, the display's scale factor in a computer's window). Never write a bare length in a widget.
  At density 1 the fonts are the bitmap ones; at any other LVGL's Tiny TTF draws the same letters and icons from their outlines
  (`third_party/fonts`, subsets compiled in by `libs/ui/CMakeLists.txt`; `JAMZERO_SCALABLE_FONTS`, never on the P4).
- The computer's window (`WindowOptions::responsive`: `jamzero`, `jamzero --remote`, `ui-sim --size WxH`; 1200 x 700 points at first)
  lays the screens out for its size (`UiView::resize`: new widgets, what they show lives in the presenter) instead of enlarging a
  picture of the panel. Under 640 x 480 points everything shrinks. The plugin's editor still enlarges the panel.
  - From 900 units of width the tabs stand in a rail on the left; the screens without a wide layout are centred, 820 units at most.
  - With enough height too (520 with the chain on one line, from 1194 units of width; 630 on two) the Effects screen keeps the chain above
    the page of the open block, its type picker or the library (`UiPresenter::setSideBySide`: a page is always open, the amp's at first;
    the same screens and intents as on the pedal, only placed differently). Their lists have two columns. A short chain has wider blocks.
  - There the lists scroll (`UiConfig::scrollLists`: trackpad, wheel through `UiView::scroll`, or a drag) instead of turning pages. Esc does
    nothing (it used to quit) and only `ui-sim` keeps the S key (screenshot).
  - Not done: a wide layout for the other screens, typing on the computer's keyboard, the wheel in the plugin's editor.
- Modes without a guitar chain (Audio, Monitor) swap the Presets tab for Mix (per-stream level and mute; `ViewModel::guitarChain`).
- A node's deadline misses (`AudioNode::deadlineMisses`, the cost distribution) time the processing only, from the end of
  the capture read to the start of the output write: on the board those wait for the I2S DMA, and a read that waited a
  little longer counted as a late block (1 to 2 every 10 s while playing, none in the live log, which already left the
  waits out).
- The home screen's audio indicator shows the late blocks of the last 10 s (`UiPresenter::recentMisses`: samples of the
  node's total every 500 ms), not the total since the node started: the first blocks after a start or a preset change are
  late on the P4 (cold caches) and used to stay on screen for good; those from before the screen opened are not shown.
  The count is sampled every 500 ms, but the health texts (late and dropped blocks, loss, peers) change once per 10 s
  (`UiPresenter::kHealthTickMs`; the data going or coming shows at once): a text changing at every frame made the P4 redraw
  35-45 times a second, which through the shared L2 cache doubled the audio core's costs, and with the Fuzz Maker in
  self-oscillation behind a FIR amp (76% mean) a count changing every 500 ms kept 20-50 late blocks per 5 s alive, every one
  of them while the screen drew.
  Every redraw on the P4 used to make one or two audio blocks late on a heavy preset (a NAM model with a cab IR, 64% mean;
  live log: `late blocks while the screen draws`), so a count on screen keeps itself alive: about 10-25 over per 5 s there,
  none while nothing is drawn; with the model's history in fast memory 0-1, and the count dies out. The UI keeps its work small for that reason: the presenter builds the view model again only
  on a new state snapshot, after an intent or every 500 ms (`UiPresenter::kIdleRebuildMs`; at every frame it cost 4 points
  of the audio core's mean), and the view sets a style only when it changes (`setStyle`: LVGL invalidates an object at
  every set, and a count that changed redrew the tab bar and every list row; `test_ui_screens` checks that only its label is
  drawn again).
  The network indicator counts dropped blocks over the same 10 s window (`UiPresenter::RecentCount`).
- Touch sizes: the panel has 11 pixels per millimetre. The rows of the presets, the library and the effect picker are 62 pixels
  high (`kTallRow`: five presets on a page, four files or effect types); the small controls of a title line keep their size and take
  a touch 10 pixels around them (`kBarReach`; larger ones were tried and looked bad). Those three lists do not scroll: they
  show whole pages (`buildPagedList`: up and down buttons, or a finger that slides 40 pixels), so a page costs one redraw where
  a scroll redraws the list at every frame, too slow on the pedal, above all in a room. A finger may slip 24 pixels before
  a touch becomes a scroll elsewhere (`kScrollLimit`). The sizes and distances are ASSUMED (to be confirmed by use).
- Levels and settings (`Fader` in `ui_view.cpp`: Volume, track level, Mix, every effect and amp setting): a minus and a plus
  button, one step a touch and repeated while held, around a slider that moves by as much as the finger slides sideways, from
  where it was: the knob never jumps to the finger, so a touch on it changes nothing. The first direction of a touch decides (10
  pixels, ASSUMED): one that goes up or down first never changes a setting. A value set this way shows no message (it covered
  the controls), unless it was limited or refused. The seek bar of the player still goes where it is touched.
- The settings of an effect are pages too (rows of 44 pixels, same up and down buttons, or a slide of 40 pixels anywhere on them,
  the minus and plus buttons included); More settings and Add step stay on the page shown.
- A preset is chosen, then applied with the Activate button shown in its own row; the title line warns when unsaved edits
  would be lost; touching the active preset drops the choice.
- No header bar: the screens use the whole height above the tabs; the connection shows on Home (network card) and Rooms, the
  mode in Settings.
- The Rooms screen: Create room and Join with code (a keyboard dialog) and Leave, the active room's code in large type with
  Rename and Forget (device rooms only; while no room is known, a text and Create and Join in the middle of the screen instead), the members heard (present slots, `StreamState::remote`) with a local Mute, then the
  known rooms (a tap joins one; a named room shows its code). A node that cannot make rooms (`DeviceState::roomsEditable`
  false: the plugin, no network) hides the actions. Settings has the player name (a keyboard dialog) and, on a device whose
  screen can be turned (`DeviceState::screenTurnable`: `ControllerSettings::onScreenTurned` set, the P4 in live mode), the
  Screen card (a tap turns it by 180 degrees or back).
- Open source licenses (Settings, About): `Screen::Licenses` lists the third-party software built into this binary with its
  license, a row shows the whole text, a page of 2400 characters at a time (Previous / Next; the panel's fonts are ASCII:
  `licensePages` spells out a few UTF-8 signs and writes '?' for the others). The list is `libs/notices`, generated at
  configure time by `cmake/Notices.cmake` from the license files themselves (a license kept in a source header is cut out
  between two markers): every product (AoO, oscpack, MD5, LVGL with its TLSF allocator and printf, the Montserrat and Font
  Awesome fonts, PFFFT, nlohmann JSON, minimp3, Monocypher, mlkem-native), then the firmware's ESP-IDF, FreeRTOS, lwIP,
  Mbed TLS, its C library (Picolibc or Newlib, from sdkconfig), FatFs and ESP-IDF's TLSF, or a computer's BearSSL,
  RtAudio and Pugl, and the plugin's CLAP, clap-wrapper, VST 3 SDK and Audio Unit SDK. The fonts' license texts are in
  `third_party/notices` (downloaded from their projects; LVGL ships the fonts without them). A dependency added to a
  product needs its line in the manifest. Not listed: the compilers' runtime libraries (libgcc, libstdc++, libc++: runtime
  exceptions, no notice required), the Fuzz Maker (our own project), test-only code (doctest). The macOS zip carries no
  separate notice file: the app shows them.
- The last mode, preset and room, the player name, the device rooms and the way up of the screen are saved through `node::ISettingsStore`
 (`ControllerSettings::store`) and restored on the first import after boot; the desktop platform has `FileSettingsStore`,
 the ESP32-P4 `esp::NvsSettingsStore` (the text form as one string in the `nvs` partition, live mode only, so the benches
 never write it). Live mode now always brings the network up (a room can be made at any time). Checked on two boards: a
 room made on one, joined by code on the other, each lists the other under its player name; a reset keeps the rooms, the
 name and the active room.
- LVGL is vendored in `third_party/lvgl` and configured by `libs/ui/lvgl_conf/lv_conf.h` (on the ESP32-P4 its pool is in PSRAM and Kconfig is bypassed; see Hardware).

ESP32-P4 (needs ESP-IDF 6.1 and `esp-emu`):

```sh
. $IDF_PATH/export.sh
cd platforms/esp32p4 && ./run_emu.sh   # builds, runs in the emulator, prints JAMZERO_P4_RESULT PASS/FAIL
```

- The emulator has no I2S: audio stays synthetic there, the ES8388 is a register-file I2C device (`--i2c-dev 0:0x10`).
- Audio path latency (`probes/loopback_latency`: a cable from the shield's output to its input): one block in, one block out,
  one block per output DMA buffer and about 23 samples of codec filters and analog path. `EspI2sPort` uses 2 DMA buffers
  (`setDmaBuffers`; 3.15 ms in all), with `auto_clear` (a late block plays silence, not the previous block again) and a count
  of those (`I2sStats::txUnderruns`, "tx underruns" in the live log): the margin is about one block. The first blocks after a
  model change are late: the amp holds its output at zero for 10 ms between the old model's fade-out and the new one's
  fade-in, the new model running (`NeuralAmp::setHoldMs`), and `NodeHost` does the same between two instances (a mode change;
  `holdFrames`, 480), so a late block plays in a silence. The local
  monitoring latency is that round trip plus the chain's own (FIR amp 3 samples, pitch stages about a period).
- Live I2S audio is behind `CONFIG_JAMZERO_REAL_I2S` (default off). Instrument mode runs the PGA at +3 dB and the ADC's digital
  volume at -3 dB (`AudioShieldConfig::instrumentPgaDb`, applied while the ADC is muted around a mode change): the same level,
  about 3 dB less noise; +6 would clip a hot guitar. The input noise is the converter's own: a high-gain model brings it up to
  an audible hiss between notes, which the chain's noise reduction (on by default) is there for. The DMA runs during the package import before the audio task
  reads, so rx overruns are counted at start (reported apart).
  Live mode options: `CONFIG_JAMZERO_LIVE_PRESET` (part of a preset name to start on; empty: the package's preset) and
  `CONFIG_JAMZERO_LIVE_CYCLE` (every preset 20 s each: the board has no buttons yet); volume 0 dB. With
  `CONFIG_JAMZERO_SD_TEST` the package comes from the card. A package with a room brings up Ethernet (DHCP, else AutoIP) and the
  UDP socket before the audio, and the status lines add the room (streams, jitter buffer, packets, losses).
  `-DJAMZERO_P4_PACKAGE=<folder>` bakes another package into flash (a test package kept outside the repository).
- The emulator build is slow (about 100 s); use the native tests for fast iteration.
- AoO's network client (`AooClient`: rooms on an AoO server, NAT traversal) is built on the P4 and the host (`JAMZERO_AOO_NET`,
  on by default; the host also builds AoO's server, which `test_room_server` runs). `compat/aoo_lwip_compat.h` (forced into
  AoO's sources) makes `getsockname` report the interface's address for a socket bound to 0.0.0.0: AoO finds its local
  address from a UDP socket connected to 8.8.8.8, and lwIP reported 0.0.0.0, so the board announced only its public
  address. The room server client's thread: core 0, priority 4, 16 KB stack (`setRoomServerThreadHook`). int32_t is
  `long` on this toolchain: patch 0004 gives oscpack's stream an `int` overload (`msg << 1` was ambiguous) and AoO's send
  functions the `AooInt32` return of `AooSendFunc` (the same machine code on macOS). AoO's server sources are left out of
  the firmware. The app partition
  is 8 MB minus 64 KB and the package is at 0x800000 (1 MB). The board's flash is 32 MB (a GigaDevice chip, detected at
  boot), which `sdkconfig.defaults` now says; it said 4 MB, and the firmware with LVGL (2.97 MB, of which LVGL 435 KB, the
  package JSON code 282 KB, the guitar engine 253 KB, AoO 212 KB, libstdc++ 200 KB, the control protocol 200 KB) no longer
  fit the 3 MB partition. A build folder made before keeps its own sdkconfig: set CONFIG_ESPTOOLPY_FLASHSIZE_32MB there too.
- microSD card (`esp::mountSdCard`, Waveshare's own SDMMC demo): SDMMC slot 0, 4-bit, CLK 43, CMD 44, D0-D3 39-42; from the
  Waveshare schematic (`board` repository, `datasheets/ESP32-P4-ETH-schematic.pdf`): the card's supply is ESP_3V3
  through a P-MOSFET whose gate is GPIO45 (10 kohm pull-down: on unless driven high), CMD and D0-D3 have 51 kohm
  pull-ups to the P4's LDO channel 4, which also powers that IO bank (the P4's internal pull-ups are on as well);
  never formats. Mounts and remounts run on a task of their own (`runCardTask`): ESP-IDF 6.1 deletes the SDMMC controller's
  mutex while holding it (every failed mount: seen with a card without a FAT file system; by the code, a missing card too), and the calling task then never gives an
  inherited priority back: the control task stayed above the network task and cut the room's audio at each status line (live
  log: `priorities:`, 0 mutexes and none inherited expected). `CONFIG_JAMZERO_SD_TEST` mounts it, lists `/JamZero`, measures read and write, writes then renames a file
  (how a preset save replaces one), imports the package in `/sdcard/JamZero` instead of the flash one and measures every
  preset, found ones included. Live mode imports the flash package with the card's `/JamZero` over it
  (`config::OverlayFileSource`): a file is read from the flash when it is there, else from the card, a folder lists both,
  every write goes to the card, and `config.json` is always the firmware's (a write to it is dropped). So the card's
  `presets/`, `models/` and `impulses/` join the library: a found preset is parsed at import and its model read only when it
  is chosen (nothing copied to flash, no flash space needed), a preset saved lands on the card, and a flash file cannot be
  hidden, changed, removed or renamed (see Factory files). Without a card: the flash package alone, read-only.
  Checked on a board: two presets of `presets/Kemper` listed and one played (`test_config` covers the rules). Live mode
  also takes its audio files and recordings from `/JamZero` (`PosixFileSource(root, writable)`: writes go through a temp file and fsync, folders are
  created, a file being streamed is closed before it is renamed or deleted); without a card there is no file and no
  recording. At boot it creates `JamZero/` and its `tracks/`, `recordings/`, `presets/`, `models/`, `impulses/` and `sequences/` on the card (the desktop package gets
  `recordings/` too), and an empty Player screen says in its middle where files go (with Open folder on a computer), or without a card asks for one and a restart, the card being mounted only at boot (`ControllerSettings::cardMissing`, `card_missing` of the protocol's `recorder`).
  Recording to the card: the bus runs at 5 MHz. Recordings are written by their own task (`recorderTaskMain`, core 0,
  priority 6, every 20 ms; `ControllerSettings::recorderThread`), one 512-byte sector at a time (single-block writes, no stop
  command: cheap cards lost the response to the controller's automatic stop after a multi-block write and stayed silent until
  a reset), the WAV header padded with a JUNK chunk so the audio starts at byte 4096, chunks of 16384 frames (96 KiB),
  unbuffered, sizes and sync every 10 s. The ring is 10.9 s on the P4 (4 MiB of PSRAM) to cover the driver's 5 s wait for a
  card. `RescanLibrary` leaves the card alone while it records or plays (the stop reads the list again). After a write error
  the recorder calls `ControllerSettings::recoverMedia` (the P4 powers the card off through GPIO45 for 300 ms, lines held
  low, and remounts it under `PosixFileSource::remount`, which every card access waits for) and goes on in the same file
  (`IFileSource::reopen`), the unsynced audio counted as lost; the remount does not bring a failed card back (only a reset
  does). The JSON of the control protocol and of the model files lives in PSRAM on the P4 (`jamzero::setJsonHeap`) and the SD driver's bounce
  buffer is preallocated (8 KiB internal). Card trace (`esp::dumpCardTrace`, `esp_platform.cpp`): every card access (task,
  operation, file, offset, size) in a ring of 64, printed when a recording write or a remount fails. Why multi-block writes
  fail on this board and not in a MacBook's reader is not known (a limitation of the card supply, ASSUMED).
- Internet rooms test: `CONFIG_JAMZERO_SERVER_TEST` (host `CONFIG_JAMZERO_SERVER_HOST`, default `relay.jamzero.audio`, port
  7078, room `jamzero-test`) skips the benchmark, waits for a DHCP lease, connects with `AooClient`, joins the room and prints
  AoO's events for a minute; AoO's threads get 16 KB stacks on core 0 (`esp_pthread_set_cfg`; the default 3 KB is too small).
  `CONFIG_LWIP_AUTOIP_TRIES=2` (chosen for the direct cable) makes a DHCP lease slow behind AutoIP.
- Two boards: `CONFIG_JAMZERO_PAIR_ROLE` = 1 (A, sends 220 Hz) or 2 (B, 330 Hz) skips the benchmark phases and joins room `lan`
  (one peer, `auto:9000`) in Guitar: DHCP, else AutoIP; the boards find each other (local-network discovery, below), then 30 s with
  statistics every second; after 15 s each mutes its own input and must hear the other's tone (median of the muted seconds).
  One build folder per role: `idf.py -B build-pair-a -D SDKCONFIG=build-pair-a/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;<file with CONFIG_JAMZERO_PAIR_ROLE=1>" build`.
  The same build measures the latency between the two boards (a click every 200 ms of each clock, the clocks related by
  NTP-style pings, onsets timed on the receiver's output).

## Firmware updates (pedal) and the app's check

- From the Settings screen, only when asked: a touch looks for an update, a second one asks, then installs it, a third restarts
  (`IUiBackend::updateInfo`, `checkForUpdate`, `installUpdate`, `restart`; `UiPresenter::touchUpdate`). Refused while recording. The
  row shows on a pedal and in the standalone app (macOS, Windows), not in the plugin nor a remote window. No command of the
  control protocol yet.
- The app (`desktop::AppUpdate`, `update::AppCheck`): looks once at start (on a thread of its own; not with `--no-update-check`
  nor in a run that stops by itself), and again from Settings, for a later release that holds its zip (`JamZero-macos.zip`,
  `JamZero-windows.zip`; `readReleaseFile`). A version found is said once on whatever screen is open, and the Settings row
  then reads "Download version X": a touch opens the zip's address in the browser (`desktop::openUrl`, https only, no shell).
  Nothing is installed by the app: the person replaces it as at the first installation. HTTPS through the system's client
  (`desktop::HttpsSource`: NSURLSession, WinHTTP; 15 s), `JAMZERO_UPDATE_URL` (CMake, same API as the pedal's). Checked on
  macOS against GitHub; WinHTTP is built, never run. Not done: installing in place (the app and plugins replaced, then a
  restart), a check from the plugin.
- `libs/update`, portable: `readRelease` (GitHub's own description of the latest release: the version from the tag, and the address,
  size and SHA-256 it gives for each file; the pedal's two files are known by their names, `kFirmwareName`, `kPackageName`) and
  `Updater` (check, install, progress; `ISource` and `ITarget` are the platform's). Only a later version is offered, and the
  new slot is made the one that starts only once both files are written and match. `test_update`.
- Nothing is signed (the owner's choice): the pedals trust what is published in the repository, over HTTPS, and the hashes
  catch a damaged download. Whoever controls the GitHub repository could publish a firmware to the pedals that ask for one.
- P4 (`esp_update.cpp`): HTTPS to GitHub's API (`CONFIG_JAMZERO_UPDATE_URL`; a public repository, 60 requests an hour per address), a task of its
  own (`update`, core 0, priority 2, 16 KB stack in PSRAM); every flash access runs on the control task (`runOnCommandTask`).
- Partitions (`partitions.csv`): two firmware slots, each with its package (presets and amps), in the first 16 MB. The table and
  the bootloader cannot be changed by an update. `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`: an updated firmware that resets before
  two live status periods with audio gives way to the previous one (`confirmFirmware`).
- A release (steps in `.claude/skills/release/SKILL.md`): raise `project(jamzero VERSION ...)` and push the tag `v<version>`: GitHub builds the firmware and
  publishes it; `jamzero-pedal-usb.bin` is the whole flash for a first installation. The app's zips are
  published without a version in their names (`JamZero-macos.zip`, `JamZero-windows.zip`), so `releases/latest/download/` links stay true.

## Presets of jamzero.audio

- A preset's page gives a code of 6 digits that works for 30 to 60 minutes (the site works it out from the preset and the time and
  keeps nothing), a zip (the preset file and how to add it) and, on a Mac, a link to the app.
- "Get with a code" (Presets screen; pedal, app and plugin, not a remote window nor Linux, which has no HTTPS client): the code is
  typed on a pad of digits, `update::PresetDownload` (portable, `ISource`) gets `<JAMZERO_PRESET_URL><code>`, a preset file of at most
  64 KB, and `UiPresenter::followPresetDownload` hands it to the node (`ImportPreset`). Set by `JAMZERO_PRESET_URL` (CMake) and
  `CONFIG_JAMZERO_PRESET_URL`: released versions call `https://jamzero.audio/api/codes/`, so the site must keep that address.
- `ImportPreset` (`preset.import` in the control protocol) checks the file and loads its amp before writing anything, saves it as a
  new preset in `presets/` and chooses it, unless there are unsaved edits (then it only joins the list). The same preset again is
  chosen, not added twice. On the pedal it goes to the microSD card; without one the screen asks for it.
- A preset file names its amp by path: only the factory amps can be used by the site's presets, nothing else is downloaded.
- macOS: the app registers `jamzero://` (`Info.plist.in`, `desktop::onPresetLink`); `jamzero://preset/<code>` starts the same
  download. Not on Windows and Linux.
- The pedal downloads on the updater's task (`esp_update.cpp`): built, not tried on a board.
- Tests: `test_update`, `test_ui_presenter`, `test_ui_screens` (`presets_get`, `presets_code`), `test_node_controller`.

## Git

- Commit in logical units (portable code and native platforms, then the ESP32-P4 platform side).
- Build outputs (`build*/`, `sim-out/`, `platforms/esp32p4/build`) are git-ignored.

## References

AoO https://aoo.iem.sh/, ESP-IDF https://github.com/espressif/esp-idf,
ESP32-P4 emulator https://github.com/espressif/esp-emulator, LVGL https://github.com/lvgl/lvgl, clap-wrapper https://github.com/free-audio/clap-wrapper.
