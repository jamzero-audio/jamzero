# AGENTS.md

Audio Node firmware: a low-latency guitar/audio node (ESP32-P4 + custom ES8388 shield) with a native simulator.
`SPECS.md` is the architectural contract; read the relevant section before a large change.

## Conventions

- Code and comments are in English, even if the conversation is in French.
- Use one-line comments, especially for function descriptions.
- Do not create README or explanation markdown files for a feature (this file is the exception, requested explicitly).
- Do not build UI, USB or other hardware-specific code before the native simulation covers it.
- Never describe a placeholder as functional. Label unmeasured numbers as ASSUMED in the code.
- Do not rewrite AoO or RTNeural, do not put JUCE in shared libraries, no MIDI library.
- Implement milestones in order. M4 UI simulation, the rest of M6 and M7 are not started unless asked.
- Finish a milestone or feature with: what changed, the build commands actually run, test results, known limitations,
  performance assumptions, next step.

## Layout

- `libs/`: portable libraries (no platform includes). `audio_core` (audio interfaces), `audio_device` (ES8388 driver, shield, I2S adapter),
  `audiobus`, `dsp`, `guitar`, `domain`, `config`, `metrics`, `network_aoo`, `node_runtime`, `testkit`.
- `platforms/host/`: native implementations (virtual devices, simulated network, ES8388 + analog board model in `board/`).
- `platforms/esp32p4/`: ESP-IDF project (platform layer only; the portable libs are pulled in by its CMake).
- `apps/`: `node_sim` (scenario simulator), `udp_peer` (remote node process), `config_tool`, `guitar_tool`.
- `tests/`: `unit`, `integration`, `scenarios` (JSON for the simulator), `fixtures`.
- `third_party/`: AoO (develop branch), RTNeural, etc. Do not edit.

Dependencies point one way: platforms depend on libs, libs never depend on platforms.
Hardware access goes through the interfaces in `libs/audio_core` and `libs/audio_device/include/audionode/device/platform.hpp`.

## Real-time rules (SPECS 6.4)

In the audio hot path: no heap allocation, no blocking mutex, no filesystem, no sockets, no logging,
no JSON parsing, no model loading, no UI updates, no unbounded loops, no waiting on another task.
Prepare every resource before processing starts.

## Build and test

Host build and tests:

```sh
cmake -S . -B build-host && cmake --build build-host -j8
ctest --test-dir build-host
```

Sanitizers (run over new tests before committing): `cmake -S . -B build-asan -DAUDIONODE_SANITIZE=ON`, then build and `ctest --test-dir build-asan`.

Scenario simulator: `build-host/apps/node_sim/audio-node-sim <scenario.json>` (examples in `tests/scenarios/`).

ESP32-P4 (needs ESP-IDF 6.1 and `esp-emu`):

```sh
. $IDF_PATH/export.sh
cd platforms/esp32p4 && ./run_emu.sh   # builds, runs in the emulator, prints AUDIONODE_P4_RESULT PASS/FAIL
```

- The emulator has no I2S: audio stays synthetic there, the ES8388 is a register-file I2C device (`--i2c-dev 0:0x10`).
- Live I2S audio is behind `CONFIG_AUDIONODE_REAL_I2S` (default off); it compiles but has not run on hardware.
- The emulator build is slow (about 100 s); use the host tests for fast iteration.

## Audio shield

- Hardware definition lives in `/Users/baptistejamin/projects/pedal/board` (tscircuit): ES8388 at I2C 0x10, I2C on GPIO7/8,
  I2S on GPIO14 to 18, LINE_MODE on GPIO20 (high = line, low = instrument).
- The board model numbers come from the ngspice report in that repository; keep them in sync when the board changes.
- Codec ADC/DAC delays and the I2S block latency are assumptions until measured on hardware (M6).

## Git

- Commit in logical units (portable code and host model, then the ESP32-P4 platform side).
- Build outputs (`build*/`, `sim-out/`, `platforms/esp32p4/build`) are git-ignored.
