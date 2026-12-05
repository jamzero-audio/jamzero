# AGENTS.md

JamZero: a low-latency guitar and audio-over-IP system. One set of portable C++ libraries, three products:

- **ESP32-P4 device** (`platforms/esp32p4`): a standalone pedal/node on a Waveshare ESP32-P4-ETH with a custom ES8388 shield, touchscreen,
  Ethernet and microSD; works without a computer.
- **Plugin** (`platforms/plugin`): CLAP, VST3 and AU (clap-wrapper, no JUCE) for DAWs.
- **Standalone app** (`apps/desktop`, `platforms/desktop`): the same node and UI on a computer's audio interface (macOS first, Windows later).

The simulators (`node_sim`, `ui_sim`, the ESP32-P4 emulator) are development tools, not products. The ESP32-P4 has the tightest CPU and memory
budget: DSP is sized for it, and latency or capacity claims need a measurement on it. This file is the only project document (it replaces SPECS.md).

## Principles

- Portable real-time audio system first: the three products share the same audio, DSP, routing, network, configuration and UI libraries.
- Modular small libraries with clear responsibilities; no framework for its own sake; no JUCE; conservative abstractions.
- Testable without hardware (simulation is mandatory), instrumented (metrics are mandatory), explicit about CPU and memory budgets.
- Every reported number says whether it is simulated, estimated (ASSUMED) or measured, and where (host, emulator, silicon).
- Out of scope: MIDI (no MIDI library, no USB-MIDI, no keyboard or synth mode), loading arbitrary plugins or executable code, USB HID footswitches.
  The command model stays open to future controls.

## Conventions

- Code and comments are in English, even if the conversation is in French.
- Use one-line comments, especially for function descriptions.
- Do not create README or explanation markdown files for a feature: features are documented here. The root `README.md` is the GitHub
  front page (logo in `assets/jamzero-logo.svg`) and `CONTRIBUTING.md` the guide for pull requests (tests, recordings before and after a
  change to the sound, how to add an effect): keep both short, and their status table and commands true when something changes.
- Do not build UI, USB or other hardware-specific code before the native simulation covers it.
- Never describe a placeholder as functional. Label unmeasured numbers as ASSUMED in the code.
- Do not rewrite AoO or RTNeural, do not put JUCE in shared libraries, no MIDI library.
- Before a large feature: the CMake dependencies it adds, the public interfaces between libraries, external dependencies and versions, and the
  hardware assumptions it cannot verify yet. Keep the native build working throughout.
- Finish a milestone or feature with: what changed, the build commands actually run, test results, known limitations,
  performance assumptions, next step.

## Milestones

- Done: M0 modular architecture, M1 native AoO simulation (two nodes exchange real PCM through the real AoO library, reproducible), M2 guitar
  engine, M3 modes and configuration, M4 UI simulation, M5 ESP32-P4 firmware (builds, emulator smoke test `run_emu.sh`).
- M6 hardware audio integration (codec driver and I2S/DMA on the board, two boards exchanging audio, measured deadlines, underruns and CPU):
  started. Done on the board: the ES8388 over I2C, live I2S with a guitar on the Hi-Z input (no listening yet: nothing on the
  output), two boards exchanging synthetic audio, measured costs and latency. M7 calibration and optimization (simulator compared
  with measurements, memory placement, multistream capacity, sustained load): not started unless asked.
- Done since: local-network rooms with dynamic members (fixed receive slots, each node announces the sink it reserved for every
  member, released on leave; see network_aoo), and the same rooms across networks through the room server (jamzero-relay, a
  separate repository; this one holds the client side, and its tests run AoO's own server in process).
- Later, not now: the configuration generator (a browser app in TypeScript producing packages for several nodes, validated together; nothing
  uploaded unless asked), Opus on the wire, packet redundancy (only after measurements).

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
         ESP-IDF | desktop (miniaudio, sockets) | plugin host | simulator
```

- Dependencies point one way: platforms depend on libs, libs never depend on platforms; no circular library dependencies; one CMake target per
  library. The ESP-IDF project consumes the portable libraries through its CMake; never duplicate sources for a second build system.
- Hardware access goes through `libs/audio_core` and `libs/audio_device/include/jamzero/device/platform.hpp`.
- `domain`: modes (Guitar, Audio, Monitor), state snapshots, presets, rooms, streams, commands. Commands do not depend on their origin
  (touch, desktop, plugin, future controls). No RTNeural, AoO, LVGL or ESP-IDF here.
- `audiobus`: mono and stereo sources, per-stream gain, mute and pan, local monitoring, master gain, stereo mix, optional processor per input.
  Rules: no network feedback loops; local monitoring never goes through the network; guitar DSP only on the guitar input; gains smoothed;
  defined behavior for a missing block (the last one faded out once, then silence); bounded buffers; no allocation in `process()`; no virtual
  call per sample. It does not know how packets travel. Stress configurations (1, 4, 8, 16 sources) are tests, not P4 capacities.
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
  the receiver reserved for it. A member silent for 3 s leaves and frees its slot; a new address moves the stream. A node
  with no free slot ignores the newcomer (nothing flows either way; the newcomer keeps its own slots ready). At most 8
  routes per announce; announces are validated and never reach AoO. `SimNetwork` delivers 255.255.255.255 to every node on
  the port (`test_lan_room`: three nodes hear each other, one leaves, a fourth takes its slot; a full room leaves the
  newcomer out). A member's name renames its slot stream (`Device::setStreamPeer`; a slot stream is `present` only while a
  member holds it, and the screens hide the others).
- Rooms across networks (`room_server.hpp`, `RoomServerClient`): a node in a room with `auto` slots also joins the AoO group
  `jamzero-<room id>` on the room server (jamzero-relay: rooms and NAT traversal over TCP and UDP, its relay off, never the
  audio) as `<player name>-<instance>`. The client is AoO's, on the node's own UDP socket (external socket), so the paths its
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
  one hears the other. Checked on the boards: B behind the home router (192.168.1.x), A and a Mac behind a second router
  under it (192.168.2.x, A seen as a symmetric NAT); B did not advertise its local address until the lwIP fix (P4
  section), and the home router does not loop back to its public address; after it A's guitar reached B, 750 packets/s,
  0 lost. Not tested: two members in different homes (only the hole punching then), a symmetric NAT on both sides (no
  relay fallback).
- Network link: `ControllerSettings::linkUp` (the P4: `esp::ethernetLinkUp`, from the PHY's link events, or no link 3 s
  after the driver started) turns Connecting into `ConnectionState::NoLink`: the screens then hide the network status (the Home
  indicator, the state after the room's code) rather than say "connecting", and the Network row of Settings says
  "Cable unplugged"; the desktop does not report its link. Live mode on the P4 waits for an
  address as long as it takes, so a cable plugged in after boot brings the room up.
- Rooms of the device (`domain/room_code.hpp`, `NodeController` room commands): a room is made on the device
  (`CreateRoom`: a random code of 8 hexadecimal digits, 32 bits, shown "7E1F-2A9C", its id the code in lower case) or
  joined with a code (`JoinRoom`, dashes, spaces and case ignored; typed on a pad of 16 large keys, Backspace and OK, since
  the full keyboard was too small to type on); its name (at most 32 characters) is
  optional and local, never sent (`RenameRoom`); `ForgetRoom` drops one (leaving it when active), `LeaveRoom` plays alone.
  Every device room is three `auto` slots on the room port (`makeDeviceRoom`, sinks 1-3, "Player 2..4", two channels each): four musicians.
  At most 12 rooms are kept (the oldest that is not active makes way). The player name (`SetPlayerName`, 1 to 24
  characters, default "JamZero") goes into the announce at once, without a rebuild. Rooms, the active room and the player
  name are saved with the other settings (`known_room=CODE name` and `player=` lines) and the last room is joined again
  at boot. The package's `rooms` (fixed addresses) are still read, for the simulators, benches and tests; `device.name` is
  only a label in reports, never shown. `test_device_rooms`: codes, lifecycle and restart, two devices meeting by code.
  Measured jitter buffer (`latency_policy.hpp`, `AooSessionConfig::adaptiveLatency`, on in Guitar): a stream starts at the
  configured depth (Guitar: at most 5 ms), the sink pings each new source every 50 ms for 2 s, then the depth drops to
  (p95 - min of the round trips + one block) x 2, at least one block (the factor 2 and the block are ASSUMED margins); an
  underrun later raises it (x1.5 + one block, up to the configured depth) and nothing lowers it again until a new source
  appears. A change resets the AoO stream (a short gap); underruns within 0.5 s of a change are not counted against it.
  AoO stamps its pings with the system clock, so the simulator checks the mechanism, not the depth. The network thread never
  calls the DSP graph: bounded queues in both directions. LAN without any Internet server; WAN through a configurable AoO server, without
  assuming NAT traversal works everywhere. Metrics: packets sent, received, lost, late, sequence gaps, resend requests, jitter buffer and queue
  depths, drift, active streams and peers (a peer counts while it was heard in the last 3 s,
  `AooSession::kPeerTimeoutSeconds`: it used to count forever, so a node showed Connected after its cable was pulled).
  Clock drift (`clock_sync.hpp`, `ClockSync`, `NodeConfig::clockSync`, on by default): AoO compensates drift between two
  sample clocks by resampling, but only from the stamps it is given, and every node stamps with a clock from the same quartz
  as its audio (the P4: `esp_timer`), so each alone saw 0 ppm. Measured between the P4 in Paris and a Linux node in Nantes
  (one endurance session, on a temporary branch): about 30 ppm, the jitter buffer fill sliding 4.6 ms in 140 s,
  an underrun and a stream reset every 2-3 min one way. The relayed clock: every node pings (datagrams "JZCLK", 31 bytes,
  20 per second per peer, never handed to AoO) the nodes whose AoO packets it hears and those that ping it, takes each
  second the offset of the shortest round trip to the reference (the smallest instance heard: the discovery instance, else
  random), fits a line through the last 128 (`ReferenceFit`; with 5 pings per second and 64 s the rate it followed wandered 13 to 44 ppm where the probes of the endurance session saw 25 to 36, and the buffer drifted into an underrun; with 20 and 128 s, 23 to 35 and no underrun past the start in 5 min) and stamps AoO at the reference's rate: only the rate, never
  the time, so a lock or a new reference never makes the stamps jump (a first version stepped to the reference's time and
  the stream did not start again). No server: it works on a direct cable as through the room server's punched paths. AoO's
  sources and sinks are now set up with `kAooFixedBlockSize`: without it AoO's dynamic resampling never ran
  (`dynamicResampling` was on, but did nothing). Same session after both: 0 underruns either way, latency within 12-13 ms
  and 16.6-18.1 ms over 5 min (each direction kept the fill it started with: see the recentering below). `test_clock_sync`
  (fit, election, malformed datagrams) and `test_simulation` (two nodes whose clocks are their sample clocks,
  `"sample_clock": true`, 200 ppm apart, 5 ms buffer, 40 s: the stream breaks without, 0 underruns with). The 20 ppm
  quartz tolerance and the 64 s window are ASSUMED fine for every board; a reference that leaves makes the others run on
  their own clock for about 4 s until they lock on the next. The P4's live log prints the clock line. No blind
  packet duplication.
- Blocks between the audio and network threads (`AooSession`, measured on two boards over a direct cable, Kemper AC30 FIR
  preset, 5 ms jitter buffer; the live log's `handoff:` line, mean and max of each second). Receive: the queue holds one
  block ahead (`rxPrefillBlocks`); when the audio thread found it empty, the pump made up for it by queueing one more,
  which stayed for good, one block (1.33 ms) more per such underrun for the life of the stream. A stream start had 3 to 6,
  so a received block was 2.3 and 3.5 ms old when played instead of about 1. The audio thread now drops the older blocks
  when the queue holds more than the prefill (`rxQueueTrimmed`; `test_aoo_session`). AoO is given the time the audio
  thread queued the block (send) or asked for it (receive), not the time the network thread runs. The audio thread wakes
  the network thread after it took its received blocks (so the next ones are made while the chain runs) and after it
  queued its blocks to send (`IPacketTransport::wake`): on the P4 a task notification to `net-wake` (core 0, priority 11),
  which sends one byte to the node's own socket over the loopback interface (at most one waiting); the network task waits
  on its socket as before, and makes the received blocks before it sends. Waking only after the block left the received
  block what the block left of its period minus the wake: 0.5 ms at 50% load, and in some phases between the two boards
  about 2 blocks a second came too late (silence) for a minute. Without any wake (blocks made when packets arrive, or
  after the 1 ms wait) 15 and 292 came late in 3 min on the two boards, depending on the phase between them: the blocks
  the receive queue used to keep for good had hidden it, and one more block ahead would cost 1.33 ms. Send wait 0.25-0.40 ms mean, 0.8-1.2 ms max -> 0.17 and
  0.25-0.43; received block 0.95-1.1 ms old -> 1.02-1.07 (max 1.1-1.3); 3 min: 0 late, 0 lost, 0 jitter buffer underruns,
  network task never paused over 1.2 ms (live log: `network task longest pause`), audio 50% unchanged, also with 120
  `describe` replies (15 KB each) on the serial link. A select() over the socket and an eventfd was tried first and
  again later: with a 1 ms timeout it did not sleep, and the network task took all of core 0.
- Pauses of the network task (measured with a task holding core 0 for 15 ms every 2 s, 55 s): AoO's jitter buffer held
  twice the latency, so the packets that arrived at once overran it and the stream restarted (101-105 overruns, 30-35
  underruns); its room is now the configured latency plus `AooSessionConfig::sinkBurstSeconds` (30 ms, adds no latency;
  AoO's fill ratio is of that room, so the live log's fill reads lower) and lwIP keeps 32 datagrams per UDP socket
  instead of 6 (8 ms of a stream; `sdkconfig.defaults`, a build folder made before keeps its own value): 6-8 overruns,
  6-10 underruns. A pause still plays as silence for its length. Not done: the desktop node still polls; the received
  block could be made later and mixed after the chain (less age, a lost block if late).
- Core 0 in a room (P4, FreeRTOS run-time statistics, throw-away build): the network task pumped AoO after every datagram,
  about 2,450 passes a second of about 230 us, 57% of core 0; with lwIP (15%), the screen (19%, it takes what is left by
  design) and the wake relay (5%), core 0's idle task ran under 20 ms in 5 s, the task watchdog fired every 5 s, and its
  interrupt printed a register dump (1.2 KB at 921600 baud, interrupts off) that stopped core 0 for 13.5 ms (64 ms the first
  time). That was the "13 ms stall" seen before: the packets held back then reached the other board at once (overruns, the
  fill jumping). Now the network task hands each datagram to AoO and pumps only on the audio task's wake or after 1 ms, and
  `AooSession::sendPending` does nothing until a source has a new block or 1 ms passed: 45-50% of core 0, idle task
  80-350 ms in 5 s. Still thin, so the watchdog no longer watches core 0's idle task (`sdkconfig.defaults`; core 1, the
  audio, stays watched). Tried and dropped: skipping the AoO sinks of empty slots (60 us each a pass, but a stream then
  started later with a fuller buffer, and a guitar test over AoO came out resampled), lwIP's task on core 1 (core 0 idle
  1.3 s in 5 s, but blocks over budget on the audio core at every boot). Three boots, 90 s each, room server on: 0
  watchdog, longest network pause 1.4-1.5 ms, 0 lost, 0 underruns, audio 50-52% mean, 64-69% worst, 0 blocks over.
- Jitter buffer recentering (`AooSessionConfig::recenter`, on): the fill a stream settles at depends on how it started (the
  two boards: 0.5 to 0.9 of the depth by session; the Paris - Nantes session kept 12-13 and 16.6-18.1 ms), and nothing else
  moved it. The pump averages each received stream's fill over 1 s (AoO's fill ratio times its room, read every 8 blocks),
  and when it is more than 0.5 ms from the stream's depth (until it is back within 0.15 ms) stamps that sink's clock (only
  the sink's) 50 ppm fast or slow per ms of error, at most 300 ppm (0.5 cent, ASSUMED inaudible), so AoO's resampler drains
  or fills it without a gap. Nothing for 1 s after a stream starts or the depth changes. The gain: AoO's rate estimate lags
  3-4 s, and 80 ppm per ms or more oscillated in the simulator. `test_aoo_session`: the path's delay steps by 4 ms, the fill
  stays 4 ms off without, comes back within 0.6 ms with, no underrun; in `test_simulation` (200 ppm, no relayed clock) it
  carries the drift on its own (a standing error of 4 ms at its limit), with the relayed clock it has nothing to do. Live
  log: `fill`, `min`, `depth`, `recentering`. Boards (direct cable): the fill within 0.5 ms of the depth on both sides, 0
  to 57 ppm. A -> B through the cable (the probe of the live I2S paragraph, three boots, a throw-away build): 109-126
  samples after the cable, against 80-89 in that paragraph (depths not compared run for run; not explained yet).
  The live log's `min` is the lowest fill of the last whole 5 s window, computed by the network thread: it used to be
  reset by every `stats()`, and with three readers (the status line, the screen, the control protocol) the status line
  often found nothing (it printed -1000).
- Only the network thread calls into AoO; `AooSession::stats()` (any thread) reads what that thread publishes (active
  streams, fill ratio, drift). It used to ask AoO for each sink's fill: on ESP-IDF a sink's per-source lock is a pthread
  rwlock whose try-lock fails while another thread is inside it, even a reader, and AoO's process then leaves that block
  silent and skips the next one to catch up, counting nothing. A player heard it as small clicks on loud attacks (a song
  sent by B in Audio mode, board A receiving through the room server, every 5-20 s); a recording on A held 64-sample
  blocks of exact zeros on both channels while every counter stood still. Turning off AoO's resampling on A changed
  nothing; after the fix the same song played clean by ear, and 30 min on A: about 440,000 packets, 0 lost, 0 jitter
  buffer underruns, 0 late blocks. The live log adds `xrun blocks` (AoO's empty blocks) and `sink silent` (a sink with a
  stream that made no block); neither has moved since.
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
  keep them in sync when the board changes. Codec ADC/DAC delays and the I2S block latency are assumptions until measured (M6).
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
  (`UiConfig::flushBand`), each band is rotated and copied into the frame buffer by the 2D DMA. A first version drew the
  whole 32-bit frame (1.2 MB of PSRAM) and copied it by CPU: the audio went from 49% to 87% mean with about 1,300 blocks over
  budget per 5 s (the shared L2 cache, ASSUMED); the panel refreshing alone costs nothing measurable (49.3%). Measured with
  the bands (Marshall 1959 FIR preset, no guitar): audio 49-50% mean, worst 56-90% while the screen redraws, 0 blocks over
  after the first; a full screen takes 100-140 ms to draw (slow), a tab or button 12-40 ms; internal RAM 80 KiB free at
  worst (the LVGL pool, 500 KiB, is in PSRAM through `jamzero_lvgl_pool_alloc`). Commands from the screen run on the control
  task (see P4 threads): flash reads and writes switch the cache off, which a task with a PSRAM stack must not be running
  (a flash write from the UI task reset the board in a loop). LVGL at -O3 draws a full screen in about 103 ms, at -Os
  in 112 ms: the time is not in LVGL's code generation (the waits for the 2D DMA per band, or the widget rebuild, not
  measured apart yet).
- Touch: GT911 at I2C 0x14, read every 10 ms by its own task (`touch`, priority 3) so a tap during a redraw is not lost; a
  press released before LVGL reads the pointer still clicks (`UiView::setPointer` latches it). Its reported size (480 x 640)
  does not match its axes: x runs along the 640-pixel side, both reversed, scales 1.36 and 0.70. The mapping is a fixed
  affine fit per way up, measured on the first panel (ASSUMED the same for every panel of the model): the normal way up, five
  targets, 9.9 px at worst; turned, 9 targets tapped 8 times, mean error per target 0-13 px. Turning the normal fit by 180
  degrees instead put every tap 26-38 px too low: a fit holds where a finger lands against what it aims at, which does not
  turn with the panel. Turned, the raw y stops at 639, which is screen y = 451: the lowest 29 lines all read as 451 (a
  control there must be taller than that); the normal way up loses the same edge of the glass.
  There is no calibration on the device: nobody would know to start one, and a screen touched at boot must not open it.
- AoO's 64-bit atomics: by default AoO emulates `double` and `int64` atomics with a global spinlock that spins without
  yielding. On a board in a room the network task (priority 10, core 0) spun on it for good while a lower-priority task of
  the same core held it (task watchdog, `aoo::source_desc::try_decode_block`, after joining a room). The P4 build sets
  `AOO_HAVE_ATOMIC_DOUBLE` / `INT64` and `ESP_PLATFORM` for AoO, so they go through ESP-IDF's `__atomic_*_8` (a critical
  section with interrupts off: the holder cannot be preempted); no call to AoO's spinlock is left. Checked: 10 leave and
  join cycles then 2 min, no watchdog, both boards connected. Audio in a two-board room (Marshall 1959 FIR) 54-59% mean,
  71-90% worst, 0 blocks over; an A/B with the spinlock build was not read (the boards' logs came back empty after the
  flashes), so the cost of the change is not measured.
- Cache arbiter livelock (all P4 revisions, confirmed by Espressif in esp-idf#19369, not fixed in IDF 6.1): with the L1 D-cache
  preload arbitration that `cache_hal_init()` sets ("arbitrary"), one core spinning on a cached address while the other misses can
  livelock, seen as a store/load access fault at a valid address. At boot it hit the ROM memset of `prvInitialiseNewTask` on 28 of 60
  resets (two v3.2 boards). `esp_platform.cpp` sets the L1 D-cache back to round-robin in a constructor (Espressif's recommendation;
  L2 unchanged): 0 of 160 resets. Cost measured on the board: `nam-lite-cab` mean +2.7% (p99 97% -> 101%, 7 blocks over budget),
  the paced LSTM run p99 86% -> 96%; the other presets within 0.5%. Drop the constructor once ESP-IDF ships its fix.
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
  over and wait), the only task with a large internal stack (48 KB; 22 KB never used after mode and preset changes). The
  serial and TCP control threads keep 16 KB (12-15 KB never used), the screen has no worker of its own. It used to be three
  48 KB internal stacks: the screen's worker, created on the first tap, failed once internal RAM was fragmented (largest
  block 45 KiB), and every command from the screen then answered "Cannot ..." without a reason. The live status prints
  every control-side stack's unused bytes.
- Internal RAM and mode changes: blocks under `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` go to internal RAM first. At 4096 one
  node instance (Jam, a FIR amp preset) took about 100 KB of it (graph 30, preset parse 25, chain 46), and the controller
  freed an old instance only after the next build, so a second mode change held three: internal RAM reached 23 bytes and
  FreeRTOS could not create the new device's mutex (a crash in `Device::addListener`, every second change, already in the
  firmware before the screen). `NodeController::build` now frees retired instances first and the live loop does it every
  5 s. Measured on the board (6 changes, then 30 s): at 4096 internal RAM was still 5-26 KiB free with a minimum of 0; at
  1024 (the setting now) 150-184 KiB, audio mean 50.1% -> 50.7%, worst block 58-79% -> 63-89%; at 512, 175 KiB and 51.5%.
  The first blocks after a change are late in all three (7-16 per change, cold caches).
  AoO allocates its blocks one by one, under that threshold, so they went to internal RAM too: with stereo streams a room
  took it from about 148 to 42 KiB free (largest block 31 KiB), and a change to Monitor crashed the board (`pthread:
  Failed to create task`; once a load fault in the network task, likely the same shortage). The P4 now builds AoO with
  `AOO_CUSTOM_ALLOCATOR` and gives it a PSRAM allocator (`aooPsramAlloc`, `initAooRuntime`): in a room 122 KiB free in
  Audio, 97 KiB in Guitar, at least 61 KiB through Audio, Monitor and Guitar changes; the network task's longest pause
  stayed 1.4-1.5 ms. Its cost on core 0 is not measured (with stereo streams, before this change, the network task took
  59% of core 0 and its idle task did not run in 5 s).
- In the audio hot path: no heap allocation, no blocking mutex, no filesystem, no sockets, no logging, no JSON parsing, no model loading, no UI
  updates, no unbounded loops, no waiting on another task. Prepare every resource before processing starts; parameters and graph changes go
  through bounded, lock-free handoffs.
- Audio safety: smooth volume changes, no pops on preset changes, lost input becomes silence or a fade, no positive feedback through routing,
  output within the configured limits (limiter).

## Operating modes

One firmware; the mode is configuration (it selects the audio graph, controls and UI), never a different build.

- Guitar: guitar input -> chain -> output and the room stream, local monitoring with no network round trip, the room always
  heard, a short jitter buffer (at most 5 ms, then measured) and a 0.1 s resend window. The settings only matter in a room:
  alone, nothing goes through the network. It replaces the former Jam mode: `"jam"` in a package or saved settings reads as
  guitar, and `monitor.remote` is ignored.
- Audio: transparent line in/out over AoO, stereo, no neural processing required.
- Monitor: receives several streams, per-stream levels, stereo mix, master and mute, connection health.

## Security and stability

- Validate all external data: JSON, packages, models, WAV IRs, network messages. Reject path traversal, oversized files, unsupported model
  formats, invalid JSON, incompatible schema versions and executable content.
- Bound stream counts, buffers, model sizes, IR lengths, total memory and configuration size (`limits` in the package).
- Remote control is open to the local network by default (private, link-local and loopback addresses only) and behind a password when
  the package sets one (see Control protocol). Room credentials are provisioned,
  not stored in shared presets.

## Simulation and performance

- The simulators run the real shared libraries (real AudioBus, guitar chain, AoO, domain, config); no fake DSP or AoO. The simulated network
  replaces the socket boundary only.
- `node_sim`: several virtual nodes, WAV and synthetic inputs (sine, impulse, silence, recorded guitar), a deterministic virtual clock per node
  with adjustable drift (`clock_ppm`; `sample_clock` makes the node's clock follow it, as on a board, instead of a shared NTP time), seeded randomness, and a packet scheduler with delay, jitter, loss, bursts, duplication, reordering and bandwidth limits.
  Scenarios in `tests/scenarios/` (two nodes, four-piece band, remote studio, stress); stream counts there are not P4 capacities.
- Real UDP mode: nodes over localhost or the LAN (`udp_peer`, `test_udp_socket`, `test_desktop_node`); not deterministic.
- ESP32-P4 emulator: boots the real ESP-IDF firmware and FreeRTOS; no I2S (synthetic audio), the ES8388 is a register file. Its time is not
  silicon time.
- Costs per processor: operations and MACs per sample, estimated cycles per block, working and model memory, latency (`estimateCost`). MAC counts
  are not cycles; memory and cache effects are uncertain. When boards exist: measure codec round trip, DSP and model cycles, convolution,
  Ethernet and AoO overhead, PSRAM contention, scheduling delays and underruns, and version the calibration by board, commit, ESP-IDF, clock,
  flags and codec.
- Test categories: unit (mixing, smoothing, DSP, commands, configuration, routing), integration (AoO, multistream, chain, presets, rooms),
  simulation (loss, jitter, drift, disconnection, underruns), golden audio, UI screenshots, safety (invalid configurations, corrupted packages,
  oversized models, malformed network data). Sanitizers on host builds; the firmware build is a separate target.

## Layout

- `libs/`: portable libraries (no platform includes). `audio_core` (audio interfaces), `audio_device` (ES8388 driver, shield, I2S adapter),
  `audiobus`, `dsp`, `guitar`, `player` (MP3 and WAV playback, recording), `tuner` (pitch detector and note logic), `domain`, `config`, `metrics`, `network_aoo`, `node_runtime`,
  `control` (the control model every controller drives a node through: stable identifiers, describe; see Control protocol), `testkit`,
  `ui` (`ui_core`: presenter and view model without LVGL; `ui`: LVGL 9 screens rendered into a framebuffer).
- `platforms/sim/`: simulation only, no real I/O (virtual audio devices, virtual time, simulated network, ES8388 + analog board model in `board/`); namespace `jamzero::sim`, target `jamzero::sim_platform`.
- `platforms/desktop/`: a real computer. `jamzero::desktop_io` = files, settings file, PNG and live audio rings (shared by the simulators and the node);
  `jamzero::desktop` = the standalone node (miniaudio duplex device, UDP network thread, service thread); `desktop_window` = the window loop (Pugl + OpenGL, vendored in `third_party/pugl`, no system dependency).
- `platforms/esp32p4/`: ESP-IDF project (platform layer only; the portable libs are pulled in by its CMake).
- `platforms/plugin/`: the CLAP / VST3 / AU plugin (see Plugin).
- `apps/`: `node_sim` (scenario simulator), `ui_sim` (touchscreen UI controlling a simulated node), `desktop` (`jamzero`: the standalone node), `udp_peer` (remote node process, the room peers of `run_emu.sh`).
- `tests/`: `unit`, `integration`, `scenarios` (JSON for the simulator), `fixtures`.
- `third_party/`: AoO (develop branch), RTNeural, etc. Do not edit.


## Neural models

- `libs/guitar` runs three kinds of models on native engines: RTNeural-format LSTM (8/12/16/32), Neural Amp Modeler A2-Lite
  WaveNet (`.nam`, 3 channels; a SlimmableContainer selects its smallest submodel) and FIR amp profiles (`.json` with
  `"format": "fir-amp-profile"`). Every supported shape is validated explicitly.
- The NAM engine (`native_wavenet.hpp`) is checked against NeuralAmpModelerCore via `tests/fixtures/guitar/golden_nam_a2_lite.f32`
  (input then output, float32; generated with NAMCore commit 0b3d3c97, generic path).
- Load-time results are computed once (`design_cache.hpp`): a NAM network's calibration ranges and a FIR amp's two filters are
 kept in a process-wide cache (32 networks, 64 filters, least recently used first) keyed by a 128-bit fingerprint of
 what they come from (the network's shape and weights and the rate; the profile's tables, the cab knobs and the rate), so
 a preset chosen again, or two presets on one model file, do not compute them again; `modelCacheStats()` counts hits and
 misses. Checking a package (`loadPackage`'s dry run, `ModelLoad::Check`) builds the models with unit ranges and silent
 filters of the right length: same cost and memory estimates, nothing playable, nothing computed. Measured on the board
 (a package of 21 presets: 9 NAM, 12 FIR): import 54.7 s -> 3.9 s; choosing a preset the first time is unchanged (FIR
 about 0.5 s, of which 425-458 ms the filter design; NAM about 5.9 s, of which 5.3-5.8 s the calibration), again 57 ms
 (FIR) and 181 ms (NAM), the serial command's own round trip included. Not kept across a reset yet (the first choice of
 each preset after boot pays it again).
- FIR amp design on the ESP32-P4 (`fir_amp_design.cpp`, board, per filter): it was 150 ms of iterative design (about 220
 rounds of a 512-point FFT each way) and 60 ms of rate conversion, which recomputed about 10,000 double precision sines
 (software on the P4) at every call. The conversion's grid (unit steps and band limit per bin) and the FFT twiddles are now
 computed once per rate and size (same results): 13 ms (256 taps) and 25 ms (512). The design's transforms of real
 signals go through a 256-point complex FFT and a split step (`RealFft`): 100 ms, rounding differences only (-70.6 and
 -70.9 dB against the reference, was -70.7 and -70.8). A profile now takes about 240 ms instead of 425-458 (a cab knob,
 the output filter alone: about 125 ms, ASSUMED from these figures); the package import 3.9 -> 2.7 s.
- NAM models run on the portable int16 engine (`wavenet_int16.hpp`, power-of-two requantization, scales calibrated at load from the
 float engine on a built-in signal) when `JAMZERO_WAVENET_INT16` is ON (default; host). `loadNeuralModel(..., WaveNetPrecision::Float32)`
 gives the float reference (golden tests use it). The layer and head loops run through a kernel registry
 (`wavenet_int16_kernel.hpp`: portable reference kernel, platform kernels must be bit-exact). On the ESP32-P4 the PIE kernels
 (`platforms/esp32p4/main/wavenet_int16_pie.cpp`, 3 and 8 channels, registered in `app_main`) measured on the emulator: Lite (3ch)
 about 40% and Standard-shape (8ch) about 61% of the budget in the engine probe, against about 59% / about 375% for float (see silicon below).
 `platforms/esp32p4/probes/wavenet_pie/run.sh` checks the PIE kernels against the portable ones (must print 0 samples differ) and prints cycles;
 the same probe flashed on the board (`idf.py flash` in its folder) is the check that counts, since the emulator differs from silicon (below).
 PIE load/store need 16-byte aligned buffers (`AlignedI16`); avoid double and int64 per sample (no double FPU; 64-bit ops are soft).
 Precision on a real capture (an A2 amp + cab model from TONE3000, its Lite submodel, the `di_pluck` fixture, host): int16
 against float 32 dB SNR at a 0.03 peak, 40 dB at 0.1, 46 dB at 0.3, 35 dB at 1.0 (60 saturations). The same model on the float
 engine on the board (amp only, live, throw-away build): 76% mean, 23-38 blocks over budget per 5 s absorbed by the DMA margin,
 0 tx underruns, the package imported in 2.7 s instead of 18 s (no int16 calibration); the hiss a player heard was the same on
 both, so it was not the int16 engine (see the input noise in the live I2S paragraph).
- Planar layout (`NativeWaveNetInt16<C, Planar>`, the default up to 4 channels): the layer histories, the residual stream and
 the head sums are kept per channel over time, so a vector holds 8 samples of one channel instead of the 3 channels of one
 sample (5 lanes of 8 were zero for A2 Lite). Same arithmetic and weight layouts; `WaveNetInt16PlanarLayer`, portable
 reference `waveNetInt16PlanarPortable`, PIE kernel `piePlanar3` (unaligned windows: `esp.ld.128.usar.ip`, aligned load,
 `esp.src.q`; groups of 8 samples, up to 7 computed into padding). `test_wavenet_int16` checks the planar engine against
 the row one sample for sample (A2 Lite fixture, saturating random networks, uneven blocks). Board probe: 0 samples differ,
 Lite shape 330k -> 197k cycles per block (62% -> 37%). Live on the board (NAM A2-Lite + cab preset, screen on): mean
 66% (was 109%, and 159% before the UI fix), 0 tx underruns, a few blocks over budget per 5 s (worst 104-141%) absorbed by
 the DMA margin. With srcmb's `sat` (below): 62% mean, worst 98-126%, 0 tx underruns.
- PIE on silicon (rev v3.2, measured with throw-away probes): the last operand of `esp.srcmb.s16.qacc` is its `sat` field
 (ESP32-P4 TRM v1.0, 4.7.2.331): 1 clamps the shifted value to int16, 0 keeps its low 16 bits; either way the QACC is
 shifted in place. The kernels passed 0 and the emulator clamps regardless, so on the board a layer that left the int16
 range flipped sign at full scale (NAM Lite: 138 of 2560 probe samples wrong, up to 0.49); this was first read as a
 silicon fault and worked around with two more srcmb and a select per extraction (`PIE_SAT16`). With `sat` = 1 the
 workaround is gone: bit-exact on the board with a hot input (3035 clamps in the Lite shape), Lite planar 197k -> 179k
 cycles, Standard shape (8ch) 517k -> 470k (97% -> 88%). `vadd.s16` and `vmul.s16` saturate. Cost per instruction is not
 one cycle there: a dependent load adds about 2 cycles, srcmb about 2.5, vmul.s16 about 2.9, a taken loop branch about 5.
 Board figures (probe, everything in internal RAM, before the planar layout and `sat`): Lite shape (3ch) 329k cycles per 64-frame block (62%), Standard shape (8ch) 517k (97%); now Lite 179k (34%), Standard 470k (88%).
- L2 cache: it caches both the flash code and the PSRAM data. At 128 KiB the NAM history (about 110 KiB in PSRAM) evicted the code: in the
 firmware the model took 419k cycles instead of the probe's 329k and slowed the rest of the block from 42k to 116k. `sdkconfig.defaults`
 sets 256 KiB (128 KiB less internal RAM; minimum free internal heap over the whole `run_emu.sh` sequence on the board: 167 KiB
 with the Ethernet link down, 73 KiB when the network phase runs a Jam session over a live link). Measured
 on the board (p99 of a 64-frame block): `nam-lite-amp` 71% (was 107%), `nam-lite-cab` 96% (was 182%), 0 blocks over budget; LSTM and FIR
 presets unchanged; paced run with live changes 82% (was 102%), with an MP3 playing 79% (was 158%). Both NAM presets are above the 60%
 target: they fit, without margin for stages.
- Code from PSRAM (`CONFIG_SPIRAM_XIP_FROM_PSRAM`): the firmware is copied from the flash to PSRAM at boot (0.4 s, about 3 MB of
 PSRAM) and runs from there. The flash is DIO at 80 MHz, so a code line missing from L2 cost far more than a PSRAM one, and a chain
 whose PSRAM data evicts the code paid it at every block. Measured on the board (Marshall 1959 FIR profile + Reverb + TwoTap delay,
 the guitar at rest): from flash 92.4% of a block, about 1,050 blocks over per 5 s, the amp alone slowed from 38.7% to 43%, the
 reverb from 13% to 20.6% and the rest of the node from 9% to 16%; from PSRAM 68.4%, 0 over, each stage at its own cost. The
 screen draws faster too (a few redraws, mean 85 -> 68 ms). Tried in the same session and dropped, as they gained nothing once
 the code ran from PSRAM: the stages' code in IRAM, the FIR amp's taps and histories in internal RAM.
- The ESP32-P4 emulator charges about one cycle per instruction and its timing moves by several percent with code layout, so
  compare variants on the same build and quote p99 from `run_emu.sh`; it is not silicon timing.
- With `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=1024` the WaveNet history (about 110 KiB) lands in PSRAM on the board; place it in
  internal RAM before judging real timing.
- FIR amp (`fir_amp.hpp`, `fir_amp_design.hpp`): input FIR -> tube stage (gain computer, saturation curve at 16x, or 8x in two bands
  when Clarity is on) -> output FIR (amp x cab), with EQ, compressor, pick and noise gate stages. A profile is three tables of 256
  gains (bin k at k x 86.13 Hz: `amp_input`, `amp_output`, optional `cab`), 21 knob positions 0..1 and three scalars; unknown keys
  and out-of-range values are rejected.
  - Knobs are live. A model that has knobs returns a `ModelControls` from `NeuralModel::controls()` (networks return nullptr):
    values in display units (Gain 0..10, Bass -5..5, Volume in dB), set from the control thread. For the FIR amp the control thread
    computes the complete settings (`FirAmp::Settings`; the output FIR is designed again only when a cab knob moved) and hands
    them over through `Handoff`; the audio thread takes the newest at the top of a block (`FirAmp::apply`: taps swapped, no
    allocation). The three gains glide over 10 ms (a design choice), a stage that switches on starts from a cleared state, and
    settings that arrive before the first sample are taken as they are. 20 knobs (`kKnobs` in `fir_amp.cpp`); `clean_gain` stays
    as the profile has it. Measured at 48 kHz: a knob turned while playing ends within -82 dB of a model loaded with that setting
    (identical samples for the EQ, the gate, DirectMix and the cab knobs), the largest step during a 12 dB Volume change is 0.8 of
    the wave's own.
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
  - `FirAmp::Fir::run` filters a group of four samples at once over a linear history (moved to its start every 256 samples): each
    tap is loaded once for four outputs, and even and odd taps go to two sums, so eight multiply-add chains run side by side.
    Measured on the ESP32-P4 silicon (throw-away probe, 592 taps): one running sum 7.05 cycles per tap (multiply-add latency;
    PSRAM or internal RAM made no difference), this kernel 1.97. Outputs differ from one running sum by rounding only (4e-7).
  - Samples are processed in groups of four (the envelopes look at the last sample of each group), so the output is 3 samples late
    at any block size (`FirAmp::kLatencySamples`); the rate conversion adds about one sample of delay per FIR at 48 kHz.
  - `tests/fixtures/guitar/fir_amp_*.json` are synthetic profiles (tables from formulas) and `golden_fir_amp_*.f32` hold the input
    then the output (float32, 44.1 kHz) of the double precision reference model for them. They are generated outside this
    repository, not by `guitar-fixture-gen`. Measured: -70 dB error against the reference at 44.1 kHz, harmonics of a steady note
    within 0.08 dB between 44.1 and 48 kHz.
  - Cost: 1093 multiply-accumulates per sample for the crunch fixture (the two FIR are 904 of them), host p50 7.4 us per 64-sample
    block. Measured on the ESP32-P4 board (rev v3.2, 400 MHz, `p4bench` presets `fir-crunch`, `fir-lead`, `fir-clean`, synthetic
    audio, no shield): p99 46-48% of a 64-frame block, mean 238-252k cycles, 0 blocks over budget; with one running sum per output it
    was 102-105%. `estimateCost` (ASSUMED) still says 32%: below what the board measures.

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
 count, files), opening where the loaded track is and listing again every 2 s; Loop and Record (elapsed time, red while recording) next
 to Play; Rename (keyboard dialog) and Delete (confirmation) on the loaded track when it is a recording. ui-sim edits a copy of the
 package, so recording works there.
- `libs/player`: `Mp3Stream` (minimp3 in `third_party/minimp3`, streams through `IFileSource::readRange`, ID3v2 skip, exact duration from a Xing/Info frame else a CBR
 estimate shown with "~"), `Resampler` (exact rational polyphase, 32 taps, int16, kernel registry `setResampleKernel`), `TrackPlayer` (decodes into a stereo int16 ring; the audio
 thread only reads it).
- The decoder runs on a control/service thread: the owner must call `NodeController::service()` (player and tuner; `servicePlayer()` alone still works) every few ms (the simulator does it per block; on the P4 it is
 `playerTaskMain` in `main.cpp`: its own task on core 0, priority 8, 5 ms period, 24 KiB stack, 17.5 KiB measured). If it is late the player counts an underrun and outputs silence.
 A read error mid-track ends the track.
- Seek: `Mp3Stream::seek` uses the Xing table, else bytes proportional to time (accurate to a few frames, worse for VBR without a table), restarts 2 frames earlier and drops them
 (bit reservoir). `TrackPlayer::seek` fades out, moves the same stream when the audio thread is silent, and fades in; the UI bar is a slider that sends the jump on release.
- The resampling filter bank is designed in float (the P4 has no double FPU): starting a 44.1 kHz track costs about 3M cycles (7 ms) instead of over a second in double.
- The track is a stereo local input (`domain::kTrackStreamId` = 50); the track level is its stream gain.
- `ui-sim --tap nav_player --tap track_row_0 --tap track_row_1 --wait 2000 --screenshot out.png` opens the `tracks` folder and plays its file headless.
- ESP32-P4 emulator (`run_emu.sh`, "Track player" phase), 400 MHz as modelled: decode about 2.7-3.3% of one core (scalar minimp3, no SIMD), 44.1 -> 48 kHz resampling
 1.3% with the PIE kernel (`platforms/esp32p4/main/resample_pie.cpp`, 6.2% portable) and about 0% at 48 kHz (bypass). The kernel must stay bit-exact:
 `platforms/esp32p4/probes/resample_pie/run.sh` must print 0 samples differ. Emulator numbers, not silicon timing.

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
- Cost: about 37 us per analysis on the host (Apple silicon, vectorized; 0.09% of one core at 23 analyses/s); silence skips the search. Not measured on the ESP32-P4: about 330k multiply-adds per analysis, ASSUMED 2-3 cycles each when scalar, so 5-6% of one 400 MHz core.
  On the P4 live mode starts the service task (`playerTaskMain`: `NodeController::service()`, core 0, priority 8, 5 ms), which runs the
  analysis; not measured there yet.

## Effect stages (pitch, delays, drive, reverbs)

- Chain order: trim, gate, 4 free stages (before the amp), amp, cab, EQ, 4 free stages (after the amp), output gain. A free stage is a type (`dsp::StageType`)
  with up to 24 parameters (`dsp::kMaxStageParams`), or an empty slot; the effects list shows the used slots plus an "Add effect" row per zone while the zone has room.
- `libs/dsp`: `StageEffect` (interface), `PitchEffect`, `DelayEffect` (kinds Single, Dual, TwoTap, Serial, Rhythm), `StageSlot` (the audio-thread owner of one slot: the control thread
  builds a new effect and hands it over through `Handoff`, the audio thread cross-fades old to new in 10 ms, parameters travel in atomics tagged with the type) and
  `stage_registry` (`makeStageEffect`, `estimateStageCost`). Adding a type = a `StageType` value, an effect class, a registry case and a row in the table below.
- Effect types, parameters and ranges live in `libs/guitar/effect_table.cpp` (`kStages`, with the preset key and the default of each parameter). The table also
  builds the row layout (`effectLayout`) that device state, commands and the Effects screen index.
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
  - Measured (host, 48 kHz, 64-frame blocks, `test_stages`): a pure tone lands within 0.017 cent with -67 to -120 dB elsewhere, also at -70 dBFS; a steady E2+B2
    fifth has -55.0 to -57.8 dB outside its partials (1.2 % + 3 Hz bands) and a six-string E major -35.8 to -39.5 dB, from an octave down to an octave up; a note
    after a pause comes out after 0.4 to 2.1 ms whatever the length of the pause, a hard attack over a ringing note after 0.7 to 8.6 ms; a ringing note is one
    period plus 0.1 to 0.2 ms late at every interval (E2 12.2 to 12.3 ms, G3 5.2 to 5.3 ms). The tracker is within 1.1 samples of the period, has the note 21 ms
    after a pick attack over a ringing one and 8 to 16 ms after a 20 ms slur. The dry path has no latency.
  - Limits: a chord is one common period late (24 ms for E2+B2) and its notes are pulled towards that period (a few cents, by construction of a period-long
    jump, not measured note by note); an attack less than about 12 dB above what rings is played by both heads, one period apart; the search covers periods
    up to 27.5 ms (chords with a longer common period were not measured). Until the tracker has a new note (after a slur, or the first 20 ms after an attack) the
    jumps still use the period of the note before: in the 50 ms after a slur the energy outside the new note's partials is up to 3.3 dB above what a search at
    every jump gave, and the same from then on (throw-away measurement, not in the tests).
  - Cost on the host (Apple silicon, one voice on 10 s of recorded DI guitar at 44.1 kHz, 1451 us blocks, throw-away harness): median 1.9 to 2.1 us, p99 3.1 to
    4.0 us, worst 13 to 20 us; with a search at every jump it was median 0.5 us, p99 25 to 32 us, worst 49 to 126 us. At 48 kHz a voice holds a 4096-sample
    delay line and two match windows (20 KB), the tracker 5 KB.
  - ESP32-P4 emulator (400 MHz as modelled, 533k cycles per 64-frame block, about one cycle per instruction: not silicon timing; a throw-away harness, not
    `run_emu.sh`; 0.5 s decaying E2, G3, A5 and E2+B2): the stage with one voice takes 10.1 to 11.6% of the block on average and 15.4% at worst; with two voices
    12.5 to 16.2% on average, p99 15.6 to 23.1%, 23.1% at worst once it runs and 28.5% in its very first block (both voices jump twice into the empty line). On
    their own: the tracker 6.5% on E2, 4.2% on G3, 2.3% on A5 on average (a measurement ends early on a short period) and 7.2% at worst; a voice 2.1% at
    unison and 2.9% an octave up between jumps; a jump about 4.7%. With a search of every period at every jump the same emulator gave 11.8% without a jump
    and 111% with one. What it took: the search spread over blocks and shared, windows
    copied out of the ring before the dot products (12 cycles per term in the ring, 3.75 on a plain array with four running sums), and no 64-bit to float
    conversion nor division per sample in the read (531 to 196 cycles per sample at unison). Not measured on silicon; the stages are not in the P4 build yet.
- Pitch sequencer (`PitchSequencerEffect`, `StageType::PitchSequencer`, key `pitch_sequencer`, category Pitch, model "Sequencer"; ported from the motp project): one
  `PitchShifter` voice with its own tracker whose interval steps through up to 16 steps (`step_1`..`step_16`, -24..24 semitones), `steps` of them used, each step
  one note `division` long (0 = 1/4, 1/8, 1/8T, 1/16, 1/16T, 5 = 1/32) at `tempo` BPM; the interval glides linearly to the next step over `glide_ms` (the whole
  jump, as in motp), unison steps play the dry signal (no comb filter) and `mix` crossfades dry and shifted. The node has no clock: the pattern runs free from
  the moment the stage starts (no host tempo or transport, also in the plugin). The default pattern is motp's (Map of the Problematique octaves, 16ths).
  `EffectParamInfo::labels` names choice values (Division shows 1/16) and `guitar::stageSteps` marks the list of steps: the effect page shows the used steps
  only, with Add step / Remove step (`UiPresenter::addStep`). Measured (host, `test_stages`): steps land on the tempo at any block size, unison (when mixed)
  and mix 0 are transparent to 1e-5, no allocation. Clicks: the shifter's input low-pass followed the ratio and rang at every step change (heard a few ms
  later through the delay line); the sequencer now sets it once for its highest step (`PitchShifter::setFilterFloor`), and fully wet it keeps the shifted
  signal on unison steps instead of switching to the dry one. On a sustained E3 through the Map of the Problematique pattern at 124 BPM the largest
  second difference fell from 0.22 to 0.0027 (a clean tone: 0.00037; the test bounds it at 0.006). Missing octaves: a fade sized for the step before
  (at unison the head does not move, so it lasts 100 ms) kept the head from jumping and it ran into the write head, playing the note unshifted; each
  step now restarts the head next to the write head with the shortest fade (`PitchShifter::restart`). On a recorded DI (drop C, 30 s, 247 played
  steps) the steps heard at another interval than their own fell from 22 to 6 (the 6 are pick attacks inside a step, which the spectral check cannot
  tell), and the worst delay of a -12 step from 54 to 17 ms; `test_stages` checks every octave step of the pattern on a sustained 66 Hz note. Not measured on the ESP32-P4 (one pitch voice: see the pitch figures).
- Delays (`DelayEffect`, five kinds, one shared character block): Single (one tap), Dual (two lines with cross feedback and a balance), TwoTap (two taps of one line),
  Serial TwoTap (two taps, then a second line fed by the first tap) and Rhythm (four taps with their own ratios and volumes). Parameter names and grouping follow common multi-effect practice; the sound is our own model.
  Every kind ends with the same 11 parameters: low cut, high cut (Hz, on everything written to a line, so the first echo is shaped like the repeats), modulation (slow wobble, up to 3 ms),
  flutter and flutter rate (fast, up to 0.6 ms), grit (saturation, linear for small signals), ducking (echoes lowered while the input is loud), swell (the input rises
  over up to 800 ms after a pause), reverse (blend of a backwards-read echo: two windowed heads, window = delay time capped at 0.6 s), infinity (feedback 100%) and freeze (input off,
  loop held, cuts bypassed). Mix is additive: the dry signal is always unity. Times 20..1000 ms, feedback up to 95%, ratios 25..100% of the time, smoothed over 30 ms (a change bends the echoes).
  A line is 1.25 s of float (about 235 KiB, two lines for Dual and Serial: PSRAM on the board). Analog or tape character is a setting of the cuts, flutter and grit, not a type.
  Not built: tempo sync (the node has no clock), stereo spread and panorama (mono chain), Chorus, Crystal, Quad and Legacy delays, anything with pitch or chromatic voices.
  Measured (host, Apple silicon, 64-frame blocks): about 0.7-0.8 us mean per block plain and 1.0-1.3 us with modulation, flutter, grit, ducking and reverse on, p99 under 1.4 us per 1333 us block.
  On the board 5.4 to 7.8% of a block (see the table of stage costs); `estimateStageCost` is ASSUMED. Per-block cost does not depend on the delay time.
- Fuzz Factory (`FuzzFactoryEffect`, `StageType::FuzzFactory`, key `fuzz_factory`): a transient circuit simulation of the ZVex pedal, vendored from the separate fuzz-factory project
  (`cpp/fuzzcore` at commit b8efb76, in `libs/dsp/src/fuzz_factory/`; the only local change is `EngineT::recover()`, so a diverged circuit restarts on the audio thread without allocating).
  3 transistors (2N3904 + two AC128 germanium), 17 nodes, port-reduced Newton solver in single precision at 2x oversampling, knob laws and parts fitted on the real pedal by that project.
  Parameters: Volume, Gate, Comp, Drive, Stab (the five knobs, 0..10; defaults 6/0/5/5/3.7 are those of the fuzz-factory `Knobs` except Volume, which is 0 there (silent) and 6 here),
  then Input and Output levels in dB (the circuit sees 4 V for a digital full scale of 1.0; the output volts are scaled by Output, default -12 dB as in the fuzz-factory app: ASSUMED, set by ear in that project).
  Knobs glide in the engine (30 ms); the level changes ramp over the block. Not modelled: temperature and battery voltage (fixed at 25 C and 9 V), a stereo pedal chain.
  The pedal gates and self-oscillates by design (Gate, Stab): a silent input can sound.
  Measured (host, Apple silicon, 64-frame blocks, `FuzzFactoryEffect` alone, 220 Hz tone at 0.02 to 0.4, all drive and stab settings tried): mean 33-46 us per 1333 us block (about 2.6%), worst 154 us (11.5%), no solver failure.
  ESP32-P4 emulator figures come from the fuzz-factory project, not from this repository (400 MHz as modelled, about one cycle per instruction: not silicon timing): 95 to 114 % of a block on average
  and 185 % worst for the committed solver, so the stage does NOT fit one core of the P4 yet and `estimateCost` (ASSUMED 9000 cycles per sample) says so; its uncommitted "light" solver mode was not taken.
  Not run on the P4 firmware or the board. About 31 KB of state.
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
  - Measured (host, 48 kHz, `test_stages`): the decay within 4% from 0.5 to 8 s, 17 s for 20 s; nothing before the pre-delay; mix 0 transparent; no
    allocation. Cost on the host (Apple silicon, 64-frame stereo blocks, throw-away harness): Reverb mean 1.8 us, Ambience 2.4 us per 1333 us block.
    State 125 KB (Reverb) and 90 KB (Ambience). Not built: freeze, plate or shimmer models.
  - The loop runs in chunks of up to 64 samples (`processChunk`): input and early reflections sample by sample (the pre-delay may be
    shorter than a chunk), each allpass over the chunk, then the eight lines side by side one sample at a time in local variables.
    Every line and allpass is longer than a chunk, so a chunk reads them before writing them; the output is identical to the
    sample-by-sample version, sample for sample (throw-away comparison at blocks of 1 to 128, mono, stereo, in place). On the P4
    (an in-order core: a dependent float result waits 4 to 7 cycles, a taken branch about 5) the lines side by side give the
    FPU independent work: board probe, warm cache, 1,337 -> 830 cycles per sample (16.0% -> 10.0% of a 64-frame block); the
    same chunks with one line at a time gave 1,107.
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
  - Measured (host, 48 kHz, `test_stages`): at 0.95 fC an echo arrives more than 20 ms after its lows; the echo period follows Size within 8%; the
    low-band decay within 25%; noise at full mix comes out within 2 dB of the input on each side from 0.5 to 6 s; L/R correlation 0.06; mix 0 transparent;
    no allocation. The spectrogram of the impulse response (throw-away harness) has the shape of the paper's figure 9(b). A one-channel output is the mean
    of the two springs, about 3 dB under one side. Known: the crossover leaves the small notch at fC/2 that the paper describes.
  - Cost: host (Apple silicon, 64-frame stereo blocks, throw-away harness) mean 5.2 us, p99 6.6 us per 1333 us block, about three times the Reverb.
    ESP32-P4: 17.8% of a block measured (see the table below); `estimateCost` (ASSUMED) gives about 220 multiply-adds per sample, 6% by the cost model. The three
    full-rate order 8 low-passes (60) and the Chf chain (48) are the largest parts. State about 20 KB.
- Stereo chain: `StageEffect::stereoOutput` marks an effect whose first two output channels differ (the three reverbs only). `GuitarChain` runs the fixed stages
  (trim, gate, amp, cab, EQ) on the first channel alone; the stages get two channels, and `StageSlot::setStereoInput` / `stereoOutput` tell whether they
  differ. A mono effect after a stereo one hears their mean (`StageSlot` writes it into the first channel and copies the effect's output to the others),
  and so does a fixed stage, so a delay after the reverb folds it back to mono (stereo delays are not built). The output gain runs on two channels while
  they differ. The node's guitar input has two channels fed from one capture channel (`LocalInputMap::captureChannels`); the stream sent to the room
  is stereo in every mode (`SendStreamConfig::channels` 0: the input's), so a stereo effect or a track on the card reaches
  the room as it is heard here. It was mono in Guitar, and a device room's slots were mono too: AoO's sink keeps the
  channels it has and drops the others without a word, so a song played into the line input of Audio mode lost its right
  side at the receiver (a band's second guitar, panned right, was gone). A slot now has two channels and a mono stream
  (an older node, a one-channel line input) is copied to both (`AooSession`, from AoO's format event), so it sits in the
  middle (`test_aoo_session`). The cost: twice the PCM on the wire, about 2.3 Mbit/s of audio per stream at 24 bits
  (plus about 0.4 of headers), and twice each slot's jitter buffer memory; the packet count does not change.
- Preset file: `"stages": {"pre": [...], "post": [...]}`, each stage `{"type", "enabled", "params": {key: value}}` (at most 4 per zone, unknown keys and out-of-range values rejected);
  absent keys take the type's defaults. The older `whammy` and `processors.whammy` keys are gone.
- Commands: `SetEffectType(row, type id)` puts a type on an empty slot, replaces the type of a used slot (defaults restored) or removes the stage (empty id);
  `MoveEffect(row, ±1)` moves a stage one place (`guitar::moveStage`: within its zone, across the amp at the edge when the other zone has room). The rows
  then change; `EffectState::zone` / `position` let a surface follow a stage. Types belong to a category (`guitar::stageCategories`: Drive, Delay, Pitch (Pitch and Sequencer), Reverb (Reverb, Ambience and Spring);
  `EffectTypeInfo::category`, `categoryName`, `model`) and the controller lists them grouped by category; `stageMainParams` gives the controls a page shows
  first (a delay's own, the Fuzz Factory's five knobs).
- On the ESP32-P4 board (silicon, synthetic 220 Hz input, 384 blocks, i.e. about 4 of the 16 steps): the pitch sequencer alone on
  the chain 23.0% p99 of a 64-frame block (the bare chain 8.7%), so about 10% on average and 15% at p99 for the stage; a
  user's "Map of the Problematique" preset (sequencer + a FIR amp profile from a Kemper + gate) 63.5% p99 from flash and 62.9%
  from the SD card, 0 blocks over budget; sequencer + FIR crunch + a convolution cab 73.5%; sequencer + NAM Lite + cab 133%
  (does not fit). Not measured on a real guitar signal (pick attacks make the shifter jump, which costs more) nor over a whole
  pattern. The Fuzz Factory is left out of the P4 firmware (`JAMZERO_FUZZ_FACTORY` OFF in its CMake; `dsp::stageTypeBuilt`):
  it takes 95 to 114% of a core there, and preparing it needs a deep stack (`CircuitT::dc_point()` puts about 20 KB on it:
  `Static` 2.9 KB, a `LinT<double>` 8.8 KB, the matrices of `build_base`), which overflowed the control task. Without the
  option the type is in no list, `describe` or command, and a preset naming it is refused at load. Known, not fixed:
  `recover()` runs the same `dc_point()` on the audio thread (12 KB stack on the P4), so the stage would need that state
  preallocated before it could run there.
- Cost of each stage on the board (rev v3.2, code from PSRAM, after the Marshall 1959 FIR profile, the guitar at rest, the time of
  its slot in the chain, % of a 64-frame block): pitch 6.7, sequencer 6.3, single delay 5.4, dual 7.7, TwoTap 6.1, serial 7.8,
  rhythm 7.5, reverb 11.7, ambience 18.5, spring 17.8. The pitch stages cost more while notes are played (a jump per period).
- Stage guard: `ControllerSettings::audioLoad` (the audio thread's load, a fraction of a block smoothed over about 0.5 s) and
  `stageLoad` (the cost of a type on this platform) make `SetEffectType` and switching a bypassed stage on answer `Overloaded`
  ("Not enough processing power for ..." on the screen, `overloaded` 1005 in the protocol) when the load plus the stage's cost,
  less the one it replaces, would pass `loadLimit` (0.80, ASSUMED: at a 74% mean the board had 1 to 2 blocks over per 5 s). The
  stages accepted in the last 2 s count until the smoothed load shows them. The P4 sets both (`stageLoad` in `main.cpp`: the
  table above, rounded up, the pitch stages at 15-16% from the emulator and the sequencer's board figure with a signal); the
  desktop and the plugin leave the guard off. Checked on the board: Marshall + Reverb + TwoTap at 68.8%, an Ambience refused,
  a single delay accepted (74.3% expected, 74.4% measured). Not guarded: a preset whose stages do not fit (selected as saved),
  a model or cab change (`SetModel`, `SetCabinet`).
- Not built: modulation, an expression pedal, other circuit models than the Fuzz Factory.

## Editing and saving presets

- The effects of the guitar chain are described once in `libs/guitar/effect_table.hpp` (id, name, switch, parameters with min/max/step);
 `DeviceState::effects`, the effect commands and the Effects screen are driven by it. New effect types (each with its own
 parameters) are added to the table, not to the command enum (see Effect stages).
- Commands: `SetEffectEnabled`, `SetEffectParam`, `SetEffectType` (applied to the running chain by `NodeController`), `SavePreset` (overwrite) and `ClonePreset`
 (new preset, empty name = next numbered name). `DeviceState::presetModified` marks unsaved edits; selecting a preset again reverts, a mode
 change drops them.
- Files: `config/authoring.hpp` serializes a preset, adds it to `config.json` and writes through `IFileSource::write` (temp file + rename on
 `DirectoryFileSource`). The preset file is written before `config.json`, so an interrupted save leaves a file that the next load finds in the
 presets folder (see below).
 A read-only source (the emulator mount) refuses saves; `DeviceState::presetsWritable` tells the UI.
- The Effects screen is the chain in two lines of coloured blocks (colour = category; Gate, Amp, Cab, EQ, Input and Output are fixed blocks;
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
  `gate.threshold`, `gate.release`, `eq.low`, `eq.mid`, `eq.high`, `output.level`). A free stage's place moves when stages are
  moved: a client that must not follow moves (a MIDI mapping) also accepts `stage:<type>` (the first stage of that type).
- Methods (v1), one per existing command, plus reading: `describe` (modes, limits, effect types and every parameter with its key,
  name, unit, min, max, step, labels and default), `state.get` (the device state with the identifiers above, and its revision),
  `subscribe` {`topics`: `state`, `health`, `tuner`, `player`}, `mode.set`, `preset.select`, `room.select`, `volume.set`,
  `mute.set`, `gain.set`, `stream.set`, `effect.enable`, `param.set`, `effect.set_type`, `effect.move`, `preset.save`,
  `preset.clone`, `model.set`, `cabinet.set`, `library.rescan`, `track.play`, `track.stop`, `track.seek`, `track.loop` {`loop`}, `record.start`, `record.stop`, `track.rename` {`id`,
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
  `"control": {"port", "password"}` (port 0 = no server). `platforms/desktop` (`jamzero::desktop_control`, POSIX only):
  `ControlServer` (one thread, `poll` every 20 ms, 4 clients, a fifth or a refused address is closed at once, a client
  more than 4 MiB behind or past its 64 KiB line is dropped, a closing one gets 2 s to flush) and `RemoteBackend`, a
  `ui::IUiBackend` over TCP: handshake (hello, auth, describe, state.get, subscribe), state from the notifications, a
  command waits for its answer (15 s), sliders (param, volume, gain, stream gain) are shown at once and everything else
  reads the state again; a lost node is retried every second, the last state stays, commands fail meanwhile. `jamzero`
  starts the server on the node (`--control-port`, else the package's port; a failure leaves the node playing) and
  `jamzero --remote host[:port] [--password p]` is the window alone driving that node. `test_remote_control` (loopback):
  the remote state equals the node's field by field, commands both ways, password, client and line limits, the node
  going away and coming back. Checked by hand: a headless `jamzero` queried from a Python client, and the remote window
  on it. Not built: Windows sockets.
- Built (step 4): the server is `control/tcp_server.hpp` (BSD sockets: POSIX or lwIP; the desktop and the P4 build the same
  file). The P4 (`esp_control.cpp`, live mode only) serves the protocol on the console UART, i.e. the board's USB cable
  (a WCH CH343 bridge on UART0; the console runs at 921600 baud from `sdkconfig.defaults`, the ROM's own lines stay at
  115200), as a local client, with its log lines in between (a client keeps the lines starting with `{` and shows the
  rest); and on TCP once Ethernet is up (`control.port`). Both on core 0, priority 4, 16 KB stacks. `jamzero --remote
  /dev/cu.usbmodem...` drives a board on its cable and prints its log (`node| ...`). Opening the port without touching
  DTR/RTS does not reset the board (pyserial's dtr/rts settings did). The port is opened exclusively (`TIOCEXCL`):
  macOS lets several programs open it, and two readers (a second window, a monitor, a flash) stole each other's bytes, so
  the board's replies went missing ("no answer from the node") while its log lines still showed. A flash that fails half
  way leaves the board in download mode: silent and deaf until the next flash. Measured on the board (Jam, Marshall 1959 FIR
  profile, no Ethernet): the window shows the board's state and health; a full state is 5.6 KB; audio 47.8% mean, 49.3%
  worst, 0 blocks over budget while connected. Commands run on the control task (see P4 threads).
  Live mode starts the audio before the network, which comes up in a task of its own (`net-up`, core 0, priority 3): measured
  on the board without a cable, the sound and the status lines start 3 s after reset (the network search used to hold them
  for 60 s). The serial thread writes each JSON line in one `uart_write_bytes` call (the driver holds the UART for the
  whole line), so a log line of another task cannot cut a long reply (a 15 KB `describe` takes 0.16 s at 921600 baud). Not measured: TCP on the board, the cost of a notification burst on the
  audio, the stack high water of the two control threads.
- Plan: (1) `libs/control` (model, identifiers, describe) with host tests: done; (2) the JSON-RPC encoding and dispatch,
  with malformed, oversized, unauthorized and unknown-method tests: done; (3) a remote `ui::IUiBackend` for the desktop app, tested against a
  simulated node over a loopback socket: done; (4) the server in the P4 firmware: done (serial and TCP). Later, on the same protocol: the web page, the MIDI
  bridge, the MCP adapter, the pedal's LVGL screen as a local client, discovery (the room announce carrying the control port;
  v1 takes an address).

## Library and preset folders

- The package folders `models/` (`.nam`, `.json`), `impulses/` (`.wav`) and `presets/` (`.json`) are listed with their subfolders (up to 4 levels,
  `config/library.hpp`, `IFileSource::listFolders`; hidden files are left out). `LoadedPackage::models` / `cabinets` and `DeviceState::models` /
  `cabinets` hold them (at most `limits.maxLibraryFiles` = 256 each); `DeviceState::modelPath` / `cabinetPath` are the files of the edited preset.
- Presets: the ones `config.json` lists come first (validated with a dry run at load, as before), then `presets/**.json` it does not list
  (`PresetRef::discovered`, `folder`). Found presets are only parsed at load: a broken model shows when the preset is chosen (`SelectPreset` fails,
  the sound stays). A found file that does not parse, or whose id is taken, is skipped with a warning. `maxPresets` is 128.
- Commands: `SetModel(path)` and `SetCabinet(path)` put a library file (or none: empty path) in the edited preset (prepared on the control thread,
  installed like a preset; the amp knobs take the new model's values; a broken file is `Failed` and nothing changes); `RescanLibrary` lists the
  folders again (new files appear, found presets whose file is gone leave the list, except the active one). `NodeController::working_` is the edited
  document (model, cabinet, knob count); the other edits live in the effect rows. Overwrite and Clone save the chosen files; Clone writes into the
  folder of the preset it was made from.
- UI: the Presets screen shows one folder (Back, subfolders with their preset count, presets with their number in the whole list) and opens where
  the active preset is. The Amp and Cabinet cards of the Effects screen show their file and a Change button that opens `Screen::Library` (no tab:
  Back, subfolders, None at the root, files; choosing one applies it and returns to Effects). Both screens send `RescanLibrary` when they open and
  every 2 s while shown. `IUiBackend::canOpenFolders` / `openFolder` (desktop node and ui-sim: `desktop::openInFileBrowser`, Finder / Explorer /
  xdg-open, no shell) show the "Open folder" button: drop files into the folder and they appear. The device has no such button.
- Package paths accept ASCII letters, digits, space and `._-/()[]+,'&#!~@=` (model file names); nothing beyond ASCII yet.
- Limits: a found preset's model and IR are not checked before it is chosen, and it is not counted in the memory estimate of the package; files
  are not watched (the screens poll); dropping files into the folders of the card while the P4 runs is not a use case (no screen button there).

## Build and test

Every native build lives under `build/<preset>` (git-ignored), configured by `CMakePresets.json`; the presets are `host` (Release), `asan` (Debug, sanitizers, warnings as errors)
and `eigen` (RTNeural Eigen backend, no UI):

```sh
cmake --preset host && cmake --build --preset host && ctest --preset host
```

Sanitizers (run over new tests before committing): `cmake --preset asan && cmake --build --preset asan && ctest --preset asan`.

Scenario simulator: `build/host/apps/node_sim/jamzero-sim <scenario.json>` (examples in `tests/scenarios/`).

UI simulator, run from the repository root:

```sh
build/host/apps/ui_sim/ui-sim                      # 640x480 window, touch = mouse, S saves a screenshot
build/host/apps/ui_sim/ui-sim --tap nav_presets --tap preset_row_1 --screenshot out.png   # headless
```

`ui-sim` drives a packaged node through the real `NodeController`, so effects, Save and Clone work. It edits a temporary copy of the package
folders (`--edit-in-place` writes the fixtures).

Real audio in `ui-sim` (window mode only, miniaudio duplex device like `jamzero`): `--audio` plays the node on the speakers (input = the scenario capture, or `--input-wav f.wav`),
`--audio-in` also takes a live capture device (device names match by substring); `--audio-list`, `--audio-out-device`, `--audio-in-device`, `--audio-in-channel`, `--audio-buffer`,
`--audio-margin` tune it. The other simulated nodes are silent unless `--audio-peers` (otherwise the bass peer's 110 Hz sine is heard through AoO).
- `sim::LivePump` (`apps/node_sim`) runs one node from the device output callback: it advances the simulation by exactly the blocks the callback
  needs, so the node adds about one block (1.33 ms); `desktop::LiveInput` (device thread -> audio thread ring, silence while priming or starved, oldest
  frames dropped when the device runs ahead) and `desktop::LiveOutput` are window-free and unit-tested. The card player is serviced by its own thread.
- The scheduler and `SimNetwork` are mutex-protected so the UI thread can submit commands while the audio callback runs the simulation.
- One duplex callback pushes the capture and renders the output (`apps/ui_sim/src/sim_audio.cpp`), so there is a single clock; miniaudio asks CoreAudio for the
  64-frame buffer itself (an earlier SDL2 audio path left macOS at 512 frames).
- The startup text and the end summary report buffers, callback time, underruns and drops; a `levels:` line every 2 s shows input and output peaks.
  Round-trip numbers there are computed from buffer sizes (ASSUMED); converter and driver latency are not measured. Virtual drivers such as BlackHole
  have unrealistic capture timing and say nothing about hardware.


CI and releases: `.github/workflows/ci.yml` (macOS host and asan suites, ESP32-P4 firmware build in `espressif/idf:v6.1`) on every push to
`main` and pull request; `.github/workflows/release.yml` on a `v*` tag that must equal `project(jamzero VERSION ...)`: tests, the
`release` preset (universal arm64 + x86_64, macOS 12+, no tests), `tools/package_macos.sh` (app, CLAP, VST3, AU and INSTALL.txt in one zip;
signed and notarized only when the repository secrets exist), then a GitHub release. On macOS the standalone is `JamZero.app` (Info.plist
with the microphone text in `apps/desktop/macos/`, audio-input entitlement for the hardened runtime); the plugin's version comes from
`PROJECT_VERSION`. Not verified: a run on GitHub (the repository has no remote yet), signing (no certificate), the Intel slice (built,
not run: no Rosetta on the development Mac).
## Desktop standalone node (macOS first)

- `build/host/apps/desktop/JamZero.app/Contents/MacOS/JamZero --package tests/fixtures/packages/guitarist` (or without `--package`: the user package, see Plugin) runs a real node: miniaudio duplex device (callback = audio thread), a
  `network::UdpSocket` thread with a real monotonic clock, a service thread (player decoder, retired objects) and the LVGL window (or `--headless`).
  Options: `--control-port`, `--remote host[:port]` and `--password` (see Control protocol), `--list-devices`, `--input-device`, `--output-device` (substring), `--input-channel`, `--input-channels`, `--no-input`, `--no-audio`, `--buffer`,
  `--device-rate` (default: the device's own rate), `--margin`, `--port`, `--settings`, `--portrait`, `--light`, `--scale`, `--exit-after-ms`. Settings default to `~/.config/jamzero/<package>.settings`.
- `platforms/desktop`: `DuplexAudio` (miniaudio, vendored in `third_party/miniaudio`), `DuplexBridge` (device callback of any size -> node blocks, unit-tested),
  `DesktopNode` (threads and wiring), `RateAdapter` (device rate <-> node rate, below), `runWindow` (window loop shared with `ui-sim`). `apps/desktop/desktop_backend` is its `ui::IUiBackend`.
- Tests: `test_duplex_bridge`, `test_desktop_node` (two nodes over loopback UDP with a fake device thread; guitar -> bass audio, 0 starved frames).
- Audio devices: Settings has an "Audio devices" button (`IUiBackend::canSelectAudioDevices`, only `DesktopBackend` with a device) that opens
  `Screen::Audio` (no tab): Output and Input lists (System default, each device; No input), the input channel (- / +) of a multichannel input.
  A choice applies at once through `desktop::AudioSession::select` (old device stopped and closed, new one opened at its own rate, rings reset;
  a device that cannot be opened brings the previous one back) and is saved to `~/.config/jamzero/audio-devices.settings` (`--audio-settings`);
  the next launch opens it, the device options of the command line win over it, and a saved device that is gone falls back to the system defaults.
  Devices are listed when the screen opens (reopen it after plugging a card in). Checked on a MacBook: speakers -> BlackHole -> speakers and a
  missing device, 0 frames starved. Not wired in `ui-sim` (its `--audio-*` options stay).
- The Windows port is not started (Winsock in `udp_socket.hpp`, MSVC, WASAPI, CI) and nothing Windows is verified.
- Measured on macOS with BlackHole (virtual, so timing says nothing about hardware): 64-frame buffers, callback mean 13-23 us, worst 43-64 us. The latency
  printed at startup is computed from buffer sizes (ASSUMED).
- Sample rate: the node always runs at the package rate (48 kHz: the rate the models, IRs and measurements use). The device opens at its own rate
  and `RateAdapter` converts both directions with `dsp::RateConverter` (exact rational polyphase, Kaiser-windowed sinc, float, linear phase; any pair of
  8-384 kHz rates whose reduced ratio has at most 1024 phases). Measured on the host for 44.1/48/88.2/96/176.4/192 kHz in every direction: tone SNR
  79-94 dB, flat within 0.03 dB up to 18 kHz, images and aliases above the lower Nyquist under -60 dB, about 0.5 ms per direction (0.25 ms between the
  high rates), 0.03-0.13% of one Apple-silicon core per direction. The adapter adds a 4-frame FIFO (rounding of the two converters); `jamzero`
  prints the computed round trip (1.19 ms at 44.1 kHz). Measured on the MacBook Pro speakers (44.1 kHz): 0 frames starved, callback mean 18-26 us.
  `ui-sim --audio` still asks miniaudio for 48 kHz (its resampler converts if the device differs).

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
- Package: `~/Library/Application Support/JamZero` (Windows: `%APPDATA%\JamZero`, Linux: `~/.local/share/jamzero`), created on first use with one plain preset (`desktop::ensureUserPackage`), or
  the folder in `JAMZERO_PLUGIN_PACKAGE`. `jamzero` without `--package` uses the same folder, so a preset saved in one is found by the other.
  The plugin does not write the standalone's settings file. Not ~/Documents: macOS (TCC) denies it to `AUHostingService`, the sandboxed process
  GarageBand and Logic load Audio Units in, which then had no package and no editor (seen in the system log as a `System Policy ... deny
  file-read-data` on config.json). Plugin errors go to the system log (`log show --predicate 'subsystem == "org.jamzero.jamzero"'`).
- Editor: the LVGL UI in a Pugl child view (`desktop::EmbeddedView`, OpenGL; Cocoa on macOS, Win32 on Windows), 640 x 480 logical, resizable
  with the panel's aspect ratio (the panel is drawn at 640 x 480 and scaled). Several `UiView`s now share LVGL (one display and pointer each,
  `UiConfig::realTimeClock` for the editors; the LVGL pool is 4 MiB when the plugin is built). Pugl's Objective-C classes carry a JamZero prefix.
- Tests: `test_plugin` drives the CLAP in-process (latency at three rates and odd buffer sizes, state round trip, several instances and editors,
  unsupported rate). Checked on macOS: `auval -v aufx JzGt JmZr` succeeds; Steinberg's VST3 validator (built from the SDK's hosting examples)
  passes 47/47; the editor shows and resizes inside a throw-away Cocoa CLAP host. Not checked: clap-validator, a real DAW session, Windows (the
  Win32 code paths compile nowhere yet), code signing and notarization.

## UI

- Data flow: device snapshot -> `UiPresenter` -> `ViewModel` -> LVGL view; touch -> intent -> `UiPresenter` -> `ControlCommand` -> `IUiBackend`.
  The UI never calls the audio, RTNeural or AoO code, and never runs in the audio path.
- Add behavior in the presenter (unit-testable, `tests/unit/test_ui_presenter.cpp`); the LVGL view only draws the view model.
- LVGL callbacks only queue intents; the presenter is called after LVGL returns, so widgets can be rebuilt safely.
- Screenshot tests compare against `tests/fixtures/ui/*.png`. After an intended visual change, regenerate with
  `JAMZERO_UPDATE_GOLDEN=1 build/host/tests/integration/test_ui_screens` and look at the images before committing them.
- The default display is the 480x640 DSI panel in landscape (640x480); portrait is `UiConfig` width/height swapped.
- Modes without a guitar chain (Audio, Monitor) swap the Presets tab for Mix (per-stream level and mute; `ViewModel::guitarChain`).
- A node's deadline misses (`AudioNode::deadlineMisses`, the cost distribution) time the processing only, from the end of
  the capture read to the start of the output write: on the board those wait for the I2S DMA, and a read that waited a
  little longer counted as a late block (1 to 2 every 10 s while playing, none in the live log, which already left the
  waits out).
- The home screen's audio indicator shows the late blocks of the last 10 s (`UiPresenter::recentMisses`: samples of the
  node's total every 500 ms), not the total since the node started: the first blocks after a start or a preset change are
  late on the P4 (cold caches) and used to stay on screen for good; those from before the screen opened are not shown.
  The count moves only when a 500 ms sample is taken: it used to follow the live total, so an overloaded node (NAM Lite
  + cab, every block late) changed the text at every frame and the P4 redrew 35-45 times per second, which through the
  shared L2 cache doubled the audio core's costs (NAM 74 -> 113%, cab 14 -> 27% of a block; whole block about 101% without
  the UI task, 159% with it). Now 2-4 redraws per second there and 109%. The panel's own refresh costs nothing measurable.
  The network indicator counts dropped blocks over the same 10 s window (`UiPresenter::RecentCount`).
- No header bar: the screens use the whole height above the tabs; the connection shows on Home (network card) and Rooms, the
  mode in Settings.
- The Rooms screen: Create room and Join with code (a keyboard dialog) and Leave, the active room's code in large type with
  Rename and Forget (device rooms only), the members heard (present slots, `StreamState::remote`) with a local Mute, then the
  known rooms (a tap joins one; a named room shows its code). A node that cannot make rooms (`DeviceState::roomsEditable`
  false: the plugin, no network) hides the actions. Settings has the player name (a keyboard dialog) and, on a device whose
  screen can be turned (`DeviceState::screenTurnable`: `ControllerSettings::onScreenTurned` set, the P4 in live mode), the
  Screen card (a tap turns it by 180 degrees or back).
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
- Audio path latency (`probes/loopback_latency`: a cable from the shield's output to its input, the input copied to the
  output and an impulse every second; the echo's distance in samples is the whole path: output DMA queue, DAC, cable, ADC,
  input DMA; no processing): with 4 DMA buffers of 64 frames 278.3 samples (5.80 ms), 3: 215.3 (4.49 ms), 2: 151.2
  (3.15 ms), identical over 8 impulses; line and instrument inputs within 1.2 samples. Each output buffer is one block;
  the rest is one block in, one block out and about 23 samples (0.48 ms) of codec filters and analog path. `EspI2sPort`
  now uses 2 (`setDmaBuffers`), with `auto_clear` (a late block plays silence, not the previous block again) and a count
  of those (`I2sStats::txUnderruns`, "tx underruns" in the live log). The margin is about one block: checked on the board
  in live mode cycling every preset 20 s each (after the UI redraw fix and the planar NAM kernel): 0 tx underruns while
  playing NAM Lite + cab (62% mean), NAM Lite amp (47%), FIR (46-49%), LSTM 12 (61-72%) and LSTM 8 (49%), blocks up to
  143% included; a change to a NAM preset underruns 4 blocks once (the first block after it takes up to 270-320%), and
  the switch from LSTM 16 to NAM Lite + cab 65-71 (with LSTM 16's own). Those first blocks now fall in a silence: the
  amp holds its output at zero for 10 ms between the old model's fade-out and the new one's fade-in, the new model running
  (`NeuralAmp::setHoldMs`), and `NodeHost` does the same between two instances (a mode change; `holdFrames`, 480). A late
  block in that silence plays silence; heard during the fade-in it clicked. Not listened to on the board yet. LSTM 16 + cab (95% mean) does not fit: 10-20
  underruns per 5 s (not guarded: see Stage guard).
  The local monitoring latency is that round trip plus the chain's own (FIR amp 3 samples, pitch stages about a period);
  not measured through the whole firmware yet.
- Live I2S audio is behind `CONFIG_JAMZERO_REAL_I2S` (default off). First run on the board (shield fitted, a passive guitar on the
  Hi-Z input, nothing on the output, preset lstm12-cab, volume -20 dB): the codec starts in 768 ms (input settle included),
  48 kHz in and out, 0 rx overruns and 0 tx timeouts once the audio runs, 0 clipped samples. Guitar on the left input: strings
  muted -80 to -83 dBFS RMS (peak -66 to -71), played hard peaks of -16 to -22 dBFS (RMS -34 to -43): at least 16 dB of headroom,
  so +6 to +9 dB of PGA could be used (tried, not kept: below). Input noise, Hi-Z, nothing in the jack or a guitar
  plugged in: -86.6 to -86.8 dBFS RMS (peak -73), the converter's own: a +9 dB PGA (throw-away build) raised it
  to -85.7 dBFS only, about 8 dB of signal-to-noise, but a player's guitar with a treble booster then peaked at 0 dBFS. So
  instrument mode runs the PGA at +3 dB and the ADC's digital volume at -3 dB (`AudioShieldConfig::instrumentPgaDb`, applied
  while the ADC is muted around a mode change): the same level, about 3 dB less noise, heard as slightly less hiss in an A/B
  on the board; that guitar peaked at -3.2 dBFS at 0 dB, so +6 would clip. A high-gain model brings that floor up to an
  audible hiss between notes: its preset needs the gate. Both
  shields, screen on: -86.8 dBFS RMS with nothing in the jack, a guitar at volume 0 or at full volume strings muted (-86.6). Processing per block (the I2S read and write waits subtracted, `MeterInput` /
  `MeterOutput`): mean 68%, worst 73%, against 72% p99 in the synthetic bench. The DMA runs during the package import before the
  audio task reads, so about 9900 rx overruns are counted at start (reported apart).
  Live mode options: `CONFIG_JAMZERO_LIVE_PRESET` (part of a preset name to start on; empty: the package's preset) and
  `CONFIG_JAMZERO_LIVE_CYCLE` (every preset 20 s each: the board has no buttons yet); volume 0 dB. With
  `CONFIG_JAMZERO_SD_TEST` the package comes from the card. A package with a room brings up Ethernet (DHCP, else AutoIP) and the
  UDP socket before the audio, and the status lines add the room (streams, jitter buffer, packets, losses).
  `-DJAMZERO_P4_PACKAGE=<folder>` bakes another package into flash (a test package kept outside the repository).
  Listened on the board (a user's preset: pitch sequencer + a Kemper FIR profile + gate, at 0 dB): sounds right; output peaks
  about -13.5 dBFS, processing 60% mean and 72% worst, 0 clipped, 0 overruns over 3 min; the gate gives exact silence when not
  playing.
  Two boards with shields in Jam (room `lan` with an `auto` peer, a Kemper Marshall 1959 profile, direct cable with AutoIP): the
  guitar on board A is heard on board B; both report one stream, a measured jitter buffer of 3.1-3.9 ms, about 30,000 packets
  each way in 45 s, 0 lost, 0 resent, 0 underruns; processing 48-49% mean, 54-62% worst (first block after start excepted).
  Latency with real audio (throw-away probe, after the handoff work; a cable from A's output to B's
  input, Kemper AC30 FIR preset, 5 ms jitter buffer, 2 DMA buffers): each board adds a click to its input every 200 ms; B
  finds A's click on its input (through the cable) and in the stream it receives (not played, so nothing loops back), both
  on B's sample count. The stream came 80-89 samples (median 84, 1.75 ms) after the cable, over 206 clicks. With the
  loopback figure below (151 samples from an output write to the input, ASSUMED the same on both boards), A's guitar to B's
  ear is about 151 + 84 + 151 = 386 samples (8.0 ms), of which the network from block to block about 4.9 ms. One direction
  and 40 s only.
- The emulator build is slow (about 100 s); use the native tests for fast iteration.
- AoO's network client (`AooClient`: rooms on an AoO server, NAT traversal) is built on the P4 and the host (`JAMZERO_AOO_NET`,
  on by default; the host also builds AoO's server, which `test_room_server` runs). `compat/aoo_lwip_compat.h` (forced into
  AoO's sources) makes `getsockname` report the interface's address for a socket bound to 0.0.0.0: AoO finds its local
  address from a UDP socket connected to 8.8.8.8, and lwIP reported 0.0.0.0, so the board announced only its public
  address. The room server client's thread: core 0, priority 4, 16 KB stack (`setRoomServerThreadHook`). Also on the P4:
  `compat/aoo_osc_int_compat.hpp` adds an `int` overload to oscpack's stream operators (int32_t is `long` on this
  toolchain, which made them ambiguous), `client.cpp` is built with `-fpermissive` for one int/long function-pointer
  conversion (same size and ABI here, guarded by a static_assert), and AoO's server sources are left out. The app partition
  is 8 MB minus 64 KB and the package is at 0x800000 (1 MB). The board's flash is 32 MB (a GigaDevice chip, detected at
  boot), which `sdkconfig.defaults` now says; it said 4 MB, and the firmware with LVGL (2.97 MB, of which LVGL 435 KB, the
  package JSON code 282 KB, the guitar engine 253 KB, AoO 212 KB, libstdc++ 200 KB, the control protocol 200 KB) no longer
  fit the 3 MB partition. A build folder made before keeps its own sdkconfig: set CONFIG_ESPTOOLPY_FLASHSIZE_32MB there too.
- microSD card (`esp::mountSdCard`, Waveshare's own SDMMC demo): SDMMC slot 0, 4-bit, CLK 43, CMD 44, D0-D3 39-42; from the
  Waveshare schematic (`board` repository, `datasheets/ESP32-P4-ETH-schematic.pdf`): the card's supply is ESP_3V3
  through a P-MOSFET whose gate is GPIO45 (10 kohm pull-down: on unless driven high), CMD and D0-D3 have 51 kohm
  pull-ups to the P4's LDO channel 4, which also powers that IO bank (the P4's internal pull-ups are on as well);
  never formats. `CONFIG_JAMZERO_SD_TEST` mounts it, lists
  `/JamZero`, measures read and write, writes then renames a file (how a preset save replaces one), imports the package in
  `/sdcard/JamZero` instead of the flash one and measures every preset, found ones included. Measured on a 16 GB FAT32 card:
  mounted in 43 ms (4-bit, 20 MHz), read 6.9 MB/s, write 3.2 MB/s, rename and read-back correct, a 5 MB package imported in
  82 ms. The normal firmware still loads its package from flash: booting from the card (with the flash package as fallback,
  and presets saved to the card) is not built yet. Live mode mounts the card and takes its audio files and recordings from
  `/JamZero` (`PosixFileSource(root, writable)`: writes go through a temp file and fsync, folders are created, a file
  being streamed is closed before it is renamed or deleted); without a card there is no file and no recording. At boot it creates
  `JamZero/`, `JamZero/tracks/` and `JamZero/recordings/` on the card (the desktop package gets `recordings/` too), and an
  empty Player screen says where files go.
  Recording on the board (Marshall 1959 FIR preset, 24-bit stereo, the same 16 GB no-name card): at the default 20 MHz the
  card lost a command response after 2-3 min twice (`SD_TRANS ... unhandled: 00000100`, a response timeout), then stayed in
  its receive state and every write failed; ESP-IDF's wait for the card (`sdmmc_wait_for_idle`) polls it for 5 s with few
  yields, which starved core 0 (task watchdog) and made the audio core late (28-42 blocks over budget per 5 s, up to 160%).
  the bus was then run at 10 MHz: 6 min recorded, 0 errors, 0 ms
  lost, 0 blocks over budget and 0 rx overruns (processing mean 50%, worst 70%), slowest card write 420 ms (over 100 ms in
  27 of 75 windows of 5 s; the 2.7 s ring covers it). One run each way, one card: not yet proof. Recordings are written by
  their own task (`recorderTaskMain`, core 0, priority 6, every 20 ms; `ControllerSettings::recorderThread`), so a card
  that hangs stalls the recording, not the track or the tuner. The same failure came back at 10 MHz, every time within
  2 s of starting a recording while the Player screen rescanned the card every 2 s (the 6 min run had no rescan), so
  `RescanLibrary` now leaves the card alone while it records or plays (the stop reads the list again). In a scripted run
  (no window, a rescan request every 2 s, rescans skipped while recording) the card failed at the start of a recording
  that followed 36 s of rescans (the first start was lost in a reset), and a run without any scan
  (recordings of 20 s, nothing else on the card) failed 11-16 s into the third recording: the scan is not the trigger. Writes were then made easier on the card (the WAV header padded with a JUNK chunk so the audio starts at byte 4096,
  whole chunks of 16384 frames = 96 KiB, unbuffered on the P4, sizes and sync every 10 s instead of 2 s; a recovery
  keeps whole 12 KiB blocks so later writes stay aligned): the card still failed 1 s into a recording (before the first
  sync), so the write pattern is not the cause either. The audio stayed clean throughout (worst 75%, 0 blocks over). A remount does not bring that card back (it fails again within a
  second, then reads fail too); only a reset does, so the remount does not cut the card's power. A second card of the same
  brand and model (QUMOX 16 GB, CID name "asdfg") failed the same way 2.5 s into its first full recording. The same card on a
  MacBook's reader took the same pattern (10 files of 30 s, 96 KiB uncached writes at real-time pace, header and fsync
  every 10 s, a throw-away script) without an error and read back intact, with write stalls of up to 530 ms: the card
  copes, the board side does not. On the board the first error is a response timeout reported while the driver is idle
  (the controller's automatic stop after a multi-block write, ASSUMED), then the card sits in its receive state. `mountSdCard` now runs
  the bus at 5 MHz: the same card, 9 recordings of 30 s in a row (the tenth start was lost to boot log lines), 0 card
  errors, 0 ms lost, slowest write 496 ms, audio mean 50%, worst 80%, 0 blocks over budget. (The lines have the board's
  51 kohm pull-ups besides the internal ones.) Then, at 5 MHz, a
  recording made by hand (guitar played, remote window open) failed 6 s in the same way, and the remount did not
  hold: 5 MHz makes it rarer at best, the cause is not found. The remount had only switched the LDO (the IO
  bank) off, never the card: `remountSdCard` now powers the card off through GPIO45 for 300 ms (lines held low so they
  do not feed it; ASSUMED long enough for the 10 uF to drain) before mounting it again. The next run (9 recordings of
  30 s) had no failure; in later live runs the card came back after the power cycle and failed again at its first
  write. A throw-away firmware writing like the recorder (padded header, 96 KiB chunks from PSRAM at real-time
  pace, sync every 10 s, 5 MHz, 10 files of 30 s) with chosen parts of the firmware running: alone, with the shield
  (ES8388 over I2C, I2S full duplex on core 1), with Ethernet started, with an 8 KB JSON-like line on the console UART
  every 100 ms, and with all of these plus the round-robin L1 D-cache setting and a PSRAM copy load on core 1, the same
  card passed 10 of 10 files every time (slowest write 68-127 ms, one 0.5 s stall). So the card, the board, the shield,
  Ethernet and the serial traffic are not the trigger on their own: what is left is the firmware's own use of the card
  (several tasks, the recorder's write path, the work around a recording start). The JSON of the control protocol now
  lives in PSRAM on the P4 (`control::setJsonHeap`): a remote window had taken internal RAM to 0 bytes free (and a crash
  in the serial control task followed); with it the minimum stayed at 78-83 KiB. The SD driver's bounce buffer is
  preallocated (8 KiB internal) instead of allocated per write. After a write error the recorder calls `ControllerSettings::recoverMedia` (the
  P4 remounts the card under `PosixFileSource::remount`, which every card access waits for: a remount during a scan
  crashed the board) and goes on in the same file (`IFileSource::reopen`), the unsynced audio counted as lost; the ring
  is 10.9 s on the P4 (4 MiB of PSRAM) to cover the driver's 5 s wait. Remount measured once: 91 ms.
  Card trace (`esp::dumpCardTrace`, `esp_platform.cpp`): the P4 file source times every access to the card (task,
  operation, file, offset, size) in a ring of 64 and prints it when a write of the recording fails or a remount fails. It
  showed the cause: nothing else touched the card; the recorder's own multi-block writes failed, at the second to the
  fourteenth 96 KiB chunk (the response to the controller's automatic stop timed out, then the card stayed silent), also
  with 4 KiB writes, with the screen not started and with the chunk copied to internal RAM first (so not the screen nor the
  SDMMC DMA reading PSRAM). The recording is now written one 512-byte sector at a time (single-block writes, no stop
  command): 3 x 25 s, 2 x 30 s and 90 s without an error or a lost millisecond. The cost: a 96 KiB chunk takes 0.3 to 2 s
  (the 10.9 s ring covers it; 90 s kept up), and the audio mean rose from 50.7% to 54.8% while recording (not explained).
  This is a workaround for cheap cards: why their multi-block writes fail on this board and not on a MacBook's reader is
  not known, possibly a power limitation of the card supply (ASSUMED, not measured). The remount still does not bring the
  card back after such a failure (only a reset does).
- Internet rooms test: `CONFIG_JAMZERO_SERVER_TEST` (host `CONFIG_JAMZERO_SERVER_HOST`, default `relay.jamzero.audio`, port
  7078, room `jamzero-test`) skips the benchmark, waits for a DHCP lease, connects with `AooClient`, joins the room and prints
  AoO's events for a minute; AoO's threads get 16 KB stacks on core 0 (`esp_pthread_set_cfg`; the default 3 KB is too small).
  Measured on a board behind a home router (the server on Fly.io, from the separate `jamzero-relay` repository): DNS 12 ms,
  connected in 123 ms, room joined. The lease took 22 s: AutoIP gives 169.254 after two DHCP requests and DHCP then retries
  more slowly behind it (`CONFIG_LWIP_AUTOIP_TRIES=2`, chosen for the direct cable). Not tested: a second member meeting the
  board through NAT, and the node itself (in a room) using the client.
- Two boards: `CONFIG_JAMZERO_PAIR_ROLE` = 1 (A, sends 220 Hz) or 2 (B, 330 Hz) skips the benchmark phases and joins room `lan`
  (one peer, `auto:9000`) in Guitar: DHCP, else AutoIP; the boards find each other (local-network discovery, below), then 30 s with
  statistics every second; after 15 s each mutes its own input and must hear the other's tone (median of the muted seconds).
  One build folder per role: `idf.py -B build-pair-a -D SDKCONFIG=build-pair-a/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;<file with CONFIG_JAMZERO_PAIR_ROLE=1>" build`.
  Measured on two Waveshare boards over a direct cable (synthetic audio, no shield, preset lstm12-cab, `bit_depth` 24): 169.254
  address after 11-13 s (two unanswered DHCP requests, `CONFIG_LWIP_AUTOIP_TRIES=2`; the same address at every boot), the other
  board's stream within about 1 s, each heard the other's tone, about 22,600 packets each way, 0 lost, 0 resent, at most 1 jitter
  buffer underrun (at start), p99 76% of a block, 0 blocks over budget once the first blocks after the mode change are past (those
  reach 120-225%: cold caches with a new graph).
  Latency (same test, after the tone phase): each board sends a 1 ms click at every multiple of 200 ms of its own clock; the clocks
  are related by NTP-style UDP pings every 50 ms (offset from the shortest round trip within 1 s, which follows crystal drift); the
  receiver times the onsets on its output with its own input muted. Times run from the block read (input) to the block write
  (output): no codec, no I2S. Measured (lstm12-cab, Jam: 5 ms AoO jitter buffer, 64-frame blocks): B -> A 13.8 ms (13.79-13.95),
  A -> B 10.9 ms (10.84-10.96, one outlier at 109.7 ms not explained), the same board's input to its own output 0.97 ms (block
  processing and the detection), ping round trip 0.29 ms. The two directions differ by the jitter buffer fill each session settled
  at (A 0.75-0.88, B 0.50-0.63) and the receive queue; how a session starts decided it (now re-centered: see network_aoo). The
  converters and I2S at both ends add about 3.2 ms (measured later with a cable: see the live I2S paragraph).
  With the measured jitter buffer (same test, audio running without a pause between the phases): the depth dropped from 5 ms
  to 3.90 / 3.68 ms after the 2 s probe, 0 underruns and 0 losses after that; latency 7.55 ms (B -> A) and 9.19 ms (A -> B).
  A fixed 2 ms depth gave 6.7-7.4 ms on the same cable. The two directions differed by the fill each session settled at.

## Git

- Commit in logical units (portable code and native platforms, then the ESP32-P4 platform side).
- Build outputs (`build*/`, `sim-out/`, `platforms/esp32p4/build`) are git-ignored.

## References

RTNeural https://github.com/jatinchowdhury18/RTNeural, AoO https://aoo.iem.sh/, ESP-IDF https://github.com/espressif/esp-idf,
ESP32-P4 emulator https://github.com/espressif/esp-emulator, LVGL https://github.com/lvgl/lvgl, clap-wrapper https://github.com/free-audio/clap-wrapper.
