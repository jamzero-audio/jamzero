// Packages: the folder the pedal reads (config.json, presets/, models/, impulses/, tracks), as files in memory.
// A pack is one file holding a whole package ("JZPK", made by `jamzero-pack <folder> <file>`), so a site serves one URL.

import { decodeUtf8, encodeUtf8 } from "./utf8.js";

// Package path ("presets/Fan/Super Crunch.json") -> bytes
export type PackageFiles = Record<string, Uint8Array>;

const MAGIC = [0x4a, 0x5a, 0x50, 0x4b];  // "JZPK"
const VERSION = 1;

interface PackEntry {
  path: string;
  offset: number;
  size: number;
}

// One file from a package: "JZPK", version (u32), header length (u32), a JSON header [{path, offset, size}], the data
export function pack(files: PackageFiles): Uint8Array {
  const entries: PackEntry[] = [];
  let offset = 0;
  for (const path of Object.keys(files).sort()) {
    entries.push({ path, offset, size: files[path].length });
    offset += files[path].length;
  }
  const header = encodeUtf8(JSON.stringify(entries));
  const out = new Uint8Array(12 + header.length + offset);
  out.set(MAGIC, 0);
  const view = new DataView(out.buffer);
  view.setUint32(4, VERSION, true);
  view.setUint32(8, header.length, true);
  out.set(header, 12);
  for (const e of entries) out.set(files[e.path], 12 + header.length + e.offset);
  return out;
}

// The files of a pack (views into `bytes`)
export function unpack(bytes: Uint8Array): PackageFiles {
  if (bytes.length < 12 || MAGIC.some((b, i) => bytes[i] !== b)) throw new Error("jamzero: not a package pack (JZPK)");
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (view.getUint32(4, true) !== VERSION) throw new Error("jamzero: unsupported pack version");
  const headerLength = view.getUint32(8, true);
  const entries = JSON.parse(decodeUtf8(bytes.subarray(12, 12 + headerLength))) as PackEntry[];
  const base = 12 + headerLength;
  const files: PackageFiles = {};
  for (const e of entries) {
    if (base + e.offset + e.size > bytes.length) throw new Error(`jamzero: pack truncated at ${e.path}`);
    files[e.path] = bytes.subarray(base + e.offset, base + e.offset + e.size);
  }
  return files;
}

// Fetches a pack
export async function fetchPack(url: string | URL, init?: RequestInit): Promise<PackageFiles> {
  const response = await fetch(url, init);
  if (!response.ok) throw new Error(`jamzero: ${url}: HTTP ${response.status}`);
  return unpack(new Uint8Array(await response.arrayBuffer()));
}

// Fetches package files one by one from a folder served as is (`paths` relative to `baseUrl`)
export async function fetchFiles(baseUrl: string | URL, paths: string[], init?: RequestInit): Promise<PackageFiles> {
  const base = new URL(String(baseUrl).endsWith("/") ? String(baseUrl) : `${baseUrl}/`, globalThis.location?.href);
  const files: PackageFiles = {};
  await Promise.all(
    paths.map(async (path) => {
      const url = new URL(path.split("/").map(encodeURIComponent).join("/"), base);
      const response = await fetch(url, init);
      if (!response.ok) throw new Error(`jamzero: ${url}: HTTP ${response.status}`);
      files[path] = new Uint8Array(await response.arrayBuffer());
    }),
  );
  return files;
}
