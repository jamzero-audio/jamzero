
# Audio Node — Technical Specification

Version: 0.3  
Status: Architecture specification / implementation roadmap  
Target: Waveshare ESP32-P4-ETH + custom audio shield  
Language: C++17  
Firmware: ESP-IDF + FreeRTOS SMP  
Neural DSP: RTNeural  
Network audio: AoO (Audio over OSC)  
Embedded UI: LVGL 9  
Configuration generator: TypeScript  
Simulation: Native macOS/Linux + ESP32-P4 emulator

---

# 1. Project Overview

Audio Node is a modular, low-latency, bidirectional Audio-over-IP platform.

The primary product is a standalone ESP32-P4 hardware device that can:

- Capture analog audio.
- Process guitar audio using neural models.
- Apply cabinet impulse responses and other DSP effects.
- Transmit and receive multiple audio streams over Ethernet using AoO.
- Mix incoming network streams.
- Provide local headphone monitoring.
- Operate without a computer.
- Display basic status and controls on a small touchscreen.
- Load configuration packages and presets from microSD.

The firmware must be designed as a collection of portable C++ libraries.

The same core libraries must be reusable on:

- ESP32-P4 / ESP-IDF.
- Native macOS and Linux simulation.
- Headless Linux applications, potentially including Raspberry Pi.
- Desktop plugins (CLAP, VST3, AU through clap-wrapper; `platforms/plugin`).

The ESP32-P4 is the primary production target.

Linux and macOS are development, simulation and testing targets.

A desktop standalone node (`apps/desktop`, `platforms/desktop`) is a second product target: the same node and UI on a computer's audio
interface (see 8.8). macOS comes first; Windows is a later target and is not supported yet. The ESP32-P4 stays the reference for latency
and capacity claims.

The project must not depend on Linux for normal device operation.

## 1.1 Design philosophy

**One hardware platform. One firmware. Multiple operating modes.**

The application should be:

- Modular.
- Testable without hardware.
- Real-time safe.
- Explicit about CPU and memory budgets.
- Simple to configure.
- Independent from JUCE.
- Conservative about abstractions.
- Designed for observable and reproducible behavior.

Do not build an unnecessarily complex framework.

Prefer small C++ libraries with clearly defined responsibilities.

## 1.2 Out of scope for V1

Do not implement:

- MIDI IN/OUT.
- USB-MIDI Host or Device.
- MIDI routing or mappings.
- Keyboard/synthesizer mode.
- A synthesizer engine.
- Dynamic loading of arbitrary VST3 plugins.
- A generic ELF plugin runtime.
- USB HID footswitch integration.

These may be considered after V1.

The internal command architecture should remain extensible, but no MIDI-related library or subsystem should be created now.

---

# 2. Hardware Target

## 2.1 Primary board

Waveshare ESP32-P4-ETH.

Main hardware characteristics:

- Dual-core RISC-V ESP32-P4.
- FreeRTOS SMP.
- Ethernet 100 Mbit/s full duplex.
- External PSRAM and flash.
- I2S peripheral with DMA.
- SPI and I2C.
- GPIO.
- microSD interface.
- USB Host capability.
- Display interface support.

Actual available clocks, memory and peripheral pin mappings must be verified against the selected board revision.

Do not assume that every ESP32-P4 peripheral is exposed on the Waveshare expansion connectors.

## 2.2 Custom audio shield

The initial audio shield should provide:

- High-impedance guitar/instrument input.
- Appropriate analog input gain and attenuation.
- Stereo line input if supported by the selected codec.
- Stereo line/headphone output.
- Audio ADC/DAC codec connected through I2S.
- Codec control over I2C.
- Low-noise analog power and grounding.
- Appropriate input and output protection.

The codec must be selected and validated separately.

An ES8388-class stereo codec can be used as a prototype candidate, but its actual ADC/DAC latency and analog performance must be measured.

## 2.3 Audio format

Required external audio format:

- Sample rate: 48,000 Hz.
- Resolution: 24-bit PCM.
- Full-duplex audio operation.

Internal DSP representation:

- Float32 initially.
- Explicit conversion at the physical and network boundaries.

The on-wire PCM representation must be negotiated with AoO. Do not assume that a 24-bit source always uses packed 3-byte samples on the network.

## 2.4 Hardware control UI

Initial target:

- Small LCD touchscreen.
- Approximately 240x320 or 320x240 resolution.
- SPI display with its own framebuffer/GRAM preferred.
- I2C capacitive touch if available.
- One or more optional physical controls in future revisions.

The display should show:

- Operating mode.
- Preset number.
- Preset name.
- AoO room.
- Connection status.
- Output volume.
- Basic audio/network health.

Advanced DSP configuration belongs to the web configurator.

---

# 3. High-Level Architecture

The firmware is composed of independent libraries and platform-specific applications.

```text
                    +---------------------+
                    |   Device Domain     |
                    |  Modes / State      |
                    |  Presets / Commands |
                    +----------+----------+
                               |
              +----------------+----------------+
              |                                 |
              v                                 v
     +------------------+             +------------------+
     |     AudioBus     |             |       UI         |
     | Routing / Mixing |             | LVGL / Presenter |
     +--------+---------+             +------------------+
              |
      +-------+-------+
      |               |
      v               v
+------------+   +--------------+
|    DSP     |   |    Guitar    |
| Gain / IR  |   |  RTNeural    |
+------------+   +--------------+

              AudioBus
                  |
          +-------+-------+
          |               |
          v               v
   +-------------+   +---------------+
   | Local Audio |   | Network AoO   |
   | I2S / DMA   |   | UDP / Streams |
   +-------------+   +---------------+
          |               |
          +-------+-------+
                  |
          Platform Adapter
                  |
       ESP-IDF or Host Simulator
```

The libraries must not depend on a specific operating system unless they are explicitly platform adapters.

---

# 4. Repository Structure

Create the following monorepo structure:

```text
audio-node/
|
|-- CMakeLists.txt
|-- README.md
|
|-- docs/
|   |-- ARCHITECTURE.md
|   |-- REALTIME.md
|   |-- SIMULATION.md
|   |-- CONFIG_SCHEMA.md
|   |-- BOARD_SUPPORT.md
|   `-- PERFORMANCE.md
|
|-- libs/
|   |
|   |-- domain/
|   |   |-- include/
|   |   |-- src/
|   |   `-- CMakeLists.txt
|   |
|   |-- audiobus/
|   |   |-- include/
|   |   |-- src/
|   |   `-- CMakeLists.txt
|   |
|   |-- dsp/
|   |   |-- include/
|   |   |-- src/
|   |   `-- CMakeLists.txt
|   |
|   |-- guitar/
|   |   |-- include/
|   |   |-- src/
|   |   `-- CMakeLists.txt
|   |
|   |-- network_aoo/
|   |   |-- include/
|   |   |-- src/
|   |   `-- CMakeLists.txt
|   |
|   |-- config/
|   |   |-- include/
|   |   |-- src/
|   |   `-- CMakeLists.txt
|   |
|   |-- metrics/
|   |   |-- include/
|   |   |-- src/
|   |   `-- CMakeLists.txt
|   |
|   |-- ui/
|   |   |-- include/
|   |   |-- src/
|   |   `-- CMakeLists.txt
|   |
|   `-- testkit/
|       |-- include/
|       |-- src/
|       `-- CMakeLists.txt
|
|-- apps/
|   |-- firmware_esp32p4/
|   |-- node_sim/
|   |-- ui_sim/
|   `-- lab_cli/
|
|-- platforms/
|   |-- esp32p4/
|   |   |-- audio/
|   |   |-- ethernet/
|   |   |-- storage/
|   |   |-- display/
|   |   `-- system/
|   |
|   |-- desktop/        (real computer: files, settings, PNG, live audio, duplex device, UDP, window)
|   |   |-- include/
|   |   `-- src/
|   |
|   `-- sim/            (virtual audio, virtual time, simulated network, shield board model)
|       |-- audio/
|       |-- board/
|       |-- network/
|       `-- time/
|
|-- tools/
|   |-- config-generator/
|   |-- model-convert/
|   `-- trace-analyzer/
|
|-- tests/
|   |-- unit/
|   |-- integration/
|   |-- scenarios/
|   |-- golden_audio/
|   `-- fuzz/
|
|-- fixtures/
|   |-- audio/
|   |-- models/
|   |-- impulses/
|   `-- configs/
|
`-- third_party/
```

Every library should have its own CMake target, where technically applicable.

The ESP-IDF application must consume portable libraries rather than duplicate their implementations.

Do not introduce circular library dependencies.

---

# 5. Library Specifications

## 5.1 `domain`

Responsibility: device state, operating modes and control commands.

Contains:

- Device operating mode.
- Preset metadata.
- Room metadata.
- Connection state.
- Stream identifiers.
- Control commands.
- Immutable state snapshots.
- Device capabilities.

V1 modes:

```cpp
enum class DeviceMode {
    Guitar,
    Audio,
    Monitor,
    Jam
};
```

The device mode is declarative configuration.

It must not require flashing a different firmware.

Example commands:

```cpp
enum class CommandType {
    ChangeMode,
    SelectPreset,
    SelectRoom,
    SetVolume,
    SetGain,
    SetMute,
    SetStreamGain,
    SetStreamMute
};
```

Commands must be independent of how they originate.

The touchscreen, web configurator and future controls must all use the same command model.

No RTNeural, AoO, LVGL or ESP-IDF dependency is allowed here.

---

## 5.2 `audiobus`

Responsibility: audio routing, mixing and processing graph.

This is a central real-time library.

It must support:

- Multiple local and network audio sources.
- Mono and stereo streams.
- Stream identifiers.
- Per-stream gain.
- Per-stream mute.
- Local monitoring.
- Master output gain.
- Stereo output mixing.
- Optional processor chains.
- Routing between internal audio sources and destinations.

Example:

```text
Guitar ADC -----------+
                      |
Remote Guitar --------+---> AudioBus ---> Headphones
                      |
Remote Bass ----------+
                      |
Remote Keyboard ------+
```

The keyboard in this example is simply an incoming audio stream, not a MIDI instrument.

Each source must remain independent until it is intentionally mixed.

Support multiple concurrent incoming AoO sources even if the physical codec only has two input channels.

Initial simulation targets:

- 1 source.
- 4 sources.
- 8 sources.
- 16 sources.

These are test configurations, not guaranteed physical ESP32-P4 capacities.

### Routing rules

- Prevent accidental network feedback loops.
- Do not route locally monitored audio through a network round-trip.
- Do not apply guitar DSP to unrelated network inputs.
- Permit mono-to-stereo mixing.
- Apply parameter smoothing to gain changes.
- Define behavior for missing audio blocks.
- Use bounded buffers.
- Do not allocate memory during `process()`.

### Audio API

Use a small, portable interface.

For example:

```cpp
struct AudioBlock {
    float* const* channels;
    uint32_t channelCount;
    uint32_t frames;
    uint64_t samplePosition;
};

class AudioProcessor {
public:
    virtual ~AudioProcessor() = default;

    virtual void prepare(
        uint32_t sampleRate,
        uint32_t maxBlockSize
    ) = 0;

    virtual void process(
        const AudioBlock& input,
        AudioBlock& output
    ) noexcept = 0;

    virtual void reset() noexcept = 0;
};
```

This is an illustrative interface. Adjust it if a simpler design is more appropriate.

Avoid virtual dispatch inside individual sample-processing loops.

The `audiobus` library must not know how audio packets are transmitted over Ethernet.

---

## 5.3 `dsp`

Responsibility: reusable, platform-independent audio processing.

Initial processors:

- Gain.
- Gain smoothing.
- Bypass.
- Soft clipping.
- Noise gate.
- Pitch shifter (whammy, guitar chain only, a free stage with two voices).
- Delays: single, dual, two-tap, serial two-tap and rhythm with shared cuts, modulation, flutter, grit, ducking, swell, reverse, infinity and freeze (free stages, guitar chain only).
- Biquad filters.
- Basic EQ.
- Channel mixing.
- Cabinet IR convolution.
- Optional safety limiter.

DSP code should be shared by all device modes.

The DSP library must not depend on:

- ESP-IDF.
- FreeRTOS.
- JUCE.
- LVGL.
- AoO.
- Storage drivers.

### Convolution

IR convolution must be designed for real-time operation.

Use:

- Short FIR for small impulse responses when appropriate.
- Partitioned FFT convolution for longer impulse responses.

Do not perform an unbounded direct FIR for long cabinet IRs.

The implementation must expose:

- Sample rate.
- IR length.
- Memory requirements.
- Processing block size.
- Algorithmic latency.
- Estimated and measured CPU cost.

The convolution backend may be optimized separately for host and ESP32-P4, but the public interface should remain portable.

---

## 5.4 `guitar`

Responsibility: guitar amplifier processing.

Use **RTNeural** as the neural inference engine.

Typical chain:

```text
Instrument Input
       |
       v
Input Trim
       |
       v
Noise Gate
       |
       v
RTNeural LSTM Amplifier
       |
       v
Cabinet IR
       |
       v
Post EQ / Gain
       |
       v
AudioBus
```

### RTNeural integration

Requirements:

- Use the upstream RTNeural library.
- Pin the dependency version.
- Support streaming sample-by-sample inference.
- Keep recurrent state between audio blocks.
- Provide explicit reset behavior.
- Allocate and prepare models outside the audio thread.
- Never parse model JSON inside `process()`.
- Support bypass.
- Support safe model/preset switching.
- Provide golden-audio tests.

Initial model configurations to benchmark:

- LSTM with 8 hidden units.
- LSTM with 16 hidden units.
- LSTM with 32 hidden units.

The supported model shapes must be explicitly defined.

Do not promise that arbitrary neural model files can execute on the ESP32-P4.

### FP32 and INT16

V1 baseline: RTNeural FP32.

INT16 inference is a separate optimization/research track.

Do not assume RTNeural already provides an efficient ESP32-P4 INT16 backend.

Investigate:

- Weight quantization.
- Activation quantization.
- Recurrent state precision.
- INT32 accumulators.
- Fixed-point scaling.
- Saturation behavior.
- P4 SIMD/DSP instructions.

Compare quantized output against an FP32 reference using recorded guitar audio.

Do not sacrifice audio quality without a measurable benefit.

### Guitar presets

Each preset specifies:

- Model identifier.
- Input trim.
- Optional gate.
- Cabinet IR.
- Output gain.
- Enabled/disabled processors.

Models and IRs may be stored on microSD but must be validated and prepared before activation.

---

## 5.5 `network_aoo`

Responsibility: AoO transport and network session handling.

Use the existing AoO C/C++ library.

Do not reimplement AoO.

Support:

- AoO Source.
- AoO Sink.
- Bidirectional transport.
- Multiple sources.
- Multiple subscriptions.
- Room/group association.
- Peer lifecycle.
- Local discovery where supported.
- WAN rendezvous/server configuration.
- Jitter buffering.
- Clock drift management.
- Packet loss and retransmission mechanisms provided by AoO.

Default format:

- 48 kHz.
- 24-bit PCM when supported by the negotiated codec/encoding.

Opus may be implemented later as an optional transport codec.

### Architecture

```text
AudioBus
   |
   v
Bounded Audio Queue
   |
   v
AoO Source
   |
   v
UDP / Ethernet
```

And the reverse direction:

```text
UDP / Ethernet
   |
   v
AoO Sink
   |
   v
Bounded Audio Queue
   |
   v
AudioBus
```

The network thread must never invoke the real-time DSP graph directly.

### Networking

LAN requirements:

- DHCP.
- Local discovery using mDNS/DNS-SD when appropriate.
- Link-local fallback if supported reliably.
- No mandatory Internet server for local use.

WAN requirements:

- Configurable AoO server/rendezvous.
- Explicit authentication and connection state.
- Graceful failure when peers cannot be reached.

Do not assume NAT traversal works in every network topology.

### Network metrics

Track:

- Sent packets.
- Received packets.
- Packet loss.
- Late packets.
- Sequence gaps.
- Retransmission requests.
- Jitter buffer occupancy.
- Drift compensation.
- Active streams.
- Active peers.
- Send/receive queue depth.

V1 must not blindly duplicate all UDP packets.

Packet redundancy may be investigated later using real measurements.

---

## 5.6 `config`

Responsibility: parsing, validation and activation of device configurations.

Configuration is declarative.

The firmware must support loading:

- Device settings.
- Operating mode.
- Presets.
- Room assignments.
- Audio routing.
- Stream mix settings.
- RTNeural model references.
- IR references.
- UI settings.

Use versioned JSON schemas.

### Package format

The user-facing configuration generator produces a ZIP:

```text
audio-node-package.zip
|
|-- config.json
|
|-- presets/
|   |-- clean.json
|   |-- crunch.json
|   `-- lead.json
|
|-- models/
|   |-- clean-amp.json
|   `-- crunch-amp.json
|
`-- impulses/
    |-- clean-cab.wav
    `-- crunch-cab.wav
```

A model conversion tool may generate optimized binary representations for the target.

The package must be loadable from a microSD card.

### Example configuration

```json
{
  "schema_version": 1,
  "device": {
    "name": "Guitar Node A",
    "mode": "guitar"
  },
  "audio": {
    "sample_rate": 48000,
    "bit_depth": 24,
    "block_frames": 64,
    "output_gain_db": -12
  },
  "preset": {
    "id": "british-crunch",
    "path": "presets/crunch.json"
  },
  "aoo": {
    "room": "studio-rehearsal",
    "auto_join": true
  },
  "monitor": {
    "local": true,
    "remote": true
  }
}
```

### Configuration safety

At boot or during explicit import:

1. Discover package.
2. Read config.json.
3. Verify schema version.
4. Validate file paths.
5. Validate memory requirements.
6. Validate referenced models and IRs.
7. Prepare a new configuration.
8. Activate atomically.
9. Retain previous configuration on failure.

The `models/`, `impulses/` and `presets/` folders may hold subfolders (up to 4 levels). Every model and impulse response found there can be
chosen for the edited preset; presets found under `presets/` that `config.json` does not list join the preset list after the listed ones, grouped by
folder on the screen (only parsed at load; a broken one fails when chosen). On a computer the UI opens these folders in the file browser so files
can be dropped into them; the screens list them again every 2 s while shown.

There is no manifest and no hash check: the package is a plain, editable folder (a hobby device, so corruption is
reported by the strict parsers and decoders, not by checksums).

Do not extract or parse ZIP files in the audio thread.

Reject:

- Path traversal.
- Oversized files.
- Excessive decompression ratios.
- Unsupported model formats.
- Invalid JSON.
- Incompatible schema versions.
- Arbitrary executable content.

Private room credentials must be provisioned securely rather than embedded in publicly shared presets.

---

## 5.7 `ui`

Responsibility: small touchscreen interface.

Use LVGL 9.

The interface must remain separate from the audio and network implementations.

Initial screens:

### Home

Display:

- Audio Node name.
- Current operating mode.
- Preset number.
- Preset name.
- Current AoO room.
- Connection status.
- Output volume.

### Presets

- List available presets.
- Select a preset.
- Confirm activation.

### Rooms

- List available or configured rooms.
- Join/select a room.
- Show connection state.

### Volume / Monitor

- Master output volume.
- Optional local/remote mix.
- Mute.

### Settings

- Operating mode.
- Basic network status.
- Firmware version.
- Device information.

### Tuner

- Opens from a button on Home in the guitar modes (Guitar, Jam); it is not a tab. Any tab leaves it.
- A ring marks the pitch and a centered bubble shows the detune: smaller than the ring when the string is flat, larger when it is sharp,
  equal and green when it is tuned (within 3 cents). The nearest note (E2) is in the middle; the frequency and the cents are on the sides.
- While it listens the output and the stream sent to the room are silent. The pitch is read from the capture before any gain or effect.
- The analysis runs on the service thread (`libs/tuner`); the audio thread only copies the captured samples into a ring.

The embedded screen edits the chain at the level of the effects list: switching an effect, its parameters, and the free stages around the amp (up to 4 before and 4 after;
add, replace the type, remove). It is not a full effect editor: reordering stages, parameter automation and sound design tools stay out of the embedded screen.

Advanced configuration belongs to the web application.

### UI architecture

```text
Device State Snapshot
         |
         v
     UiPresenter
         |
         v
       LVGL
         |
         v
 Display Driver
```

Commands travel in the opposite direction:

```text
Touch / Control
        |
        v
  ControlCommand
        |
        v
    Device Domain
```

The UI must not directly call RTNeural or AoO.

### Real-time constraints

- Low-priority UI task.
- No rendering inside audio callbacks.
- Avoid unnecessary screen refreshes.
- Prefer partial display updates.
- No continuous animation requirement.
- Display may retain its last frame under CPU pressure.
- Audio must never block waiting for UI.

---

## 5.8 `metrics`

Responsibility: performance instrumentation.

This library is required from the beginning.

The simulator and ESP32-P4 firmware should emit comparable logical events.

Example events:

```text
AUDIO_DMA_READY
AUDIO_PROCESS_BEGIN
AUDIO_PROCESS_END

LSTM_PROCESS_BEGIN
LSTM_PROCESS_END

IR_PROCESS_BEGIN
IR_PROCESS_END

AOO_PACKET_ENQUEUE
AOO_PACKET_SEND
AOO_PACKET_RECEIVE
AOO_PACKET_DEQUEUE

DAC_BUFFER_COMMIT
AUDIO_UNDERRUN

PRESET_CHANGE
ROOM_CHANGE
UI_UPDATE
```

Each event should contain:

- Node ID.
- Stream ID when relevant.
- Audio block ID.
- Timestamp.
- CPU core ID where meaningful.
- Cycle counter on physical hardware.
- Optional event-specific data.

Use preallocated trace buffers.

No console logging, heap allocation or file I/O inside the audio callback.

Export:

- JSON metrics.
- CSV reports.
- Perfetto-compatible traces where practical.

Performance reports should include:

- Minimum.
- Average.
- P50.
- P95.
- P99.
- P99.9.
- Maximum.
- Deadline misses.
- Underruns.
- Buffer occupancy.
- Estimated CPU margin.

---

# 6. Real-Time Audio Requirements

## 6.1 Block processing

Default processing quantum:

64 samples at 48 kHz.

Block duration:

1.333 ms.

Also support:

- 32 samples.
- 128 samples.

These values are processing intervals, not necessarily total analog-to-analog latency.

## 6.2 Cycle budget

Initial planning assumption:

ESP32-P4 CPU clock = 360 MHz.

At 48 kHz and 64 samples:

```text
Block duration:       1.333 ms
Cycles per core:      480,000

Initial DSP target:   <= 60%
DSP target budget:    <= 288,000 cycles
Remaining headroom:   >= 192,000 cycles
```

These are planning targets.

Verify actual clock frequency and cycle counts on physical hardware.

Do not assume the two CPU cores can be combined to accelerate a single sequential DSP operation.

## 6.3 Threading model

Initial allocation:

### Core 0

Highest-priority tasks:

- Audio DMA event handling.
- AudioBus processing.
- RTNeural.
- IR convolution.
- Output mixing.

### Core 1

High priority:

- Ethernet.
- AoO send and receive.
- Bounded network queue processing.

Lower priority:

- Domain commands.
- Configuration.
- HTTP control.
- LVGL UI.
- Storage management.
- Metrics export.

Task placement must remain configurable for benchmarking.

### ISR rules

Interrupt service routines must:

- Do minimum required work.
- Notify worker tasks.
- Record lightweight timestamps/counters.

Do not perform DSP, JSON parsing or networking in an ISR.

## 6.4 Non-negotiable real-time rules

Inside the audio-processing hot path:

- No heap allocations.
- No mutex that can block.
- No filesystem operations.
- No network socket calls.
- No logging to console.
- No JSON parsing.
- No model loading.
- No UI updates.
- No unbounded loops.
- No waiting for another task.

All runtime resources must be prepared before processing begins.

Parameters and active graph state should change only through safe, bounded operations.

---

# 7. Operating Modes

The device uses a single firmware.

Modes determine which audio graph, controls and configuration are active.

## 7.1 Guitar Mode

Purpose: standalone guitar processor.

Signal flow:

```text
Guitar Input
    |
    v
RTNeural Amp
    |
    v
Cabinet IR
    |
    +----> Headphones / Line Out
    |
    `----> AoO Network Output
```

Optional incoming network monitoring.

UI shows:

- Preset.
- Amplifier model.
- Volume.
- AoO room.
- Connection status.

## 7.2 Audio Mode

Purpose: transparent audio-over-IP interface.

Features:

- Line input.
- Line/headphone output.
- AoO send and receive.
- Stereo routing.
- Optional simple EQ/gain.
- No mandatory neural processing.

## 7.3 Monitor Mode

Purpose: personal monitoring.

Features:

- Receive multiple AoO streams.
- Per-stream level controls.
- Stereo headphone mix.
- Master volume.
- Mute.
- Connection health.

## 7.4 Jam Mode

Purpose: remote music rehearsal.

Features:

- Local zero-network-roundtrip monitoring.
- Remote stream mix.
- Low-latency AoO configuration.
- Guitar DSP when enabled.
- Room selection.
- Network quality display.

The Jam mode is a configuration profile, not a separate network protocol.

---

# 8. Simulation and Test Harness

**The simulation harness is a first-class deliverable.**

It must be developed alongside the main libraries.

The purpose is to test almost all application behavior before physical hardware is available.

The simulator must use the real shared C++ implementations.

Do not create separate fake DSP or fake AoO implementations.

## 8.1 Native simulator

Application:

`apps/node_sim`

Runs on macOS and Linux.

Must support:

- Multiple virtual Audio Nodes.
- Real AudioBus library.
- Real RTNeural library.
- Real AoO protocol implementation.
- Real device domain logic.
- Real configuration parser.
- Virtual audio devices.
- Virtual clocks.
- Simulated network transport.

### Virtual input/output

Replace hardware ADC and DAC with:

- WAV input.
- WAV output.
- Synthetic sine waves.
- Impulse signals.
- Silence.
- Recorded guitar fixtures.

Each virtual device operates at 48 kHz with configurable block size.

## 8.2 Deterministic virtual clock

The simulator must not depend on real wall-clock scheduling in deterministic mode.

Use a virtual monotonic clock.

Each node has its own audio sample clock.

Support adjustable oscillator drift:

```text
Node A: 48000.0 Hz
Node B: 48002.0 Hz
Node C: 47998.5 Hz
```

This is required to validate AoO clock compensation and buffering.

Deterministic simulations must be reproducible using fixed random seeds.

## 8.3 Simulated network

Implement a packet delivery scheduler between nodes.

Inject:

- Base network delay.
- Random jitter.
- Packet loss.
- Burst loss.
- Packet duplication.
- Packet reordering.
- Bandwidth limits.
- Congestion.
- Different clock rates.

Use actual AoO encoding/decoding and stream logic.

The simulated network must replace the socket transport boundary, not the AoO protocol implementation.

If the selected AoO API cannot be driven cleanly with virtual time and packet delivery, document that limitation and add the smallest required adapter.

Do not silently fall back to a fake AoO transport.

## 8.4 Network integration mode

Provide a second mode using real UDP sockets.

Examples:

- Two simulated nodes over localhost.
- Four independent node processes.
- Simulated node communicating with a real Audio Node.
- Real LAN connectivity.

This mode is not deterministic.

Use it to validate real socket behavior and interoperability.

## 8.5 Simulation scenarios

Implement scenario fixtures.

### Scenario A — Two Nodes

```text
Node A
Guitar WAV -> RTNeural -> AoO
                         |
                         v
Node B
AoO -> AudioBus -> Output WAV
```

### Scenario B — Four-Piece Band

```text
Node A: Guitar
Node B: Bass
Node C: Keyboard audio
Node D: Monitor

A, B, C -> AoO -> D

Node D mixes all three streams.
```

### Scenario C — Remote Studio

```text
Studio A <---- AoO ----> Studio B
```

Include simulated WAN delay, jitter, packet loss and independent sample clocks.

### Scenario D — Stress Test

Simulate:

- 8 incoming mono streams.
- 16 incoming mono streams.
- RTNeural enabled.
- Convolution enabled.
- Preset changes.
- Network interruptions.

Report logical correctness and simulated resource costs.

Do not claim these stream counts are supported on real ESP32-P4 until measured.

## 8.6 UI simulator

Application:

`apps/ui_sim`

Use:

- LVGL 9.
- Desktop window backend (Pugl).
- Same screens as embedded firmware.

Support:

- Mouse as touch.
- Simulated encoder commands.
- Preset selection.
- Mode selection.
- Room selection.
- Volume changes.
- Network status simulation.

The UI simulator should be able to connect to the actual native node simulator.

It must also support screenshot tests.

## 8.9 Desktop plugin

`platforms/plugin`: the same node in a DAW, as a CLAP wrapped into VST3 and Audio Unit v2 by clap-wrapper (no JUCE).

- The guitar chain runs at the package rate (48 kHz); the host's rate is converted on both sides and the delay is reported to the host.
- Presets, models and impulse responses come from the user's package folder (`~/Library/Application Support/Audio Node` on macOS, `%APPDATA%\\Audio Node` on Windows; not Documents, which macOS denies to sandboxed Audio Unit hosts), shared with the standalone node.
- The project keeps the active preset, its unsaved edits and the levels.
- The editor is the LVGL UI in a child view of the host's window (Pugl); several instances and editors can be open at once.
- Not yet: rooms (no network in the plugin), parameters the host can automate, Windows verification, signing and notarization.

## 8.8 Desktop standalone node

Applications and platform layer:

`apps/desktop` (`audio-node`), `platforms/desktop`

A real node on a computer, without the virtual scheduler or the simulator:

- Audio: one duplex device (miniaudio: CoreAudio on macOS) whose callback is the audio thread; capture and playback share one clock.
- Network: a real UDP socket driven by its own network thread, with a real monotonic clock.
- Control: the UI thread submits commands; a service thread runs the card player's decoder and the tuner analysis, and collects retired objects.
- UI: the same LVGL screens in a native window (Pugl + OpenGL, resizable, touch = mouse), or headless. The same window layer is meant to
  host the UI inside a plugin view later (Pugl embeds a view in a host window).
- Package, presets, settings and metrics are the same as on the device; `ui-sim` stays the multi-node simulator and uses the same audio backend.

Status:

- macOS: implemented and tested with loopback UDP between two nodes; latency figures come from the buffer sizes (ASSUMED) until measured.
- Windows: not a target yet. Known work: Winsock in the UDP socket, MSVC build, WASAPI through miniaudio, CI, optional ASIO.
- Devices are chosen in Settings (Audio devices: output, input or none, input channel) and remembered on the computer; the command line can override them.

## 8.7 ESP32-P4 emulator

Secondary simulation layer.

Use Espressif's ESP32-P4 emulator where supported.

Goals:

- Boot actual ESP-IDF firmware.
- Execute actual FreeRTOS.
- Exercise task scheduling.
- Exercise supported emulated networking.
- Test device startup and application state.
- Validate control-plane behavior.

I2S/DMA and the selected audio codec may not be completely emulated.

Initially, use a simulated audio device at the platform-driver boundary.

A faithful codec/I2S/DMA emulator is a separate development milestone.

Do not confuse emulator execution time with actual CPU cycle timing.

---

# 9. Performance Simulation and Calibration

The simulator must include an explicit performance model.

It must distinguish:

1. Functional correctness.
2. Estimated computational cost.
3. Actual measured hardware performance.

These are not interchangeable.

## 9.1 Offline computational estimates

For each DSP processor, report:

- Operations per sample.
- MAC count where applicable.
- Estimated cycles per sample.
- Estimated cycles per block.
- Working memory.
- Model/IR memory.
- Worst-case algorithmic latency.

For RTNeural LSTM:

Include:

- Model input size.
- Hidden units.
- Number of layers.
- Gate operations.
- Matrix multiplications.
- Activation function cost.
- Recurrent state memory.

Cross-compile release builds for ESP32-P4.

Inspect generated RISC-V assembly when useful.

Do not equate FLOPS or MAC counts directly with CPU cycles.

Include memory access and cache effects in the uncertainty model.

## 9.2 Simulated timing model

Represent each stage with configurable cost parameters.

Examples:

```text
adc_group_delay_us
input_dma_delay_us
dsp_cycles_per_block
network_processing_us
network_transport_us
jitter_buffer_us
output_dma_delay_us
dac_group_delay_us
```

Model pipelined stages properly.

Do not blindly sum delays that overlap.

Produce:

- End-to-end simulated latency.
- Latency distributions.
- CPU occupation.
- Deadline misses.
- Packet loss effects.
- Buffer underruns.

Every report must identify whether the data is simulated, estimated or physically measured.

## 9.3 Physical calibration

When actual ESP32-P4 boards are available:

- Measure ADC/DAC round-trip latency.
- Measure DSP cycles.
- Measure LSTM cycles per block.
- Measure convolution cycles.
- Measure Ethernet/AoO processing overhead.
- Measure RAM/PSRAM contention.
- Measure FreeRTOS scheduling delays.
- Measure I2S underruns.
- Measure multi-stream stress behavior.

Use:

- CPU cycle counters.
- GPIO timing markers.
- Logic analyzer.
- Audio interface or oscilloscope for analog measurements.
- Network packet captures.
- Trace buffers.
- FreeRTOS tracing where practical.

Calibrate the simulator using the measured distributions.

A physically calibrated model should reproduce the observed behavior within documented tolerances.

Calibration parameters should be versioned by:

- Board revision.
- Firmware commit.
- ESP-IDF version.
- Clock frequency.
- Compiler flags.
- Codec.
- DSP configuration.

The simulator cannot guarantee unseen silicon behavior merely because it has been calibrated.

## 9.4 Primary performance acceptance criteria

Initial development targets:

- No unexpected allocations in audio callbacks.
- No blocking operations in audio callbacks.
- Stable 48 kHz processing.
- Bounded stream queues.
- No audio feedback loops.
- Sustained RTNeural processing within measured deadlines.
- Instrumentation of P99/P99.9 processing time.
- Significant CPU margin under representative load.

Planning target:

Audio DSP should normally consume no more than 60% of its assigned CPU core budget.

This target is provisional.

Actual acceptable utilization must be established experimentally.

Low analog latency is a goal, not a proven hardware characteristic.

---

# 10. Configuration Generator (TO BE DONE LATER ONE< WE DONT NEED IT NOW)

Application:

`tools/config-generator`

Use TypeScript.

Create a browser-based application that generates ready-to-use Audio Node configuration ZIP files.

No account or cloud service should be required for basic configuration.

Private model files and presets should remain on the user's computer unless explicitly uploaded.

## 10.1 Generator features

Support:

- Device name.
- Operating mode.
- Audio input/output selection.
- Default preset.
- Preset list.
- AoO room.
- Room auto-join.
- Network stream subscriptions.
- Monitor mix.
- RTNeural model selection.
- Cabinet IR selection.
- Output gain.

## 10.2 Multi-device configuration

The generator should support creating a project containing several Audio Nodes.

Example:

```text
Rehearsal Project
|
|-- Guitar Node A
|-- Guitar Node B
|-- Audio Node C
`-- Monitor Node D
```

Each device receives its own configuration package.

Shared room identifiers and routing definitions must be validated together.

## 10.3 Validation

Use versioned schemas.

Validate:

- Required fields.
- Resource references.
- Model compatibility.
- IR compatibility.
- Audio routing.
- Unique IDs.
- Package size limits.
- Compatibility with firmware capabilities.

Provide understandable error messages.

Use a deterministic ZIP format where practical.

---

# 11. Firmware Platform

Application:

`apps/firmware_esp32p4`

Use ESP-IDF and FreeRTOS SMP.

The firmware integrates the portable libraries.

## 11.1 Platform responsibilities

Implement hardware-specific components for:

- Audio codec configuration over I2C.
- I2S input/output.
- DMA buffer management.
- Ethernet and lwIP.
- microSD.
- NVS.
- LCD display.
- Touchscreen.
- CPU timing.
- Firmware startup.
- Firmware updates.

Platform-specific code must remain outside the portable DSP libraries.

## 11.2 Boot flow

```text
Power On
   |
   v
Initialize Hardware
   |
   v
Initialize Codec / I2S
   |
   v
Initialize Ethernet
   |
   v
Read Configuration
   |
   v
Validate Models / IR
   |
   v
Prepare Audio Graph
   |
   v
Start Audio Processing
   |
   v
Connect AoO Room
   |
   v
Run UI / Control Services
```

Network failure must not prevent local guitar processing and monitoring.

## 11.3 Failure behavior

Define clear behavior for:

- Missing SD card.
- Invalid configuration.
- Failed model loading.
- Ethernet disconnection.
- Missing AoO peers.
- Audio underrun.
- Insufficient memory.
- Display failure.

Maintain a last-known-good configuration.

The UI must never be required for the audio engine to function.

---

# 12. Security and Stability

All externally supplied data must be validated.

This includes:

- JSON configuration.
- ZIP packages.
- RTNeural models.
- WAV impulse responses.
- Network messages.
- HTTP configuration requests.

Bound:

- Stream counts.
- Buffer sizes.
- Model sizes.
- IR lengths.
- Total memory consumption.
- Package extraction size.
- Configuration complexity.

Control APIs must require appropriate authentication or pairing.

Do not permit unauthenticated remote gain or preset changes.

Do not load arbitrary executable plugins in V1.

Audio safety:

- Smooth sudden volume changes.
- Avoid large pops during preset switching.
- Handle lost input with silence or controlled fades.
- Prevent positive feedback through routing loops.
- Keep output levels within safe configured bounds.

---

# 13. Build System

Use CMake for portable code.

Use ESP-IDF's component build system for the firmware, integrating the shared C++ libraries through components.

Do not duplicate source files just to satisfy two different build environments.

Document a reproducible toolchain.

Pin third-party dependency versions.

Expected native workflow:

```bash
cmake --preset host            # build/host (also: asan, eigen; every build lives under build/)
cmake --build --preset host
ctest --preset host
```

Expected simulator usage once implemented:

```bash
audio-node-sim \
  --scenario tests/scenarios/two-nodes.json \
  --out results/two-nodes
```

Expected ESP-IDF workflow:

```bash
cd apps/firmware_esp32p4

idf.py set-target esp32p4

idf.py build

idf.py flash monitor
```

Commands in project documentation must match actual generated targets and executables.

---

# 14. Tests and Continuous Integration

Run host CI on macOS and Linux.

Required test categories:

### Unit tests

- Audio mixing.
- Gain smoothing.
- DSP utilities.
- Control commands.
- Configuration validation.
- Routing validation.

### Integration tests

- AoO sender/receiver.
- Bidirectional audio.
- Multistream reception.
- RTNeural + IR chain.
- Preset changes.
- Room joins/leaves.

### Simulation tests

- Packet loss.
- Jitter.
- Clock drift.
- Network disconnections.
- Queue underruns.
- Reconnect behavior.
- Multi-node monitoring.

### Golden audio tests

- Silence.
- Impulses.
- Sine waves.
- Guitar recordings.
- Distorted guitar recordings.
- Preset changes.

### UI tests

- Screen rendering.
- Preset selection.
- Room selection.
- Volume adjustment.
- Screenshot regression.

### Safety tests

- Invalid configurations.
- Corrupted packages.
- Oversized models.
- Malformed network data.
- Invalid routing graphs.

Use AddressSanitizer and UndefinedBehaviorSanitizer on supported host builds.

Keep firmware compilation in CI as a separate target.

---

# 15. Implementation Milestones

Implement in the following order.

## M0 — Modular architecture

Deliver:

- Repository structure.
- CMake targets.
- Portable interfaces.
- Domain state.
- AudioBus skeleton.
- Basic DSP library.
- Metrics skeleton.
- Native fake audio device.
- Initial unit tests.

Acceptance:

All portable libraries compile on macOS/Linux.

No JUCE dependency.

No MIDI subsystem.

No hardware dependency in the core.

## M1 — Native AoO simulation

Deliver:

- Working AoO integration.
- Virtual audio clocks.
- WAV input/output.
- Two simulated nodes.
- Bidirectional audio.
- Multiple incoming streams.
- Simulated network delay and loss.

Acceptance:

Two nodes exchange actual PCM audio through the real AoO library.

A receiver can mix independent remote sources.

Simulation is reproducible.

## M2 — Guitar engine

Deliver:

- RTNeural integration.
- LSTM model loading.
- Neural amplifier processor.
- Cabinet IR.
- Gain and bypass.
- Golden audio tests.
- Operation and memory estimates.

Acceptance:

A guitar WAV can pass through RTNeural and the IR processor and produce a validated output WAV.

No allocation takes place inside the audio callback.

## M3 — Modes and configurations

Deliver:

- Guitar mode.
- Audio mode.
- Monitor mode.
- Jam mode.
- JSON schemas.
- Configuration validation.
- ZIP package loading.
- Safe preset changes.

Acceptance:

Modes are changed through configuration without rebuilding the firmware.

## M4 — UI simulation

Deliver:

- LVGL 9 interface.
- Desktop window simulator (Pugl).
- Home screen.
- Preset list.
- Room selection.
- Volume control.
- UI command dispatch.
- Screenshot tests.

Acceptance:

UI simulator can control a native Audio Node instance.

UI is not part of the real-time DSP path.

## M5 — ESP32-P4 firmware

Deliver:

- ESP-IDF project.
- FreeRTOS tasks.
- Ethernet initialization.
- AoO integration.
- Configuration loading.
- Audio device adapter.
- Basic hardware status display.

Acceptance:

The firmware compiles for ESP32-P4.

The supported emulator can be used for functional smoke tests.

Unsupported physical peripherals are explicitly documented.

## M6 — Hardware audio integration

Deliver:

- Codec driver.
- I2S/DMA operation.
- Stereo output.
- Full-duplex audio.
- Local monitoring.
- Ethernet audio transport.
- Physical performance measurements.

Acceptance:

Two actual boards exchange audio.

Audio deadlines and underruns are measured.

Measured CPU costs are recorded.

## M7 — Calibration and optimization

Deliver:

- Hardware-calibrated simulation.
- RTNeural performance optimization.
- IR performance optimization.
- Improved memory placement.
- Multistream capacity benchmarks.
- Latency characterization.
- Stability tests under sustained load.

Acceptance:

Simulator timing estimates are compared against real measurements with documented uncertainty.

No unsupported performance claims.

---

# 16. First Demonstration Goal

The first meaningful demonstration should be:

```text
Node A
Guitar WAV
   |
   v
RTNeural LSTM
   |
   v
Cabinet IR
   |
   v
AoO Source
   |
   v
Simulated Network
   |
   v
AoO Sink
   |
   v
AudioBus Mixer
   |
   v
Node B Output WAV
```

Then extend to:

```text
Node A: Guitar
Node B: Bass
Node C: Keyboard audio
Node D: Personal Monitor

All nodes communicate through AoO.

Node D receives and mixes
multiple independent streams.
```

This demonstration must use real shared libraries, not a separately implemented mock audio stack.

Collect:

- Output audio.
- Processing times.
- Estimated cycle costs.
- Network packet statistics.
- Buffer occupancy.
- Latency distribution.
- Underruns.
- Reproducible simulation reports.

---

# 17. Definition of Done

V1 engineering foundation is complete when:

1. The modular C++ libraries compile natively.
2. RTNeural runs inside the real shared guitar-processing library.
3. AoO can send and receive real PCM streams.
4. AudioBus can mix multiple incoming network sources.
5. Native deterministic simulation works without hardware.
6. The simulator reports meaningful timing and packet metrics.
7. LVGL runs in a desktop simulator using the shared device state.
8. JSON configuration and ZIP packages are validated.
9. ESP32-P4 firmware builds using the same shared core.
10. The real-time path does not allocate, block on network I/O or perform filesystem operations.
11. Missing network connectivity does not stop local monitoring.
12. Physical latency and CPU performance remain explicitly unverified until measured on real hardware.

---

# 18. Instructions for Cursor

Treat this specification as the architectural contract.

Before implementing large features:

1. Produce the proposed CMake dependency graph.
2. Identify public interfaces between libraries.
3. Identify external dependencies and versions.
4. Identify hardware assumptions that cannot yet be verified.
5. Keep a working native build throughout development.

Implement milestones sequentially.

Start with M0, then M1.

Do not build UI, USB or hardware-specific drivers before the foundational native simulation is working.

Do not create placeholder implementations and describe them as functional.

Do not rewrite AoO or RTNeural.

Do not introduce JUCE into shared libraries.

Do not create a MIDI library or keyboard-mode implementation.

Every milestone must end with:

- Summary of implemented changes.
- Actual build commands executed.
- Test results.
- Known limitations.
- Performance assumptions.
- Next milestone.

Prioritize working, testable, reusable software over speculative abstractions.

---

# 19. Reference Projects

RTNeural:
https://github.com/jatinchowdhury18/RTNeural

AoO:
https://aoo.iem.sh/

ESP-IDF:
https://github.com/espressif/esp-idf

ESP32-P4 emulator:
https://github.com/espressif/esp-emulator

LVGL:
https://github.com/lvgl/lvgl

LVGL simulator:
https://docs.lvgl.io/master/details/integration/pc-simulator.html

---

# Final Architectural Principle

Audio Node must be designed as a portable real-time audio system first, and an ESP32-P4 firmware second.

The firmware, native simulator and future software integrations must share the same C++ audio, DSP, routing, networking and configuration libraries.

The ESP32-P4 remains the primary hardware target.

Simulation is mandatory.

Instrumentation is mandatory.

Hardware calibration is mandatory before claiming real-world latency or capacity.

The result should be a standalone audio appliance that works immediately after flashing and configuration, without requiring a general-purpose operating system.
