// The pedal in a web page: an AudioWorkletNode running the node, and a client driving it.
//
//   const context = new AudioContext({ sampleRate: 48000, latencyHint: "interactive" });
//   const jz = await createJamZero(context, { package: await fetchPack("/pedal.jzpk") });
//   guitarSource.connect(jz.node).connect(context.destination);
//   await jz.client.selectPreset("mars-59-crunch");
//   await jz.client.setParam("amp.gain", 7);
//   jz.downloadPreset();
//
// With `ui: { canvas }` the pedal's own screens are drawn in the canvas (see ui.ts and PageChannel below).

import { JamZeroClient, type Channel, type EngineCalls, type EngineOp } from "./client.js";
import { JamZeroCore } from "./core.js";
import { runEngineCall } from "./engine_calls.js";
import { PROCESSOR_NAME, type FromWorklet, type ToWorklet } from "./messages.js";
import type { PackageFiles } from "./package.js";
import type { DeviceState } from "./protocol.js";
import { emptyPackage } from "./preset.js";
import { PedalScreen, type ScreenOptions } from "./ui.js";

export interface UiOptions extends ScreenOptions {
  canvas: HTMLCanvasElement;
  // jamzero-ui.wasm: a URL, its bytes or a compiled module (default: the copy next to this file)
  wasm?: string | URL | ArrayBuffer | WebAssembly.Module;
}

export interface JamZeroOptions {
  // The package; none: an empty one, for presets given to client.loadPreset
  package?: PackageFiles;
  // jamzero.wasm: a URL, its bytes or a compiled module (default: the copy next to this file)
  wasm?: string | URL | ArrayBuffer | WebAssembly.Module;
  // The processor module (default: jamzero-worklet.js next to this file)
  workletUrl?: string | URL;
  // Where the node's log lines go (default: the console)
  log?: (line: string, error: boolean) => void;
  // Shows the pedal's screens in a canvas, driving this node
  ui?: UiOptions;
}

export interface JamZero {
  // Connect the guitar to it and it to the speakers; one input (mono or stereo, mixed to mono), one stereo output
  node: AudioWorkletNode;
  client: JamZeroClient;
  // The pedal's screens while they are open
  readonly screen: PedalScreen | null;
  // Shows the pedal's screens, on the node as it is now, or takes them away
  openScreen(ui: UiOptions): Promise<PedalScreen>;
  closeScreen(): void;
  sampleRate: number;
  blockFrames: number;
  // Saves the edited preset (unsaved edits included) as a file the pedal reads: "<preset name>.json"
  downloadPreset(fileName?: string): Promise<void>;
  // The same file as a Blob (to upload it, or keep it in IndexedDB)
  presetBlob(): Promise<Blob | null>;
  dispose(): void;
}

const loaded = new WeakMap<BaseAudioContext, Promise<void>>();

class PortChannel implements Channel {
  private receiver: (lines: string[]) => void = () => {};
  private nextCall = 1;
  private readonly calls = new Map<number, { resolve(v: unknown): void; reject(e: Error): void }>();

  constructor(private readonly port: MessagePort) {}

  // A message of the worklet that belongs to the client
  handle(m: FromWorklet): void {
    if (m.type === "lines") {
      this.receiver(m.lines);
    } else if (m.type === "result") {
      const call = this.calls.get(m.id);
      this.calls.delete(m.id);
      if (!call) return;
      if (m.error !== undefined) call.reject(new Error(`jamzero: ${m.error}`));
      else call.resolve(m.value);
    }
  }

  send(lines: string): void {
    this.post({ type: "rpc", lines });
  }

  setReceiver(receiver: (lines: string[]) => void): void {
    this.receiver = receiver;
  }

  call<K extends EngineOp>(op: K, args: EngineCalls[K]["args"]): Promise<EngineCalls[K]["result"]> {
    const id = this.nextCall++;
    return new Promise((resolve, reject) => {
      this.calls.set(id, { resolve: resolve as (v: unknown) => void, reject });
      this.post({ type: "call", id, op, args });
    });
  }

  close(): void {
    for (const call of this.calls.values()) call.reject(new Error("jamzero: closed"));
    this.calls.clear();
    this.post({ type: "close" });
    this.port.onmessage = null;
    this.port.close();
  }

  private post(message: ToWorklet, transfer: Transferable[] = []) {
    this.port.postMessage(message, transfer);
  }
}

// The page's side. Without the screens it only passes everything on. The screens need each command's status at once, which the
// AudioWorklet cannot give: a replica of the node on this thread (same package, no audio) then runs every request and every
// tap first and answers; the same requests go to the node that plays. What only the playing node knows (tuner, player,
// health) comes from it.
class PageChannel implements Channel {
  private receiver: (lines: string[]) => void = () => {};
  private replica: JamZeroCore | null = null;
  private screen: PedalScreen | null = null;

  constructor(
    private readonly worklet: PortChannel,
    private readonly log: (line: string, error: boolean) => void,
  ) {
    worklet.setReceiver((lines) => this.fromWorklet(lines));
  }

  send(lines: string): void {
    const replica = this.replica;
    if (!replica) {
      this.worklet.send(lines);
      return;
    }
    const answers = replica.request(lines);
    queueMicrotask(() => this.receiver(answers));
    // Same requests to the playing node, their ids marked so the answers are told apart
    const mirrored = lines
      .split("\n")
      .filter((line) => line.trim())
      .map((line) => {
        try {
          const m = JSON.parse(line);
          if (m && typeof m === "object" && "id" in m) m.id = `m${m.id}`;
          return JSON.stringify(m);
        } catch {
          return line;
        }
      });
    if (mirrored.length) this.worklet.send(mirrored.join("\n"));
  }

  setReceiver(receiver: (lines: string[]) => void): void {
    this.receiver = receiver;
  }

  async call<K extends EngineOp>(op: K, args: EngineCalls[K]["args"]): Promise<EngineCalls[K]["result"]> {
    const replica = this.replica;
    if (replica) {
      if (op === "exportPreset") return replica.exportPreset() as EngineCalls[K]["result"];
      if (op === "loadPreset" || op === "addFiles" || op === "removeFile") runEngineCall(replica, op, args);
    }
    return this.worklet.call(op, args);  // the files are read there: recordings exist on the playing node only
  }

  // Shows the screens on a copy of the node as it is now
  async open(wasm: ArrayBuffer | WebAssembly.Module, options: UiOptions): Promise<PedalScreen> {
    this.closeScreen();
    const state = await this.ask<{ state: DeviceState }>("state.get");
    const files: PackageFiles = {};
    for (const { path } of await this.worklet.call("listFiles", undefined)) {
      const bytes = await this.worklet.call("readFile", path);
      if (bytes) files[path] = bytes;
    }
    const edits = state.state.modified ? await this.worklet.call("exportPreset", undefined) : null;
    const replica = await JamZeroCore.create(wasm, { log: this.log });
    try {
      replica.addFiles(files);
      replica.start();
      const { preset, volume_db, gain_db, muted } = state.state;
      const setup: [string, Record<string, unknown>][] = [
        ["hello", { protocol: 1, client: "@jamzero/engine" }],
        ["volume.set", { db: volume_db }],
        ["gain.set", { db: gain_db }],
        ["mute.set", { muted }],
        ["subscribe", { topics: ["state"] }],
      ];
      if (preset) setup.splice(1, 0, ["preset.select", { id: preset }]);
      replica.request(setup.map(([method, params], id) => JSON.stringify({ jsonrpc: "2.0", id, method, params })).join("\n"));
      if (edits) replica.restoreEdits(edits);
      this.screen = new PedalScreen(replica, options.canvas, options, () => this.pump());
    } catch (e) {
      replica.destroy();
      throw e;
    }
    this.replica = replica;
    return this.screen;
  }

  closeScreen(): void {
    if (!this.replica) return;
    this.pump();
    this.screen?.destroy();
    this.screen = null;
    this.replica.destroy();
    this.replica = null;
  }

  close(): void {
    this.closeScreen();
    this.worklet.close();
  }

  // Each frame of the screens: the replica's state notifications, and the taps' commands to the playing node
  private pump(): void {
    const lines = this.replica?.poll().filter((line) => notificationOf(line) === "state") ?? [];
    if (lines.length) this.receiver(lines);
    const commands = this.screen?.takeCommands();
    if (commands) this.worklet.send(commands);
  }

  // A request of the page itself to the playing node, past the client
  private asked = new Map<string, (result: unknown) => void>();
  private ask<T>(method: string): Promise<T> {
    const id = `p${method}${this.asked.size}`;
    return new Promise((resolve) => {
      this.asked.set(id, resolve as (result: unknown) => void);
      this.worklet.send(JSON.stringify({ jsonrpc: "2.0", id, method }));
    });
  }

  private fromWorklet(lines: string[]) {
    const screens: string[] = [];
    const kept = lines.filter((line) => {
      const { id, method, error, result } = messageOf(line);
      if (typeof id === "string") {
        const asked = this.asked.get(id);
        this.asked.delete(id);
        asked?.(result);
        // The replica took it and the node that plays did not: they no longer agree
        if (!asked && error) this.log(`the playing node refused a command the screen ran: ${line}`, true);
        return false;
      }
      if (id !== undefined) return true;  // asked before the screens opened
      if (method === "tuner" || method === "player" || method === "health") screens.push(line);
      else if (this.replica) return false;  // its state: the replica tells it
      return true;
    });
    this.screen?.feed(screens);
    if (kept.length) this.receiver(kept);
  }
}

interface Message {
  id?: unknown;
  method?: unknown;
  result?: unknown;
  error?: unknown;
}

function messageOf(line: string): Message {
  try {
    return (JSON.parse(line) as Message | null) ?? {};
  } catch {
    return {};
  }
}

// The method of a notification line; null for an answer
function notificationOf(line: string): unknown {
  const { id, method } = messageOf(line);
  return id === undefined ? method ?? null : null;
}

async function wasmBytes(source: JamZeroOptions["wasm"], fallback: () => URL): Promise<ArrayBuffer | WebAssembly.Module> {
  if (source instanceof WebAssembly.Module || source instanceof ArrayBuffer) return source;
  const url = source ?? fallback();
  const response = await fetch(url);
  if (!response.ok) throw new Error(`jamzero: ${String(url)}: HTTP ${response.status}`);
  return response.arrayBuffer();
}

// Loads the processor into the context (once per context), starts a node on the package and connects a client to it
export async function createJamZero(context: BaseAudioContext, options: JamZeroOptions): Promise<JamZero> {
  const files = options.package ?? emptyPackage();
  let module = loaded.get(context);
  if (!module) {
    module = context.audioWorklet.addModule(String(options.workletUrl ?? new URL("./jamzero-worklet.js", import.meta.url)));
    loaded.set(context, module);
    module.catch(() => loaded.delete(context));  // a failed download can be tried again
  }
  const uiBytes = (ui: UiOptions) => wasmBytes(ui.wasm, () => new URL("./jamzero-ui.wasm", import.meta.url));
  const [, wasm, uiWasm] = await Promise.all([
    module,
    // Whole literal URLs: what bundlers look for to ship the files
    wasmBytes(options.wasm, () => new URL("./jamzero.wasm", import.meta.url)),
    options.ui ? uiBytes(options.ui) : Promise.resolve(null),
  ]);

  const node = new AudioWorkletNode(context, PROCESSOR_NAME, {
    numberOfInputs: 1,
    numberOfOutputs: 1,
    outputChannelCount: [2],
  });
  const channel = new PortChannel(node.port);
  const log = options.log ?? ((line: string, error: boolean) => (error ? console.warn : console.log)(`[jamzero] ${line}`));
  const ready = new Promise<{ sampleRate: number; blockFrames: number }>((resolve, reject) => {
    node.port.onmessage = (event: MessageEvent<FromWorklet>) => {
      const m = event.data;
      if (m.type === "ready") resolve(m);
      else if (m.type === "failed") reject(new Error(`jamzero: ${m.error}`));
      else if (m.type === "log") log(m.line, m.error);
      else channel.handle(m);
    };
  });
  node.port.postMessage({ type: "init", wasm, files } satisfies ToWorklet);
  let info: { sampleRate: number; blockFrames: number };
  try {
    info = await ready;
  } catch (e) {
    node.disconnect();
    node.port.close();
    throw e;
  }

  const page = new PageChannel(channel, log);
  const client = new JamZeroClient(page);
  await client.connect();
  let screen: PedalScreen | null = null;
  const showScreen = async (ui: UiOptions, bytes: ArrayBuffer | WebAssembly.Module) => {
    screen = null;
    screen = await page.open(bytes, ui);
    return screen;
  };
  if (options.ui && uiWasm) {
    try {
      await showScreen(options.ui, uiWasm);
    } catch (e) {
      client.close();
      node.disconnect();
      throw e;
    }
  }

  const presetBlob = async () => {
    const text = await client.exportPreset();
    return text === null ? null : new Blob([text], { type: "application/json" });
  };
  return {
    node,
    client,
    get screen() {
      return screen;
    },
    async openScreen(ui: UiOptions) {
      return showScreen(ui, await uiBytes(ui));
    },
    closeScreen() {
      screen = null;
      page.closeScreen();
    },
    sampleRate: info.sampleRate,
    blockFrames: info.blockFrames,
    presetBlob,
    async downloadPreset(fileName?: string) {
      const blob = await presetBlob();
      if (!blob) throw new Error("jamzero: no preset to download (this mode has no guitar chain)");
      const name = fileName ?? `${presetName(client) || "preset"}.json`;
      const url = URL.createObjectURL(blob);
      const a = document.createElement("a");
      a.href = url;
      a.download = name;
      a.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    },
    dispose() {
      client.close();
      node.disconnect();
    },
  };
}

// The active preset's name, for a file name
function presetName(client: JamZeroClient): string {
  const state = client.state;
  const preset = state?.presets.find((p) => p.id === state.preset);
  return (preset?.name ?? "").replace(/[\\/:*?"<>|]/g, "_");
}
