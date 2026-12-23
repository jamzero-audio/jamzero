// The WebAssembly node in Node.js, on the pedal's default package: presets, effects, audio, preset export and saving
import assert from "node:assert/strict";
import { readdirSync, readFileSync, statSync } from "node:fs";
import { dirname, join, relative, sep } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { createOfflineEngine, JamZeroError, pack, presetFiles, unpack } from "../dist/index.js";

const here = dirname(fileURLToPath(import.meta.url));
const repo = join(here, "..", "..", "..", "..");
const wasm = readFileSync(join(here, "..", "dist", "jamzero.wasm"));

// A package folder as files
function readPackage(folder) {
  const files = {};
  const walk = (dir) => {
    for (const name of readdirSync(dir)) {
      const path = join(dir, name);
      if (statSync(path).isDirectory()) walk(path);
      else files[relative(folder, path).split(sep).join("/")] = new Uint8Array(readFileSync(path));
    }
  };
  walk(folder);
  return files;
}

const pedal = readPackage(join(repo, "packages", "pedal"));
const silentLog = () => {};

// A plucked note: a decaying 110 Hz tone with a little second harmonic, at -12 dBFS
function pluck(seconds, rate) {
  const n = Math.round(seconds * rate);
  const x = new Float32Array(n);
  for (let i = 0; i < n; i++) {
    const t = i / rate;
    x[i] = 0.25 * Math.exp(-2 * t) * (Math.sin(2 * Math.PI * 110 * t) + 0.3 * Math.sin(2 * Math.PI * 220 * t));
  }
  return x;
}

function rms(x, from = 0) {
  let s = 0;
  for (let i = from; i < x.length; i++) s += x[i] * x[i];
  return Math.sqrt(s / Math.max(1, x.length - from));
}

test("a pack keeps every file", () => {
  const back = unpack(pack(pedal));
  assert.deepEqual(Object.keys(back).sort(), Object.keys(pedal).sort());
  for (const path of Object.keys(pedal)) assert.deepEqual(back[path], pedal[path]);
});

test("the pedal package plays, edits and exports a preset", async () => {
  const engine = await createOfflineEngine({ wasm, package: unpack(pack(pedal)), log: silentLog });
  try {
    const { client } = engine;
    assert.equal(engine.sampleRate, 48000);
    assert.equal(client.state.mode, "guitar");
    assert.equal(client.state.presets.length, 17);
    assert.ok(client.description.types.some((t) => t.id === "screamer"));

    await client.selectPreset("fan-super-crunch");
    assert.equal((await client.refresh()).preset, "fan-super-crunch");

    // Past the fade-in of the new graph, the note comes out, finite and below full scale after the limiter
    const out = engine.render(pluck(1.0, engine.sampleRate), { tailSeconds: 0.2 });
    const from = Math.round(0.1 * engine.sampleRate);
    assert.ok(rms(out.left, from) > 1e-3, `output too quiet: ${rms(out.left, from)}`);
    for (const v of out.left) assert.ok(Number.isFinite(v));

    // An edit: amp gain, then a reverb added after the amp
    await client.setParam("amp.gain", 7.5);
    await client.setEffectType("post.1", "reverb");
    await client.setParam("post.1.mix", 40);
    const state = await client.refresh();
    assert.equal(state.modified, true);
    const reverb = state.effects.find((e) => e.address === "post.1");
    assert.equal(reverb.type, "reverb");

    // The preset with its unsaved edits, in the pedal's file format
    const exported = JSON.parse(await client.exportPreset());
    assert.equal(exported.id, "fan-super-crunch");
    assert.equal(exported.model.knobs.gain, 7.5);
    assert.equal(exported.stages.post[0].type, "reverb");

    // Saved as a new preset in the package in memory, which can then be read back
    await client.clonePreset("My Crunch");
    const files = await client.listFiles();
    const saved = files.find((f) => f.path === "presets/Fan/my-crunch.json");
    assert.ok(saved, JSON.stringify(files.map((f) => f.path)));
    const text = new TextDecoder().decode(await client.readFile(saved.path));
    assert.equal(JSON.parse(text).name, "My Crunch");

    // Refusals come back as JamZeroError with the protocol's reason
    await assert.rejects(client.selectPreset("no-such-preset"), (e) => e instanceof JamZeroError && e.reason === "unknown_id");
  } finally {
    engine.dispose();
  }
});

test("every default preset loads and sounds", async () => {
  const engine = await createOfflineEngine({ wasm, package: pedal, log: silentLog });
  try {
    const note = pluck(0.4, engine.sampleRate);
    for (const preset of engine.client.state.presets) {
      await engine.client.selectPreset(preset.id);
      const out = engine.render(note);
      assert.ok(rms(out.left, Math.round(0.1 * engine.sampleRate)) > 1e-3, `${preset.id} is silent`);
    }
  } finally {
    engine.dispose();
  }
});

test("a preset file plays on its own, without a package", async () => {
  const engine = await createOfflineEngine({ wasm, log: silentLog });
  try {
    const { client } = engine;
    const note = pluck(0.4, engine.sampleRate);
    const from = Math.round(0.1 * engine.sampleRate);
    const guitar = (name) => new Uint8Array(readFileSync(join(repo, "tests", "fixtures", "guitar", name)));

    // An amp profile with its knobs and stages
    const amp = JSON.parse(new TextDecoder().decode(pedal["presets/Deez/D4 Lead.json"]));
    amp.model.knobs = { gain: 7 };
    amp.stages = { pre: [{ type: "screamer" }], post: [{ type: "delay_single", params: { time_ms: 350 } }] };
    assert.deepEqual(presetFiles(amp), ["models/Deez/D4 Lead.json"]);
    await client.loadPreset(amp, { "models/Deez/D4 Lead.json": pedal["models/Deez/D4 Lead.json"] });
    const lead = engine.render(note);
    assert.ok(rms(lead.left, from) > 1e-3);
    const state = await client.refresh();
    assert.equal(state.model, "models/Deez/D4 Lead.json");
    assert.equal(state.effects.find((e) => e.address === "pre.1").type, "screamer");
    assert.equal(state.effects.find((e) => e.address === "amp").params.find((p) => p.key === "gain").value, 7);

    // The same as the preset chosen in its package
    const plain = JSON.parse(new TextDecoder().decode(pedal["presets/Deez/D4 Lead.json"]));
    await client.loadPreset(plain);
    engine.render(new Float32Array(48000));
    const alone = engine.render(note);
    const packaged = await createOfflineEngine({ wasm, package: pedal, log: silentLog });
    await packaged.client.selectPreset("deez-d4-lead");
    packaged.render(new Float32Array(48000));
    const chosen = packaged.render(note);
    packaged.dispose();
    assert.ok(Math.abs(rms(alone.left, from) / rms(chosen.left, from) - 1) < 0.01);

    // A NAM model and an impulse response
    await client.loadPreset(
      { schema_version: 1, id: "nam", model: { path: "models/a.nam" }, cabinet: { path: "impulses/c.wav" } },
      { "models/a.nam": guitar("nam_a2_lite.nam"), "impulses/c.wav": guitar("cab_ir_short.wav") },
    );
    assert.ok(rms(engine.render(note).left, from) > 1e-3);

    // Refused with a reason, and what played goes on
    await assert.rejects(client.loadPreset({ schema_version: 1, id: "x", model: { path: "models/none.nam" } }), /none\.nam/);
    await assert.rejects(client.loadPreset({ schema_version: 1, id: "x", stages: { pre: [{ type: "nope" }] } }), /nope|type/);
    await assert.rejects(client.loadPreset("{"));
    assert.equal((await client.refresh()).model, "models/a.nam");
  } finally {
    engine.dispose();
  }
});
