# Contributing to JamZero

JamZero is vibe-coded: most of the code is written with AI coding agents, steered by a human who plays guitar. [AGENTS.md](AGENTS.md) is
the brief those agents work from (architecture, real-time rules, how every feature works and what has been measured). Read it, or point
your own agent at it.

Pull requests are welcome, written by hand or by an agent. New effects are especially welcome: a new drive, a chorus, a phaser, a new
reverb, anything that sounds good.

## What a pull request needs

1. **Tests.** New behavior comes with tests, and the whole suite passes, also under the sanitizers (commands below).
2. **Real listening.** If the change touches the sound, attach short recordings to the pull request: the same guitar part before and after
   your change (a dry DI plus the processed result is ideal), and say what you listened for. Numbers in a test are not enough: an effect
   can pass every check and still sound wrong.
3. **Honest numbers.** Any cost, latency or quality figure says where it comes from (your machine, the ESP32-P4 emulator, or an estimate,
   marked ASSUMED in the code) and goes into `doc/MEASUREMENTS.md`.
4. **The real-time rules.** Nothing in the audio path allocates, locks, logs, touches files or sockets, or waits on another thread
   (see "Real-time" in AGENTS.md).

## Build and test

```sh
make test                            # build everything and run the tests

cmake --preset asan && cmake --build --preset asan && ctest --preset asan   # the same with address and undefined-behavior sanitizers
```

The screenshot tests compare the UI with the images in `tests/fixtures/ui/`. After an intended visual change, regenerate them and look at
them before committing:

```sh
JAMZERO_UPDATE_GOLDEN=1 build/host/tests/integration/test_ui_screens
```

## Recording for a pull request

- **In your DAW:** put the JamZero plugin on a track with a dry guitar recording and bounce it before and after your change.
- **Live:** run the standalone app with your audio interface (`open build/host/apps/desktop/JamZero.app`) and record its output.
- **On the pedal:** use Record in the Player tab to write what you hear to a WAV file on the microSD card (`/JamZero/recordings`).
- **Without a guitar at hand:** `ui-sim --audio --input-wav your-di.wav` plays a recording through the simulated node (window mode).

## Adding an effect

An effect is a stage that can sit before or after the amp. Adding one means:

1. a value in `dsp::StageType` (`libs/dsp/include/jamzero/dsp/stage_effect.hpp`);
2. a class deriving from `dsp::StageEffect` in `libs/dsp` (allocate everything in `prepare`, nothing in `process`);
3. a case in `makeStageEffect` (`libs/dsp/src/stage_registry.cpp`);
4. a row in `kStages` (`libs/guitar/src/effect_table.cpp`) with its parameters, ranges, preset keys and defaults, and its category and
   model name in the same file;
5. its keys in `schemas/preset.schema.json`;
6. tests in `tests/unit/test_stages.cpp` (what it does to a signal, no allocation, bounded output, transparent when its mix is at zero);
7. a short section in AGENTS.md (what it does, what is ASSUMED) and its figures in `doc/MEASUREMENTS.md` (what was measured, where).

The effects already there (`delay_effect.cpp`, `reverb_effect.cpp`, `spring_reverb_effect.cpp`) are good models to start from. A stereo
effect returns `true` from `stereoOutput()`.

## Other tools

```sh
build/host/apps/ui_sim/ui-sim                                   # the touch UI against a simulated band (the mouse is your finger)
build/host/apps/node_sim/jamzero-sim --scenario tests/scenarios/two-nodes.json --out out/   # network scenarios
cd platforms/esp32p4 && ./run_emu.sh                             # the ESP32-P4 firmware in the emulator (ESP-IDF 6.1, esp-emu)
```

## Continuous integration and releases

Every push to `main` and every pull request runs `.github/workflows/ci.yml`: the test suite on macOS, the same under the sanitizers on Linux, and
the ESP32-P4 firmware build (ESP-IDF 6.1). A pull request is reviewed once it is green.

To publish a release:

1. set the new version in `project(jamzero VERSION x.y.z)` in `CMakeLists.txt` and commit it;
2. tag that commit `vx.y.z` and push `main` and the tag.

`.github/workflows/release.yml` then waits for the tests of that commit, builds the app and the plugins universal (Apple silicon and Intel), packages them with
`tools/package_macos.sh` and publishes `JamZero-x.y.z-macos-universal.zip` (and `JamZero-x.y.z-windows-x64.zip`, the app and the plugins, from `tools/package_windows.ps1`) on the Releases page. The same package locally:

```sh
cmake --preset release && cmake --build --preset release && tools/package_macos.sh
```

The release is signed and notarized when the repository has the secrets listed at the top of `release.yml` (a Developer ID certificate
and an app-specific password); without them it is unsigned, and its `INSTALL.txt` explains how to open it anyway.

## License

By contributing you agree that your contribution is released under the [MIT License](LICENSE).
