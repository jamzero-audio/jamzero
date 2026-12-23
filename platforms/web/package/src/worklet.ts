// The AudioWorklet processor: the node runs on the browser's audio thread, block after block, and answers the page's
// commands between two render quanta. Bundled alone into dist/jamzero-worklet.js (see scripts/build.mjs).
//
// One thread: a command that loads a model (a preset or an amp change) runs on the audio thread and can cost a few render
// quanta (heard as a short gap under the node's own fade). Everything else is a few microseconds.

import { JamZeroCore } from "./core.js";
import { runEngineCall } from "./engine_calls.js";
import { PROCESSOR_NAME, type FromWorklet, type ToWorklet } from "./messages.js";

declare const sampleRate: number;
declare function registerProcessor(name: string, ctor: unknown): void;
declare class AudioWorkletProcessor {
  readonly port: MessagePort;
}

const SERVICE_EVERY = 2;  // render quanta (128 frames: 5.3 ms at 48 kHz) between two services of the player and the tuner
const POLL_EVERY = 4;     // and between two looks at the notifications (at most 10 state messages a second anyway)

class JamZeroProcessor extends AudioWorkletProcessor {
  private core: JamZeroCore | null = null;
  private input = new Float32Array(128);
  private scratch = new Float32Array(128);  // the right side when the output has one channel
  private quanta = 0;
  private closed = false;

  constructor() {
    super();
    this.port.onmessage = (event: MessageEvent<ToWorklet>) => this.onMessage(event.data);
  }

  private post(message: FromWorklet) {
    this.port.postMessage(message);
  }

  private async onMessage(m: ToWorklet) {
    if (m.type === "init") {
      try {
        const core = await JamZeroCore.create(m.wasm, { log: (line, error) => this.post({ type: "log", line, error }) });
        core.addFiles(m.files);
        core.start();
        if (core.sampleRate !== sampleRate) {
          core.destroy();
          throw new Error(`the package runs at ${core.sampleRate} Hz and the AudioContext at ${sampleRate} Hz: create the context with { sampleRate: ${core.sampleRate} }`);
        }
        if (this.closed) {
          core.destroy();
          return;
        }
        this.core = core;
        this.post({ type: "ready", sampleRate: core.sampleRate, blockFrames: core.blockFrames });
      } catch (e) {
        this.post({ type: "failed", error: e instanceof Error ? e.message : String(e) });
      }
      return;
    }
    if (m.type === "close") {
      this.closed = true;  // process() then lets the browser drop the processor
      this.core?.destroy();
      this.core = null;
      return;
    }
    const core = this.core;
    if (!core) return;
    if (m.type === "rpc") {
      const lines = core.request(m.lines);
      if (lines.length) this.post({ type: "lines", lines });
    } else if (m.type === "call") {
      try {
        this.post({ type: "result", id: m.id, value: runEngineCall(core, m.op, m.args) });
      } catch (e) {
        this.post({ type: "result", id: m.id, error: e instanceof Error ? e.message : String(e) });
      }
    }
  }

  process(inputs: Float32Array[][], outputs: Float32Array[][]): boolean {
    if (this.closed) return false;
    const out = outputs[0];
    const core = this.core;
    if (!core || !out || out.length === 0) return true;
    const frames = out[0].length;
    if (this.input.length !== frames) {
      this.input = new Float32Array(frames);
      this.scratch = new Float32Array(frames);
    }
    // The guitar: the input's first channel, or the mean of its first two
    const source = inputs[0];
    let input: Float32Array | null = null;
    if (source && source.length > 0) {
      input = this.input;
      if (source.length > 1) {
        for (let i = 0; i < frames; i++) input[i] = 0.5 * (source[0][i] + source[1][i]);
      } else {
        input.set(source[0]);
      }
    }
    core.process(input, out[0], out.length > 1 ? out[1] : this.scratch);
    this.quanta++;
    if (this.quanta % SERVICE_EVERY === 0) core.service();
    if (this.quanta % POLL_EVERY === 0) {
      const lines = core.poll();
      if (lines.length) this.post({ type: "lines", lines });
    }
    return true;
  }
}

registerProcessor(PROCESSOR_NAME, JamZeroProcessor);
