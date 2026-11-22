<p align="center">
  <img src="assets/jamzero-logo.svg" alt="JamZero" width="360">
</p>

<p align="center">
  <b>Your whole rig, everywhere. Your band, one cable away.</b>
</p>

<p align="center">
  Pedal · Plugin · App &nbsp;—&nbsp; open source, MIT
</p>

---

JamZero is a complete guitar rig: neural amp captures, cabinets, drives, pitch effects, delays, stereo reverbs, a tuner and a backing-track
player. It also puts you in a room with your bandmates over the network, so you can rehearse together without sharing a building.

**One rig, three ways to play it:**

- 🎛️ **On stage, as a pedal.** It boots straight into your sound: no laptop, no drivers, just a touchscreen, an Ethernet jack and a microSD card.
- 🎚️ **In the studio, as a plugin.** CLAP, VST3 and Audio Unit, with the pedal's own touch interface as its editor.
- 💻 **At home, as an app.** Plug in your audio interface and play, or join a jam room.

Same engine, same screens, same preset files everywhere: build a sound on one and take it to the others, because it is the same code.
No subscription, no account, no cloud: rooms run on your local network without any server.

### Where each one stands

| Product | What it is | Status |
| --- | --- | --- |
| **ESP32-P4 device** | A standalone pedal and network node: Waveshare ESP32-P4-ETH, custom ES8388 audio shield, touchscreen, Ethernet, microSD. No computer needed. | Firmware builds and passes the ESP32-P4 emulator; live I2S audio has not run on the board yet. |
| **Plugin** | CLAP, VST3 and Audio Unit for your DAW, with the same touch UI as its editor. | Validated with `auval` and the VST3 validator on macOS; Windows not verified. |
| **Standalone app** | The node and its UI on your computer's audio interface, with real UDP networking. | macOS; Windows not started. |

## Features

**Amps and cabinets**
- [Neural Amp Modeler](https://github.com/sdatkinson/neural-amp-modeler) A2 captures (`.nam`), running right on the ESP32-P4 pedal, not just
  on your computer.
- [RTNeural](https://github.com/jatinchowdhury18/RTNeural) LSTM models.
- FIR amp profiles, similar to Kemper profiles (our own format, not Kemper files), with 20 live knobs: gain, EQ, presence, volume, sag,
  pick, cabinet shifts and more.
- Cabinet impulse responses with partitioned FFT convolution.

**Effects** (up to four before and four after the amp, reorderable)
- Pitch: a two-voice whammy and harmonizer, and a step pitch sequencer.
- Drive: Fuzz Factory, a transient circuit simulation.
- Delay: Single, Dual, TwoTap, Serial TwoTap and Rhythm, sharing modulation, flutter, grit, ducking, swell, reverse, infinity and freeze.
- Reverb: Reverb, Ambience and Spring (after J. Parker's efficient dispersion structures), all three in stereo.
- Noise gate, three-band EQ, input trim and output level.

**Playing and jamming**
- Chromatic tuner.
- MP3 backing-track player.
- Four modes: Guitar, Audio, Monitor and Jam.
- Rooms over [AoO](https://aoo.iem.sh/) (Audio over OSC), with per-stream levels and local monitoring that never goes through the network.

**Presets and library**
- Presets are plain JSON files in a folder: edit, save and clone them on the device or on the computer.
- Drop `.nam`, `.json` and `.wav` files into the package folders and they show up in the library.

## Getting started

Requirements: CMake 3.20 or newer and a C++17 compiler (Apple Clang on macOS). All other dependencies are vendored in `third_party/`.

```sh
cmake --preset host
cmake --build --preset host
ctest --preset host
```

Run the standalone app with the example package:

```sh
build/host/apps/desktop/jamzero --package tests/fixtures/packages/guitarist
```

Build the plugins (they land in `build/host/plugins/`; add `-DJAMZERO_PLUGIN_INSTALL=ON` to copy them into your plugin folders):

```sh
cmake --build --preset host --target jamzero_plugin_all
```

Try the touch UI against simulated band members:

```sh
build/host/apps/ui_sim/ui-sim              # 640x480 window, the mouse is your finger
build/host/apps/ui_sim/ui-sim --audio      # also play it through your speakers
```

ESP32-P4 firmware in the emulator (needs ESP-IDF 6.1 and `esp-emu`):

```sh
. $IDF_PATH/export.sh
cd platforms/esp32p4 && ./run_emu.sh
```

The plugin and the standalone app share a user package (presets, models, impulses, tracks) in `~/Library/Application Support/JamZero`
on macOS.

## Repository

```text
libs/         portable libraries: audio bus, DSP, guitar chain, AoO networking, config, tuner, player, UI (LVGL 9), metrics
platforms/    esp32p4 (ESP-IDF), desktop (miniaudio, sockets, window), plugin (CLAP + clap-wrapper), sim (virtual devices and network)
apps/         desktop app, UI simulator, scenario simulator, UDP peer for the emulator
tests/        unit, integration, scenarios, fixtures
third_party/  AoO, RTNeural, LVGL, miniaudio, Pugl, clap, clap-wrapper, VST3 SDK, AudioUnitSDK, minimp3, pffft, doctest, nlohmann/json
```

[AGENTS.md](AGENTS.md) is the project's single technical document: architecture, real-time rules, how each feature works and what has
(and has not) been measured.

## Honest numbers

Every figure in this project says where it comes from: measured on a Mac, measured on the ESP32-P4 emulator, or estimated by the cost model
(marked ASSUMED). Nothing has been measured on the ESP32-P4 board yet, so the device's latency and CPU headroom are not claims.

## Acknowledgements

Built on [AoO](https://aoo.iem.sh/), [RTNeural](https://github.com/jatinchowdhury18/RTNeural), [LVGL](https://lvgl.io/),
[miniaudio](https://miniaud.io/), [Pugl](https://github.com/lv2/pugl), [CLAP](https://github.com/free-audio/clap) and
[clap-wrapper](https://github.com/free-audio/clap-wrapper), [minimp3](https://github.com/lieff/minimp3) and
[pffft](https://github.com/marton78/pffft). The NAM engine is checked against
[NeuralAmpModelerCore](https://github.com/sdatkinson/NeuralAmpModelerCore). The spring reverb follows J. Parker, *Efficient Dispersion
Generation Structures for Spring Reverb Emulation*, EURASIP Journal on Advances in Signal Processing, 2011.

## License

JamZero is released under the [MIT License](LICENSE). The libraries in `third_party/` keep their own licenses (BSD, MIT, ISC, Apache 2.0,
CC0 or public domain; see `third_party/VERSIONS.txt` and each folder).
