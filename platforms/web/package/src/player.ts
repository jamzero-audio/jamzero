// Plays a guitar through a preset, without any screen: what a play button on a page needs.
//
//   const player = new PresetPlayer({ library: "/jamzero/" });
//   player.on("change", ({ status }) => { ... });
//   button.onclick = () => player.play({ preset: "presets/streets.json", source: "/riffs/streets.mp3" });
//
// Nothing is downloaded nor created before the first play(). One player serves a whole page: a new play() replaces what plays.

import { createJamZero, type JamZero, type JamZeroOptions, type UiOptions } from "./browser.js";
import { decodeUtf8 } from "./utf8.js";
import { fetchFiles, type PackageFiles } from "./package.js";
import { parsePresetFile, presetFiles, type PresetFile } from "./preset.js";

const SAMPLE_RATE = 48000;         // of the node, so of the context
const FADE_SECONDS = 0.01;         // of the guitar when it starts, stops or is replaced
const TAIL_SECONDS = 0.7;          // time constant of the fade of what rings after a stop: a fuzz can whistle for good without a guitar
const IDLE_SUSPEND_MS = 6000;      // the context sleeps this long after a stop (the fade is then at -74 dB)
const MAX_RECORDINGS = 4;          // decoded recordings kept (a minute of mono is 11 MB)

// The dry guitar: a recording (its URL, bytes or samples), a live input (getUserMedia) or a node of the player's context
export type PlayerSource = string | URL | ArrayBuffer | AudioBuffer | MediaStream | AudioNode;

export type PlayerPreset = PresetFile | string | URL;

export type PlayerStatus = "stopped" | "loading" | "playing" | "paused";

export interface PlayerChange {
  status: PlayerStatus;
  // The last preset given to play() or load() (null before)
  preset: PlayerPreset | null;
}

export interface PlayOptions {
  // A preset file: its object, a path of the library ("presets/streets.json"), or a URL ("https://...", "/...", a URL object).
  // None: what is loaded goes on, with what was changed on it
  preset?: PlayerPreset;
  source: PlayerSource;
  // The input of a live interface to take, from 0 (default: the mean of the first two)
  channel?: number;
  // Repeats a recording (default true)
  loop?: boolean;
}

export interface PresetPlayerOptions extends Pick<JamZeroOptions, "wasm" | "workletUrl" | "log"> {
  // The folder the presets, models/ and impulses/ are served from; only the files a preset names are downloaded, once
  library?: string | URL;
  // Library files already in memory (see fetchPack), looked in first
  files?: PackageFiles;
  // A context of the page, at 48 kHz (default: one of its own, asleep while nothing plays)
  context?: AudioContext;
  // Where the sound goes (default: the context's destination)
  destination?: AudioNode;
  // 0 to 1 (default 1)
  volume?: number;
  // Gain of the guitar before the preset, in dB (default 0): interfaces have very different levels
  inputGainDb?: number;
}

interface Playing {
  gain: GainNode;
  input: AudioNode;
  buffer: AudioBuffer | null;  // null: live
  startedAt: number;           // context time of the recording's start
}

export class PresetPlayer {
  private context: AudioContext | null;
  private readonly ownContext: boolean;
  private engine: Promise<JamZero> | null = null;
  private current: JamZero | null = null;
  private master: GainNode | null = null;
  private tail: GainNode | null = null;  // closes after a stop
  private level: number;
  private inputDb: number;
  private readonly meter = new Float32Array(1024);
  private input: { gain: GainNode; analyser: AnalyserNode } | null = null;
  private playing: Playing | null = null;
  private last: { source: AudioBuffer | AudioNode; loop: boolean; channel?: number; offset: number } | null = null;
  private turn = 0;  // raised by each play, pause and stop: an older one still loading then gives up
  private idle: ReturnType<typeof setTimeout> | null = null;
  private disposed = false;
  private change: PlayerChange = { status: "stopped", preset: null };
  private readonly listeners = new Set<(change: PlayerChange) => void>();
  private readonly sent = new Set<string>();  // library files the node already has
  private readonly recordings = new Map<string, Promise<AudioBuffer>>();

  constructor(private readonly options: PresetPlayerOptions = {}) {
    this.context = options.context ?? null;
    this.ownContext = !options.context;
    this.level = clamp(options.volume ?? 1);
    this.inputDb = options.inputGainDb ?? 0;
  }

  get status(): PlayerStatus {
    return this.change.status;
  }
  // The last preset given to play() or load()
  get preset(): PlayerChange["preset"] {
    return this.change.preset;
  }
  // The node behind it, to edit what plays (client.setParam("amp.gain", 7)); null until the first play() has loaded
  get jamzero(): JamZero | null {
    return this.current;
  }
  // Seconds into the recording, and its length; 0 with a live source
  get position(): number {
    const p = this.playing;
    if (p?.buffer && this.context) return this.offsetOf(p, this.context.currentTime);
    return this.last?.offset ?? 0;
  }
  get duration(): number {
    return this.last?.source instanceof AudioBuffer ? this.last.source.duration : 0;
  }

  on(_event: "change", fn: (change: PlayerChange) => void): () => void {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  }

  // Plays the source through the preset, in place of what plays. Call it from a click: browsers refuse sound otherwise.
  // Rejects when a file is missing or the preset refused; a play() replaced or stopped while it loads just resolves.
  async play(options: PlayOptions): Promise<void> {
    if (this.disposed) throw new Error("jamzero: the player was disposed");
    const turn = ++this.turn;
    const context = this.wake();  // before any await: Safari only allows it within the click
    this.silence();
    this.last = null;
    this.set("loading", options.preset ?? this.change.preset);
    try {
      const [source] = await Promise.all([this.readSource(context, options.source), this.put(context, options.preset, turn)]);
      if (turn !== this.turn) return;
      await awake(context);
      if (turn !== this.turn) return;
      this.last = { source, loop: options.loop ?? true, channel: options.channel, offset: 0 };
      this.begin();
    } catch (error) {
      if (turn !== this.turn) return;
      this.rest();
      this.set("stopped");
      throw error;
    }
  }

  // Loads a preset without playing (stops what plays); play() without a preset then plays it
  async load(preset: PlayerPreset): Promise<void> {
    if (this.disposed) throw new Error("jamzero: the player was disposed");
    this.stop();
    const turn = ++this.turn;
    this.set("loading", preset);
    try {
      await this.put(this.wake(), preset, turn);
    } finally {
      if (turn === this.turn) {
        this.rest();
        this.set("stopped");
      }
    }
  }

  // The pedal's own screens in a canvas, on what is loaded: every control works, on what plays
  async openScreen(ui: UiOptions): Promise<void> {
    if (this.disposed) throw new Error("jamzero: the player was disposed");
    const jz = await this.start(this.wake());
    if (this.change.status === "stopped") this.rest();
    await jz.openScreen(ui);
  }
  closeScreen(): void {
    this.current?.closeScreen();
  }

  // Stops the guitar and keeps its place
  pause(): void {
    if (this.change.status !== "playing") return;
    this.turn++;
    if (this.last) this.last.offset = this.position;
    this.silence();
    this.rest();
    this.set("paused");
  }

  // Goes on from where pause() stopped (from a click, as play)
  async resume(): Promise<void> {
    if (this.change.status !== "paused") return;
    const turn = ++this.turn;
    await awake(this.wake());
    if (turn === this.turn) this.begin();
  }

  // Stops the guitar; the echoes and the reverb ring out under a fade of about 3 s
  stop(): void {
    if (this.change.status === "stopped") return;
    this.turn++;
    this.silence();
    if (this.last) this.last.offset = 0;
    this.rest();
    this.set("stopped");
  }

  // 0 to 1, of what is heard
  get volume(): number {
    return this.level;
  }
  set volume(value: number) {
    this.level = clamp(value);
    if (this.master && this.context) this.master.gain.setTargetAtTime(this.level, this.context.currentTime, 0.02);
  }

  // Gain of the guitar before the preset, in dB
  get inputGainDb(): number {
    return this.inputDb;
  }
  set inputGainDb(db: number) {
    this.inputDb = Number.isFinite(db) ? db : 0;
    if (this.input && this.context) this.input.gain.gain.setTargetAtTime(10 ** (this.inputDb / 20), this.context.currentTime, 0.02);
  }
  // The peak of the guitar now, after that gain, 1 = full scale
  get inputPeak(): number {
    if (!this.input) return 0;
    this.input.analyser.getFloatTimeDomainData(this.meter);
    return this.meter.reduce((peak, x) => Math.max(peak, Math.abs(x)), 0);
  }
  // Seconds from the node to the speakers, as the browser tells it; the way in is not in it
  get outputLatency(): number {
    return (this.context?.baseLatency ?? 0) + (this.context?.outputLatency ?? 0);
  }

  // Frees the node (and the context when it is the player's own)
  dispose(): void {
    if (this.disposed) return;
    this.stop();
    this.disposed = true;
    if (this.idle) clearTimeout(this.idle);
    this.listeners.clear();
    this.recordings.clear();
    this.engine?.then((jz) => jz.dispose()).catch(() => {});
    this.master?.disconnect();
    if (this.ownContext) void this.context?.close();
  }

  // The context, awake
  private wake(): AudioContext {
    if (this.idle) clearTimeout(this.idle);
    this.idle = null;
    this.context ??= new AudioContext({ sampleRate: SAMPLE_RATE, latencyHint: "interactive" });
    void this.context.resume().catch(() => {});
    return this.context;
  }

  // Fades out what rings, then lets the own context sleep: the node costs processor time even in silence
  private rest(): void {
    if (this.tail && this.context) this.tail.gain.setTargetAtTime(0, this.context.currentTime, TAIL_SECONDS);
    if (this.idle) clearTimeout(this.idle);
    if (this.ownContext) this.idle = setTimeout(() => void this.context?.suspend().catch(() => {}), IDLE_SUSPEND_MS);
  }

  // The node, made once; a failure can be tried again
  private start(context: AudioContext): Promise<JamZero> {
    if (this.engine) return this.engine;
    const { wasm, workletUrl, log } = this.options;
    const engine = createJamZero(context, { wasm, workletUrl, log }).then((jz) => {
      this.current = jz;
      this.master = new GainNode(context, { gain: this.level });
      this.tail = new GainNode(context);
      const input = { gain: new GainNode(context, { gain: 10 ** (this.inputDb / 20) }), analyser: new AnalyserNode(context, { fftSize: 1024 }) };
      input.gain.connect(input.analyser);
      input.gain.connect(jz.node);
      this.input = input;
      jz.node.connect(this.tail).connect(this.master).connect(this.options.destination ?? context.destination);
      return jz;
    });
    engine.catch(() => {
      this.engine = null;
    });
    this.engine = engine;
    return engine;
  }

  // Puts a preset on the node, unless a later play() took over
  private async put(context: AudioContext, wanted: PlayerPreset | undefined, turn: number): Promise<void> {
    const [jz, preset] = await Promise.all([this.start(context), wanted === undefined ? null : this.readPreset(wanted)]);
    if (!preset) return;
    const files = await this.missingFiles(preset);
    if (turn !== this.turn) return;
    // The song of a preset is not played here, so its sequence has nothing to follow: the sequencers run their own pattern
    const { sequence: _sequence, ...alone } = preset;
    await jz.client.loadPreset(alone as PresetFile, files);
    for (const path of Object.keys(files)) this.sent.add(path);
  }

  private async readPreset(preset: PlayerPreset): Promise<PresetFile> {
    if (typeof preset === "object" && !(preset instanceof URL)) return preset;
    if (typeof preset === "string" && !isUrl(preset)) return parsePresetFile(decodeUtf8((await this.libraryFiles([preset]))[preset]));
    return parsePresetFile(await (await get(preset)).text());
  }

  // The files a preset names that the node does not have yet
  private missingFiles(preset: PresetFile): Promise<PackageFiles> {
    return this.libraryFiles(presetFiles(preset).filter((path) => !this.sent.has(path)));
  }

  private async libraryFiles(paths: string[]): Promise<PackageFiles> {
    const found: PackageFiles = {};
    const wanted: string[] = [];
    for (const path of paths) {
      const bytes = this.options.files?.[path];
      if (bytes) found[path] = bytes;
      else wanted.push(path);
    }
    if (!wanted.length) return found;
    if (!this.options.library) throw new Error(`jamzero: ${wanted.join(", ")}: not in files, and the player has no library to download from`);
    return { ...found, ...(await fetchFiles(this.options.library, wanted)) };
  }

  private async readSource(context: AudioContext, source: PlayerSource): Promise<AudioBuffer | AudioNode> {
    if (source instanceof AudioBuffer || source instanceof AudioNode) return source;
    if (source instanceof MediaStream) return new MediaStreamAudioSourceNode(context, { mediaStream: source });
    if (source instanceof ArrayBuffer) return context.decodeAudioData(source.slice(0));  // a copy: decoding takes the bytes away
    const key = String(source);
    let recording = this.recordings.get(key);
    if (!recording) {
      recording = get(source).then((r) => r.arrayBuffer()).then((bytes) => context.decodeAudioData(bytes));
      recording.catch(() => this.recordings.delete(key));
    }
    // The last used at the end; the oldest one makes way
    this.recordings.delete(key);
    this.recordings.set(key, recording);
    if (this.recordings.size > MAX_RECORDINGS) this.recordings.delete(this.recordings.keys().next().value!);
    return recording;
  }

  // Starts the last source at its offset
  private begin(): void {
    const { context, input: guitar, last } = this;
    if (!context || !guitar || !last) return;
    const now = context.currentTime;
    if (this.tail) {
      this.tail.gain.cancelScheduledValues(now);
      this.tail.gain.setTargetAtTime(1, now, FADE_SECONDS / 3);
    }
    const gain = new GainNode(context, { gain: 0 });
    gain.gain.setValueAtTime(0, now);
    gain.gain.linearRampToValueAtTime(1, now + FADE_SECONDS);
    gain.connect(guitar.gain);
    if (last.source instanceof AudioBuffer) {
      const input = new AudioBufferSourceNode(context, { buffer: last.source, loop: last.loop });
      const playing: Playing = { gain, input, buffer: last.source, startedAt: now - last.offset };
      input.onended = () => {
        if (this.playing !== playing) return;  // stopped or replaced
        this.stop();
      };
      input.connect(gain);
      input.start(now, last.offset);
      this.playing = playing;
    } else {
      let input = last.source;
      if (last.channel !== undefined) {
        const splitter = new ChannelSplitterNode(context, { numberOfOutputs: Math.max(2, last.channel + 1) });
        input.connect(splitter);
        splitter.connect(gain, last.channel);
        input = splitter;
      } else {
        input.connect(gain);
      }
      this.playing = { gain, input, buffer: null, startedAt: now };
    }
    this.set("playing");
  }

  // Fades the guitar out and lets go of it
  private silence(): void {
    const { playing, context } = this;
    const source = this.last?.source;
    this.playing = null;
    if (!playing || !context) return;
    const now = context.currentTime;
    const { gain, input } = playing;
    gain.gain.cancelScheduledValues(now);
    gain.gain.setValueAtTime(gain.gain.value, now);
    gain.gain.linearRampToValueAtTime(0, now + FADE_SECONDS);
    if (input instanceof AudioBufferSourceNode && playing.buffer) input.stop(now + FADE_SECONDS);
    setTimeout(() => {
      input.disconnect(gain);
      if (input instanceof ChannelSplitterNode && source instanceof AudioNode) source.disconnect(input);
      gain.disconnect();
    }, FADE_SECONDS * 1000 + 50);
  }

  private offsetOf(playing: Playing, now: number): number {
    const duration = playing.buffer?.duration ?? 0;
    const elapsed = Math.max(0, now - playing.startedAt);
    if (!duration) return 0;
    return this.last?.loop ? elapsed % duration : Math.min(elapsed, duration);
  }

  private set(status: PlayerStatus, preset = this.change.preset): void {
    this.change = { status, preset };
    for (const fn of [...this.listeners]) fn(this.change);
  }
}

function clamp(volume: number): number {
  return Number.isFinite(volume) ? Math.min(1, Math.max(0, volume)) : 1;
}

// A URL rather than a path of the library
function isUrl(text: string): boolean {
  return text.startsWith("/") || /^[a-z][a-z0-9+.-]*:/i.test(text);
}

// Waits for the context to run; a browser that waits for a click leaves it pending for good
async function awake(context: AudioContext): Promise<void> {
  const refused = new Promise<never>((_, reject) => {
    setTimeout(() => reject(new Error("jamzero: the browser refused to start the sound: call play() from a click")), 2000);
  });
  await Promise.race([context.resume(), refused]);
}

async function get(url: string | URL): Promise<Response> {
  const response = await fetch(url);
  if (!response.ok) throw new Error(`jamzero: ${String(url)}: HTTP ${response.status}`);
  return response;
}
