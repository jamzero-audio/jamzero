<p align="center">
  <img src="assets/jamzero-logo.svg" alt="JamZero" width="360">
</p>

<p align="center">
  <b>Your whole rig, everywhere. Your band, one cable away.</b>
</p>

<p align="center">
  Pedal · Plugin · App &nbsp;—&nbsp; open source, MIT
</p>

<p align="center">
  <img src="assets/jamzero-pedal.jpg" alt="The JamZero pedal: a speckled white case with a touchscreen showing the effects chain (3D render)" width="800">
</p>

<p align="center">
  <img src="assets/jamzero-app-mac.png" alt="The JamZero app in a window on a Mac: the effects chain, with the amp's settings under it" width="800">
</p>

<p align="center">
  <b>Download the app and the plugins:</b>
  <a href="https://github.com/jamzero-audio/jamzero/releases/latest/download/JamZero-macos.zip">Mac</a> /
  <a href="https://github.com/jamzero-audio/jamzero/releases/latest/download/JamZero-windows.zip">Windows</a> /
  <a href="https://github.com/jamzero-audio/jamzero/releases/latest/download/JamZero-linux-amd64.deb">Linux (.deb, app only)</a> /
  <a href="https://github.com/jamzero-audio/jamzero/releases/latest/download/JamZero-linux-arm64.deb">Linux ARM</a>
</p>

---

JamZero is a complete guitar rig: neural amp captures, cabinets, drives, pitch effects, delays, stereo reverbs, a tuner, a backing-track
player and a recorder. It also puts you in a room with your bandmates over the network, so you can rehearse together without sharing a building.

**One rig, three ways to play it:**

- 🎛️ **On stage, as a pedal.** It boots straight into your sound: no laptop, no drivers, just a touchscreen, an Ethernet jack and a microSD card.
- 🎚️ **In the studio, as a plugin.** CLAP, VST3 and Audio Unit, with the pedal's own touch interface as its editor.
- 💻 **At home, as an app.** Plug in your audio interface and play, or join a jam room.

Same engine, same screens, same preset files everywhere: build a sound on one and take it to the others, because it is the same code.
No subscription, no account: rooms run on your local network without any server, and across the Internet through a small room server
(NAT traversal only: the audio goes straight from player to player).

### Why JamZero

- 🤖 **Ask an AI for the sound you want.** *"Hey Claude, tune JamZero so I can play I Want to Break Free by Queen."* Presets are plain text
  files and the code is open, so an AI assistant on your computer can write the preset for you, and even build an effect that is missing.
  That is how we recreated sounds as advanced as the synth-like, sequenced guitar of *Map of the Problematique* by Muse.
- 👂 **No need to be a sound engineer.** Start from a ready-made amp, or describe what you want to hear, then adjust a few knobs.
- 💸 **A great sound for everybody.** The pedal is designed to cost less than 100 USD, and needs neither a computer nor an audio interface.
- 🔌 **Plug and play.** The pedal is ready to play 5 seconds after you plug it in. A kit at under 100 USD is on its way: nothing to
  solder. *(Coming soon.)*
- 🌍 **Play with your friends, wherever they are.** Make a room, share its code and jam, next door or across the Internet.

### Where each one stands

| Product | What it is | Status |
| --- | --- | --- |
| **ESP32-P4 device** | A standalone pedal and network node: Waveshare ESP32-P4-ETH, custom ES8388 audio shield, touchscreen, Ethernet, microSD. No computer needed. | Runs on the board: live guitar through the shield, touchscreen, recording to microSD, rooms between boards on a cable, a LAN or across the Internet. |
| **Plugin** | CLAP, VST3 and Audio Unit for your DAW, with the same touch UI as its editor. | Validated with `auval` and the VST3 validator on macOS; on Windows it builds and passes its tests, not tried in a DAW yet. |
| **Standalone app** | The node and its UI on your computer's audio interface, with real UDP networking. | macOS; on Windows it starts in CI, not tried with a sound card yet; on Linux a Debian package (`cmake --preset linux`), not tried with a sound card yet. |
| **Web engine** | `@jamzero/engine`: the node in WebAssembly, for a site that plays a preset, with or without the pedal's screens. | Checked in headless Chrome and Firefox on macOS; no rooms in a browser. On npm. |

## Claim your free pedal

We are giving some pedals away. You qualify if:

- 🎸 **You are Matthew Bellamy, The Edge or Brian May.** No proof needed, a short solo will do. (Matt: we had a go at *Map of the Problematique*,
  please be kind. Brian: same with *I Want to Break Free*. The Edge: we have delays. Many delays.)
- 🛠️ **You worked on a project JamZero is built on or plays with**: AoO, Neural Amp Modeler, TONE3000, LVGL, and everyone in the
  [acknowledgements](#acknowledgements). You did the hard part; the least we can do is send you the box it ended up in.
- 📹 **You have a YouTube channel and want to show it off**: a remote jam, a review, an AI-made preset gone wonderfully wrong. Say what you
  really think of it, even if the drummer is late. (It is not the network. It is the drummer.)

**How to claim:** [open an issue](../../issues/new?title=Claim%20my%20free%20pedal) or write to
[baptiste@jamzero.audio](mailto:baptiste@jamzero.audio?subject=Claim%20my%20free%20pedal), telling us which one you are. Issues are public, so
keep your postal address for the email. While stocks last, rock stars first.

## Features

**Amps and cabinets**
- [Neural Amp Modeler](https://github.com/sdatkinson/neural-amp-modeler) A2 captures (`.nam`), running right on the ESP32-P4 pedal, not just
  on your computer.
- FIR amp profiles (our own format), with 20 live knobs: gain, EQ, presence, volume, sag, pick, cabinet shifts and more.
- Cabinet impulse responses with partitioned FFT convolution.

**Effects** (up to four before and four after the amp, reorderable)
- Pitch: a two-voice whammy and harmonizer, a step pitch sequencer and a synth sequencer.
- Drive: Centaur, Screamer, Super Drive and Morning Drive (overdrives), Remy Drive and Metal 2 (distortions), Big Fuzz and Round Fuzz, modelled on the circuits of well-known pedals; Treble Booster; Fuzz Maker, a transient circuit simulation (computer only: too heavy for the pedal).
- Delay: Single, Dual, TwoTap, Serial TwoTap, Rhythm and Crystal (reversed and transposed at each repeat), in ms or as a note at a tapped tempo, with a stereo width, sharing modulation, flutter, grit, ducking, swell, reverse, infinity and freeze.
- Reverb: Reverb, Ambience and Spring (after J. Parker's efficient dispersion structures), all three in stereo.
- Mod: Phaser 90 (a simulation of its four-stage JFET circuit, Script and Block versions, one Speed knob), a stereo Chorus, a Tremolo and a Stereo Spread (a different tone on each side).
- Dynamics: Compressor (Intensity, Attack, Volume).
- EQ: an Equalizer to place before or after the amp (Low, Mid, High, Volume, a movable middle and two cuts).
- Noise gate, three-band EQ, input trim and output level.

**Playing and jamming**
- Chromatic tuner.
- MP3 and WAV player (loop, heard by the room too) and recording of what you hear to WAV.
- Three modes: Guitar, Audio and Monitor.
- Rooms over [AoO](https://aoo.iem.sh/) (Audio over OSC), on the local network or across the Internet: make one and share its
  12-character code, up to four musicians seen by their player name, stereo streams, per-stream levels and local monitoring that never
  goes through the network. A room is end-to-end encrypted: its code is the only key, and neither the network nor the room
  server can listen.

**Presets and library**
- Presets are plain JSON files in a folder: edit, save and clone them on the device or on the computer.
- Drop `.nam`, `.json` and `.wav` files into the package folders and they show up in the library.

## Getting started

Prefer a ready-made build? Download the app and the plugins for macOS, or for Windows, from the [Releases](../../releases) page.
The builds are not notarized by Apple yet, so macOS blocks them the first time: `INSTALL.txt` in the zip has the command that allows them.

To build it yourself, `make` lists every command.

**On a Mac** (Xcode command line tools and CMake 3.25 or newer: `brew install cmake`; everything else is in `third_party/`):

```sh
make run        # build and open the app
make install    # install the app, and the CLAP, VST3 and Audio Unit plugins
```

**On the ESP32-P4 pedal** (also `brew install ninja`), with the board plugged in on USB:

```sh
make setup      # once: installs ESP-IDF 6.1 in ~/esp/esp-idf (a few GB)
make flash      # build the firmware and flash the board
```

`make log` shows the board's log. With several boards, add `PORT=/dev/cu.xxx`; `PACKAGE=folder` puts your own presets in the firmware
instead of the 31 default amps of `packages/pedal` (write `PACKAGE = folder` in a `local.mk` file to keep it).

**In a web page** (`brew install emscripten`, Node.js 20 or newer): `make web-demo`, then open http://localhost:8080/demo/.

To try the example presets in the app, start it from the terminal:
`build/host/apps/desktop/JamZero.app/Contents/MacOS/JamZero --package tests/fixtures/packages/guitarist`.

The plugin and the app share the same presets, models, impulses and tracks, in `~/Library/Application Support/JamZero` on macOS.

While the app is open, an AI assistant on the same computer can list the effects and build presets (MCP): `claude mcp add --transport http jamzero http://127.0.0.1:9002/mcp`.

Want to add an effect or fix something? See [CONTRIBUTING.md](CONTRIBUTING.md).

## Acknowledgements

Built on [AoO](https://aoo.iem.sh/), [LVGL](https://lvgl.io/),
[RtAudio](https://github.com/thestk/rtaudio), [Pugl](https://github.com/lv2/pugl), [CLAP](https://github.com/free-audio/clap) and
[clap-wrapper](https://github.com/free-audio/clap-wrapper), [minimp3](https://github.com/lieff/minimp3) and
[pffft](https://github.com/marton78/pffft). The NAM engine is checked against
[NeuralAmpModelerCore](https://github.com/sdatkinson/NeuralAmpModelerCore). The spring reverb follows J. Parker, *Efficient Dispersion
Generation Structures for Spring Reverb Emulation*, EURASIP Journal on Advances in Signal Processing, 2011.

## License

JamZero is released under the [MIT License](LICENSE). The libraries in `third_party/` keep their own licenses (BSD, MIT, ISC, Apache 2.0,
CC0 or public domain; see `third_party/VERSIONS.txt` and each folder). The amp profiles in `packages/pedal` were converted from rigs and captures
made by others and are not covered by the MIT License.
