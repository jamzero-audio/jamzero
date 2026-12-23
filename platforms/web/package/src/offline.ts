// A node in this thread, not tied to an AudioContext: renders a recording (a DI guitar take) through a preset faster than real
// time, in a page, a worker or Node.js (tests, preview of a preset, a server making demo clips).

import { JamZeroClient, type Channel, type EngineCalls, type EngineOp } from "./client.js";
import { JamZeroCore, type CoreOptions, type WasmSource } from "./core.js";
import { runEngineCall } from "./engine_calls.js";
import type { PackageFiles } from "./package.js";
import { emptyPackage } from "./preset.js";

// A channel straight to a core of this thread; notifications are polled when render() runs and on a timer while idle
class CoreChannel implements Channel {
  private receiver: (lines: string[]) => void = () => {};
  private timer: ReturnType<typeof setInterval> | null = null;

  constructor(private readonly core: JamZeroCore) {
    this.timer = setInterval(() => this.pump(), 20);
    (this.timer as { unref?: () => void }).unref?.();  // never keeps Node.js alive
  }

  send(lines: string): void {
    const answers = this.core.request(lines);
    // Answers arrive after the caller registered its promise, as over a real channel
    queueMicrotask(() => this.receiver(answers));
  }

  setReceiver(receiver: (lines: string[]) => void): void {
    this.receiver = receiver;
  }

  async call<K extends EngineOp>(op: K, args: EngineCalls[K]["args"]): Promise<EngineCalls[K]["result"]> {
    return runEngineCall(this.core, op, args) as EngineCalls[K]["result"];
  }

  // Services the node and hands its notifications over
  pump(): void {
    this.core.service();
    const lines = this.core.poll();
    if (lines.length) this.receiver(lines);
  }

  close(): void {
    if (this.timer) clearInterval(this.timer);
    this.timer = null;
  }
}

export interface OfflineOptions extends CoreOptions {
  wasm: WasmSource;       // jamzero.wasm's bytes or compiled module
  package?: PackageFiles; // the package (see fetchPack, unpack); none: an empty one, for client.loadPreset
}

export interface RenderOptions {
  // Seconds of input silence added after the input, so delays and reverbs ring out (default 0)
  tailSeconds?: number;
}

export interface OfflineEngine {
  client: JamZeroClient;
  core: JamZeroCore;
  sampleRate: number;
  // Runs a mono recording at the node's rate through the chain as it is now; returns left and right
  render(input: Float32Array, options?: RenderOptions): { left: Float32Array; right: Float32Array };
  dispose(): void;
}

export async function createOfflineEngine(options: OfflineOptions): Promise<OfflineEngine> {
  const core = await JamZeroCore.create(options.wasm, options);
  core.addFiles(options.package ?? emptyPackage());
  core.start();
  const channel = new CoreChannel(core);
  const client = new JamZeroClient(channel);
  await client.connect();
  const block = core.blockFrames;
  return {
    client,
    core,
    sampleRate: core.sampleRate,
    render(input, renderOptions = {}) {
      const tail = Math.round((renderOptions.tailSeconds ?? 0) * core.sampleRate);
      const frames = input.length + tail;
      const padded = Math.ceil(frames / block) * block;
      const source = new Float32Array(padded);
      source.set(input);
      const left = new Float32Array(padded);
      const right = new Float32Array(padded);
      // A few milliseconds at a time, with the service in between (as the audio thread and the service thread would)
      const chunk = block * 16;
      for (let done = 0; done < padded; done += chunk) {
        const n = Math.min(chunk, padded - done);
        core.process(source.subarray(done, done + n), left.subarray(done, done + n), right.subarray(done, done + n));
        core.service();
      }
      channel.pump();
      return { left: left.subarray(0, frames), right: right.subarray(0, frames) };
    },
    dispose() {
      client.close();
      core.destroy();
    },
  };
}
