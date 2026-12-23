// A JamZero node driven through its control protocol (JSON-RPC 2.0), over a channel: the AudioWorklet's port in a page, or a
// node in the same thread (offline). The methods and their parameters are the protocol's (AGENTS.md, Control protocol).

import type { FileInfo } from "./core.js";
import type { PackageFiles } from "./package.js";
import type { PresetFile } from "./preset.js";
import {
  JamZeroError,
  type CommandResult,
  type Description,
  type DeviceState,
  type Health,
  type Mode,
  type PlayerState,
  type Topic,
  type TunerState,
} from "./protocol.js";

// Operations of the engine that are not in the control protocol (files of the package in memory)
export interface EngineCalls {
  loadPreset: { args: { json: string; files: PackageFiles }; result: void };
  exportPreset: { args: undefined; result: string | null };
  listFiles: { args: undefined; result: FileInfo[] };
  readFile: { args: string; result: Uint8Array | null };
  addFiles: { args: PackageFiles; result: void };
  removeFile: { args: string; result: boolean };
}
export type EngineOp = keyof EngineCalls;

// How a client reaches its node
export interface Channel {
  // JSON-RPC lines to the node; its answers and notifications come back to the receiver
  send(lines: string): void;
  setReceiver(receiver: (lines: string[]) => void): void;
  call<K extends EngineOp>(op: K, args: EngineCalls[K]["args"]): Promise<EngineCalls[K]["result"]>;
  close(): void;
}

export interface ClientEvents {
  state: DeviceState;
  tuner: TunerState;
  player: PlayerState;
  health: Health;
}

interface Pending {
  resolve(value: unknown): void;
  reject(error: Error): void;
}

export class JamZeroClient {
  private readonly channel: Channel;
  private readonly pending = new Map<number, Pending>();
  private readonly listeners: { [K in keyof ClientEvents]: Set<(value: ClientEvents[K]) => void> } = {
    state: new Set(),
    tuner: new Set(),
    player: new Set(),
    health: new Set(),
  };
  private nextId = 1;
  private current: DeviceState | null = null;
  private described: Description | null = null;

  constructor(channel: Channel) {
    this.channel = channel;
    channel.setReceiver((lines) => this.receive(lines));
  }

  // Reads the description and the state and subscribes to every topic; done by createJamZero and createOfflineEngine
  async connect(topics: Topic[] = ["state", "tuner", "player", "health"]): Promise<void> {
    await this.request("hello", { protocol: 1, client: "@jamzero/engine" });
    this.described = await this.request<Description>("describe");
    await this.refresh();
    await this.request("subscribe", { topics });
  }

  // The last state the node published (null before connect)
  get state(): DeviceState | null {
    return this.current;
  }
  // What this node can do: modes, effect types and their parameters (null before connect)
  get description(): Description | null {
    return this.described;
  }

  // Calls fn on each change; returns a function that stops it
  on<K extends keyof ClientEvents>(event: K, fn: (value: ClientEvents[K]) => void): () => void {
    this.listeners[event].add(fn);
    return () => this.listeners[event].delete(fn);
  }

  // Any protocol method (see AGENTS.md); rejects with JamZeroError when the node refuses it
  request<T = unknown>(method: string, params?: Record<string, unknown>): Promise<T> {
    const id = this.nextId++;
    return new Promise<T>((resolve, reject) => {
      this.pending.set(id, { resolve: resolve as (v: unknown) => void, reject });
      this.channel.send(JSON.stringify({ jsonrpc: "2.0", id, method, ...(params ? { params } : {}) }));
    });
  }

  // Reads the whole state again
  async refresh(): Promise<DeviceState> {
    const answer = await this.request<{ revision: number; state: DeviceState }>("state.get");
    this.current = answer.state;
    this.emit("state", answer.state);
    return answer.state;
  }

  // --- Presets ---
  selectPreset(id: string) { return this.command("preset.select", { id }); }
  // Plays a preset file (its text or object) that is not in the package, with the files it names when they are not there yet.
  // It joins the presets of the package (in place of the one with its id). Rejects with the node's reason, the sound unchanged.
  loadPreset(preset: PresetFile | string, files: PackageFiles = {}): Promise<void> {
    return this.channel.call("loadPreset", { json: typeof preset === "string" ? preset : JSON.stringify(preset), files });
  }
  // Overwrites the active preset with the edits (in the package in memory: read it back with exportPreset or readFile)
  savePreset() { return this.command("preset.save"); }
  // Saves the edits as a new preset (empty name: the next numbered name)
  clonePreset(name?: string) { return this.command("preset.clone", name === undefined ? undefined : { name }); }
  // The preset as edited now, unsaved edits included, as a preset file (JSON text) the pedal reads; null without a guitar chain
  exportPreset(): Promise<string | null> { return this.channel.call("exportPreset", undefined); }

  // --- Effects (addresses: "amp", "gate", "pre.1", "post.2", "stage:delay"; parameters: "amp.gain", "pre.1.time") ---
  enableEffect(effect: string, enabled: boolean) { return this.command("effect.enable", { effect, enabled }); }
  setParam(param: string, value: number) { return this.command("param.set", { param, value }); }
  // Puts a stage type on a free slot ("pre.N" / "post.N", N one past the last to add one); null removes the stage
  setEffectType(effect: string, type: string | null) { return this.command("effect.set_type", { effect, type }); }
  moveEffect(effect: string, delta: -1 | 1) { return this.command("effect.move", { effect, delta }); }
  setModel(path: string) { return this.command("model.set", { path }); }
  setCabinet(path: string) { return this.command("cabinet.set", { path }); }
  rescanLibrary() { return this.command("library.rescan"); }

  // --- Levels and mode ---
  setMode(mode: Mode) { return this.command("mode.set", { mode }); }
  setVolume(db: number) { return this.command("volume.set", { db }); }
  setMute(muted: boolean) { return this.command("mute.set", { muted }); }
  setGain(db: number) { return this.command("gain.set", { db }); }
  setTuner(active: boolean) { return this.command("tuner.set", { active }); }

  // --- Audio files of the package and recordings (kept in memory) ---
  playTrack(id: string) { return this.command("track.play", { id }); }
  stopTrack() { return this.command("track.stop"); }
  seekTrack(ms: number) { return this.command("track.seek", { ms }); }
  setTrackLoop(loop: boolean) { return this.command("track.loop", { loop }); }
  startRecording() { return this.command("record.start"); }
  stopRecording() { return this.command("record.stop"); }

  // --- Files of the package in memory ---
  listFiles() { return this.channel.call("listFiles", undefined); }
  readFile(path: string) { return this.channel.call("readFile", path); }
  // Adds files (models, impulse responses, presets); the library is listed again
  async addFiles(files: PackageFiles): Promise<void> {
    await this.channel.call("addFiles", files);
    await this.rescanLibrary();
  }
  removeFile(path: string) { return this.channel.call("removeFile", path); }

  close(): void {
    this.channel.close();
    for (const p of this.pending.values()) p.reject(new Error("jamzero: closed"));
    this.pending.clear();
  }

  private command(method: string, params?: Record<string, unknown>): Promise<CommandResult> {
    return this.request<CommandResult>(method, params);
  }

  private receive(lines: string[]) {
    for (const line of lines) {
      let m: { id?: number; method?: string; params?: unknown; result?: unknown; error?: { code: number; message: string; data?: { name?: string } } };
      try {
        m = JSON.parse(line);
      } catch {
        continue;
      }
      if (typeof m.id === "number" && this.pending.has(m.id)) {
        const p = this.pending.get(m.id)!;
        this.pending.delete(m.id);
        if (m.error) p.reject(new JamZeroError(m.error.code, m.error.data?.name ?? "error", m.error.message));
        else p.resolve(m.result);
        continue;
      }
      this.notify(m.method, m.params);
    }
  }

  private notify(method: string | undefined, params: unknown) {
    if (method === "state") {
      const { state } = params as { state: Partial<DeviceState> };
      this.current = { ...(this.current ?? ({} as DeviceState)), ...state };
      this.emit("state", this.current);
    } else if (method === "tuner") {
      if (this.current) this.current = { ...this.current, tuner: params as TunerState };
      this.emit("tuner", params as TunerState);
    } else if (method === "player") {
      if (this.current) this.current = { ...this.current, player: params as PlayerState };
      this.emit("player", params as PlayerState);
    } else if (method === "health") {
      this.emit("health", params as Health);
    }
  }

  private emit<K extends keyof ClientEvents>(event: K, value: ClientEvents[K]) {
    for (const fn of this.listeners[event]) fn(value);
  }
}
