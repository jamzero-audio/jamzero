// Messages between the page (JamZero) and the AudioWorklet processor (worklet.ts) on the node's port

import type { EngineOp } from "./client.js";
import type { PackageFiles } from "./package.js";

export const PROCESSOR_NAME = "jamzero";

export type ToWorklet =
  | { type: "init"; wasm: ArrayBuffer | WebAssembly.Module; files: PackageFiles }
  | { type: "rpc"; lines: string }
  | { type: "call"; id: number; op: EngineOp; args: unknown }
  | { type: "close" };

export type FromWorklet =
  | { type: "ready"; sampleRate: number; blockFrames: number }
  | { type: "failed"; error: string }
  | { type: "lines"; lines: string[] }
  | { type: "result"; id: number; value?: unknown; error?: string }
  | { type: "log"; line: string; error: boolean };
