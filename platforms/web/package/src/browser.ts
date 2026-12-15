// The pedal in a web page: an AudioWorkletNode running the node, and a client driving it.
//
//   const context = new AudioContext({ sampleRate: 48000, latencyHint: "interactive" });
//   const jz = await createJamZero(context, { package: await fetchPack("/pedal.jzpk") });
//   guitarSource.connect(jz.node).connect(context.destination);
//   await jz.client.selectPreset("mars-59-crunch");
//   await jz.client.setParam("amp.gain", 7);
//   jz.downloadPreset();
//
// With `ui: { canvas }` the pedal's own screens are drawn in the canvas (see ui.ts and MirrorChannel below).

import { JamZeroClient, type Channel, type EngineCalls, type EngineOp } from "./client.js";
import { JamZeroCore } from "./core.js";
import { PROCESSOR_NAME, type FromWorklet, type ToWorklet } from "./messages.js";
import type { PackageFiles } from "./package.js";
import { PedalScreen, type ScreenOptions } from "./ui.js";

export interface UiOptions extends ScreenOptions {
  canvas: HTMLCanvasElement;
  // jamzero-ui.wasm: a URL, its bytes or a compiled module (default: the copy next to this file)
  wasm?: string | URL | ArrayBuffer | WebAssembly.Module;
}

export interface JamZeroOptions {
  package: PackageFiles;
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
  // The pedal's screens, when ui was given
  screen: PedalScreen | null;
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
    this.port.onmessage = null;
    this.port.close();
  }

  private post(message: ToWorklet, transfer: Transferable[] = []) {
    this.port.postMessage(message, transfer);
  }
}

// The page's side when the screens are shown. The screens need each command's status at once, which the AudioWorklet cannot
// give: a replica of the node on this thread (same package, no audio) runs every request and every tap first and answers;
// the same requests then go to the node that plays. What only the playing node knows (tuner, player, health) comes from it.
class MirrorChannel implements Channel {
  private receiver: (lines: string[]) => void = () => {};
  screen: PedalScreen | null = null;

  constructor(
    readonly replica: JamZeroCore,
    private readonly worklet: PortChannel,
    private readonly log: (line: string, error: boolean) => void,
  ) {
    worklet.setReceiver((lines) => this.fromWorklet(lines));
  }

  send(lines: string): void {
    const answers = this.replica.request(lines);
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
    switch (op) {
      case "exportPreset":
        return this.replica.exportPreset() as EngineCalls[K]["result"];
      case "addFiles":
        this.replica.addFiles(args as PackageFiles);
        return this.worklet.call(op, args);
      case "removeFile":
        this.replica.removeFile(args as string);
        return this.worklet.call(op, args);
      default:
        return this.worklet.call(op, args);  // the files: recordings exist on the playing node only
    }
  }

  // Each frame of the screens: the replica's state notifications, and the taps' commands to the playing node
  pump(): void {
    const lines = this.replica.poll().filter((line) => notificationOf(line) === "state");
    if (lines.length) this.receiver(lines);
    const commands = this.screen?.takeCommands();
    if (commands) this.worklet.send(commands);
  }

  close(): void {
    this.screen?.destroy();
    this.screen = null;
    this.worklet.close();
    this.replica.destroy();
  }

  private fromWorklet(lines: string[]) {
    const kept: string[] = [];
    for (const line of lines) {
      const method = notificationOf(line);
      if (method === "tuner" || method === "player" || method === "health") {
        kept.push(line);
      } else if (method === null && line.includes('"error"')) {
        // The replica took it and the node that plays did not: they no longer agree
        this.log(`the playing node refused a command the screen ran: ${line}`, true);
      }
    }
    if (kept.length) {
      this.screen?.feed(kept);
      this.receiver(kept);
    }
  }
}

// The method of a notification line; null for an answer
function notificationOf(line: string): string | null {
  try {
    const m = JSON.parse(line);
    return m && typeof m.method === "string" && !("id" in m) ? m.method : null;
  } catch {
    return null;
  }
}

async function wasmBytes(source: JamZeroOptions["wasm"], file = "jamzero.wasm"): Promise<ArrayBuffer | WebAssembly.Module> {
  if (source instanceof WebAssembly.Module || source instanceof ArrayBuffer) return source;
  const url = source ?? new URL(`./${file}`, import.meta.url);
  const response = await fetch(url);
  if (!response.ok) throw new Error(`jamzero: ${String(url)}: HTTP ${response.status}`);
  return response.arrayBuffer();
}

// Loads the processor into the context (once per context), starts a node on the package and connects a client to it
export async function createJamZero(context: BaseAudioContext, options: JamZeroOptions): Promise<JamZero> {
  let module = loaded.get(context);
  if (!module) {
    module = context.audioWorklet.addModule(String(options.workletUrl ?? new URL("./jamzero-worklet.js", import.meta.url)));
    loaded.set(context, module);
  }
  const [, wasm, uiWasm] = await Promise.all([
    module,
    wasmBytes(options.wasm),
    options.ui ? wasmBytes(options.ui.wasm, "jamzero-ui.wasm") : Promise.resolve(null),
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
  node.port.postMessage({ type: "init", wasm, files: options.package } satisfies ToWorklet);
  let info: { sampleRate: number; blockFrames: number };
  try {
    info = await ready;
  } catch (e) {
    node.disconnect();
    node.port.close();
    throw e;
  }

  let mirror: MirrorChannel | null = null;
  if (options.ui && uiWasm) {
    const replica = await JamZeroCore.create(uiWasm, { log });
    try {
      replica.addFiles(options.package);
      replica.start();
    } catch (e) {
      replica.destroy();
      node.disconnect();
      channel.close();
      throw e;
    }
    mirror = new MirrorChannel(replica, channel, log);
  }
  const client = new JamZeroClient(mirror ?? channel);
  await client.connect();
  if (mirror && options.ui) {
    const m = mirror;
    m.screen = new PedalScreen(m.replica, options.ui.canvas, options.ui, () => m.pump());
  }

  const presetBlob = async () => {
    const text = await client.exportPreset();
    return text === null ? null : new Blob([text], { type: "application/json" });
  };
  return {
    node,
    client,
    screen: mirror?.screen ?? null,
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
