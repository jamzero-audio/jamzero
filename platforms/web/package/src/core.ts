// One JamZero node in this thread: a thin, synchronous wrapper of jamzero.wasm's C interface. Works in a page, a worker,
// an AudioWorklet and Node.js. Most code uses JamZero (browser.ts) or createOfflineEngine (offline.ts) instead.

import { createWasiHost } from "./wasi.js";
import { decodeUtf8, encodeUtf8 } from "./utf8.js";
import type { PackageFiles } from "./package.js";

export interface Exports {
  memory: WebAssembly.Memory;
  _initialize(): void;
  malloc(size: number): number;
  free(ptr: number): void;
  jz_create(): number;
  jz_destroy(node: number): void;
  jz_add_file(node: number, path: number, data: number, size: number): number;
  jz_remove_file(node: number, path: number): number;
  jz_start(node: number): number;
  jz_error(node: number): number;
  jz_sample_rate(node: number): number;
  jz_block_frames(node: number): number;
  jz_max_frames(): number;
  jz_input(node: number): number;
  jz_output_left(node: number): number;
  jz_output_right(node: number): number;
  jz_process(node: number, frames: number): number;
  jz_service(node: number): void;
  jz_request(node: number, lines: number): number;
  jz_poll(node: number): number;
  jz_load_preset(node: number, json: number): number;
  jz_restore_edits(node: number, json: number): number;
  jz_export_preset(node: number): number;
  jz_list_files(node: number): number;
  jz_read_file(node: number, path: number): number;
  jz_result_size(node: number, file: number): number;
  // jamzero-ui.wasm only
  jz_ui_create?(node: number, width: number, height: number, theme: number, scrollLists: number): number;
  jz_ui_destroy?(ui: number): void;
  jz_ui_width?(ui: number): number;
  jz_ui_height?(ui: number): number;
  jz_ui_resize?(ui: number, width: number, height: number, density: number): number;
  jz_ui_scroll?(ui: number, x: number, y: number, dy: number): void;
  jz_ui_show_effects?(ui: number): void;
  jz_ui_pointer?(ui: number, x: number, y: number, pressed: number): void;
  jz_ui_update?(ui: number, elapsedMs: number): number;
  jz_ui_pixels?(ui: number): number;
  jz_ui_feed?(ui: number, lines: number): void;
  jz_ui_take_commands?(ui: number): number;
}

// The raw module of a core (the screen in ui.ts uses it)
export interface CoreInternals {
  exports: Exports;
  node: number;
  cstr(text: string): number;
  str(ptr: number): string;
}

export interface FileInfo {
  path: string;
  size: number;
}

export interface CoreOptions {
  // Where the module's own log lines go (default: the console)
  log?: (line: string, error: boolean) => void;
}

// The compiled module, or its bytes
export type WasmSource = WebAssembly.Module | ArrayBuffer | Uint8Array;

export class JamZeroCore {
  private readonly x: Exports;
  private readonly node: number;
  private started = false;
  private destroyed = false;
  readonly maxFrames: number;

  private constructor(x: Exports) {
    this.x = x;
    this.node = x.jz_create();
    if (!this.node) throw new Error("jamzero: could not create a node");
    this.maxFrames = x.jz_max_frames();
  }

  // Instantiates the module (one instance per node: nodes never share memory)
  static async create(wasm: WasmSource, options: CoreOptions = {}): Promise<JamZeroCore> {
    const wasi = createWasiHost(options.log);
    const module = wasm instanceof WebAssembly.Module ? wasm : await WebAssembly.compile(wasm as BufferSource);
    const instance = await WebAssembly.instantiate(module, wasi.imports);
    const x = instance.exports as unknown as Exports;
    wasi.bind(x.memory);
    x._initialize();
    return new JamZeroCore(x);
  }

  // Adds or replaces package files (before start; later, send library.rescan so the node lists them)
  addFiles(files: PackageFiles): void {
    for (const [path, bytes] of Object.entries(files)) {
      const p = this.cstr(path);
      const data = this.x.malloc(Math.max(1, bytes.length));
      new Uint8Array(this.x.memory.buffer, data, bytes.length).set(bytes);
      const ok = this.x.jz_add_file(this.node, p, data, bytes.length);
      this.x.free(data);
      this.x.free(p);
      if (!ok) throw new Error(`jamzero: could not add ${path}`);
    }
  }

  removeFile(path: string): boolean {
    const p = this.cstr(path);
    const ok = this.x.jz_remove_file(this.node, p) !== 0;
    this.x.free(p);
    return ok;
  }

  // Imports the package: validation, models, the active preset. Throws with the node's reason.
  start(): void {
    if (this.started) return;
    if (!this.x.jz_start(this.node)) throw new Error(`jamzero: ${this.str(this.x.jz_error(this.node)) || "the package was refused"}`);
    this.started = true;
  }

  get sampleRate(): number {
    return this.x.jz_sample_rate(this.node);
  }
  get blockFrames(): number {
    return this.x.jz_block_frames(this.node);
  }

  // Runs input (mono, null = silence) through the node into left and right. The length must be a multiple of blockFrames.
  process(input: Float32Array | null, left: Float32Array, right: Float32Array): void {
    const frames = left.length;
    if (frames % this.blockFrames !== 0) throw new Error(`jamzero: ${frames} frames is not a multiple of the block (${this.blockFrames})`);
    const step = this.maxFrames - (this.maxFrames % this.blockFrames);
    for (let done = 0; done < frames; done += step) {
      const n = Math.min(step, frames - done);
      const buffer = this.x.memory.buffer;  // taken again each time: a memory growth detaches the previous one
      const inView = new Float32Array(buffer, this.x.jz_input(this.node), n);
      if (input) inView.set(input.subarray(done, done + n));
      else inView.fill(0);
      if (!this.x.jz_process(this.node, n)) throw new Error("jamzero: the node refused to process (not started?)");
      const out = this.x.memory.buffer;
      left.set(new Float32Array(out, this.x.jz_output_left(this.node), n), done);
      right.set(new Float32Array(out, this.x.jz_output_right(this.node), n), done);
    }
  }

  // The track player, the tuner and the release of old graphs: call every few milliseconds
  service(): void {
    this.x.jz_service(this.node);
  }

  // Hands JSON-RPC lines to the control session; returns its answers
  request(lines: string): string[] {
    return splitLines(this.callString((p) => this.x.jz_request(this.node, p), lines));
  }

  // The notifications due now (state, health, tuner, player) for the topics subscribed to
  poll(): string[] {
    return splitLines(this.str(this.x.jz_poll(this.node)));
  }

  // Adds a preset file's text to the package and plays it (the files it names must have been added). Throws with the node's
  // reason, the sound unchanged.
  loadPreset(json: string): void {
    this.withPreset(json, this.x.jz_load_preset);
  }

  // Puts the unsaved edits of another node (its exportPreset) back on the active preset
  restoreEdits(json: string): void {
    this.withPreset(json, this.x.jz_restore_edits);
  }

  private withPreset(json: string, use: (node: number, json: number) => number): void {
    const p = this.cstr(json);
    const ok = use(this.node, p) !== 0;
    this.x.free(p);
    if (!ok) throw new Error(this.str(this.x.jz_error(this.node)) || "the preset was refused");
  }

  // The preset as edited now, unsaved changes included, in the pedal's preset file format; null without a guitar chain
  exportPreset(): string | null {
    const text = this.str(this.x.jz_export_preset(this.node));
    return text ? text : null;
  }

  // Every file of the package, saved presets and recordings included
  listFiles(): FileInfo[] {
    return JSON.parse(this.str(this.x.jz_list_files(this.node))) as FileInfo[];
  }

  // A copy of a package file's bytes; null when it does not exist
  readFile(path: string): Uint8Array | null {
    const p = this.cstr(path);
    const ptr = this.x.jz_read_file(this.node, p);
    this.x.free(p);
    if (!ptr) return null;
    const size = this.x.jz_result_size(this.node, 1);
    return new Uint8Array(this.x.memory.buffer, ptr, size).slice();
  }

  // The module carries the pedal's screens (jamzero-ui.wasm)
  get hasScreens(): boolean {
    return typeof this.x.jz_ui_create === "function";
  }

  /** @internal */
  get internals(): CoreInternals {
    return { exports: this.x, node: this.node, cstr: (t) => this.cstr(t), str: (p) => this.str(p) };
  }

  destroy(): void {
    if (this.destroyed) return;
    this.destroyed = true;
    this.x.jz_destroy(this.node);
  }

  private cstr(text: string): number {
    const bytes = encodeUtf8(text);
    const ptr = this.x.malloc(bytes.length + 1);
    const view = new Uint8Array(this.x.memory.buffer, ptr, bytes.length + 1);
    view.set(bytes);
    view[bytes.length] = 0;
    return ptr;
  }

  private callString(fn: (ptr: number) => number, text: string): string {
    const p = this.cstr(text);
    try {
      return this.str(fn(p));
    } finally {
      this.x.free(p);
    }
  }

  private str(ptr: number): string {
    if (!ptr) return "";
    const mem = new Uint8Array(this.x.memory.buffer);
    const end = mem.indexOf(0, ptr);
    return decodeUtf8(mem.subarray(ptr, end < 0 ? mem.length : end));
  }
}

function splitLines(text: string): string[] {
  return text.split("\n").filter((line) => line.length > 0);
}
