// The few WASI and Emscripten imports jamzero.wasm needs (a standalone module: no Emscripten JavaScript), for a page, a
// worker, an AudioWorklet or Node.js

import { decodeUtf8 } from "./utf8.js";

export interface WasiHost {
  imports: WebAssembly.Imports;
  // Called once the instance exists: the memory the imports read and write
  bind(memory: WebAssembly.Memory): void;
}

// Monotonic milliseconds where available (an AudioWorklet may lack performance)
function nowMs(): number {
  const p = (globalThis as { performance?: { now(): number } }).performance;
  return p ? p.now() : Date.now();
}

// log: where the module's stdout and stderr lines go (default: the console)
export function createWasiHost(log: (line: string, error: boolean) => void = defaultLog): WasiHost {
  let memory: WebAssembly.Memory | null = null;
  const view = () => new DataView(memory!.buffer);
  const pending = ["", "", ""];
  const epoch = Date.now() - nowMs();

  const imports: WebAssembly.Imports = {
    env: {
      emscripten_notify_memory_growth: () => {},
    },
    wasi_snapshot_preview1: {
      clock_time_get: (id: number, _precision: bigint, out: number) => {
        const ms = id === 0 ? epoch + nowMs() : nowMs();  // 0: realtime, otherwise monotonic
        view().setBigUint64(out, BigInt(Math.round(ms * 1e6)), true);
        return 0;
      },
      fd_write: (fd: number, iovs: number, count: number, written: number) => {
        const v = view();
        let total = 0;
        for (let i = 0; i < count; i++) {
          const ptr = v.getUint32(iovs + i * 8, true);
          const len = v.getUint32(iovs + i * 8 + 4, true);
          if (fd === 1 || fd === 2) pending[fd] += decodeUtf8(new Uint8Array(memory!.buffer, ptr, len));
          total += len;
        }
        if (fd === 1 || fd === 2) {
          const lines = pending[fd].split("\n");
          pending[fd] = lines.pop() ?? "";
          for (const line of lines) log(line, fd === 2);
        }
        v.setUint32(written, total, true);
        return 0;
      },
      fd_close: () => 0,
      fd_seek: (_fd: number, _offset: bigint, _whence: number, out: number) => {
        view().setBigUint64(out, 0n, true);
        return 0;
      },
      random_get: (buf: number, len: number) => {
        const bytes = new Uint8Array(memory!.buffer, buf, len);
        const c = (globalThis as { crypto?: { getRandomValues(a: Uint8Array): Uint8Array } }).crypto;
        if (c) {
          for (let i = 0; i < len; i += 65536) c.getRandomValues(bytes.subarray(i, Math.min(len, i + 65536)));
        } else {
          for (let i = 0; i < len; i++) bytes[i] = Math.floor(Math.random() * 256);  // no room codes in a page: nothing secret uses it
        }
        return 0;
      },
      environ_sizes_get: (count: number, size: number) => {
        view().setUint32(count, 0, true);
        view().setUint32(size, 0, true);
        return 0;
      },
      environ_get: () => 0,
    },
  };
  return {
    imports,
    bind(m) {
      memory = m;
    },
  };
}

function defaultLog(line: string, error: boolean) {
  if (error) console.warn(`[jamzero] ${line}`);
  else console.log(`[jamzero] ${line}`);
}
