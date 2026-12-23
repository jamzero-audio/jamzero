// Preset files on their own: their form, the files they name, and the empty package that lets a node play them

import { encodeUtf8 } from "./utf8.js";
import type { PackageFiles } from "./package.js";

export interface PresetStage {
  type: string;
  enabled?: boolean;
  params?: Record<string, number>;
}

// A preset file as the pedal reads it (libs/config parsePreset checks it; absent keys take the pedal's defaults)
export interface PresetFile {
  schema_version: 1;
  id: string;
  name?: string;
  model?: { path: string; knobs?: Record<string, number>; activation?: string };
  cabinet?: { path: string; normalize?: boolean };
  input_trim_db?: number;
  output_gain_db?: number;
  noise?: Record<string, number>;
  gate?: Record<string, number>;
  processors?: Record<string, boolean>;
  eq?: { bands: { freq_hz: number; gain_db: number; q?: number }[] };
  stages?: { pre?: PresetStage[]; post?: PresetStage[] };
  sequence?: { path: string; autoplay?: boolean };
}

// The object of a preset file's text; throws when it is not one (its values are checked by the node)
export function parsePresetFile(text: string): PresetFile {
  const preset: unknown = JSON.parse(text);
  if (!preset || typeof preset !== "object" || Array.isArray(preset)) throw new Error("jamzero: not a preset file");
  return preset as PresetFile;
}

// The package files a preset needs: its amp model and its impulse response
export function presetFiles(preset: PresetFile): string[] {
  return [preset.model?.path, preset.cabinet?.path].filter((path): path is string => typeof path === "string" && path !== "");
}

// The smallest package a node starts on: one preset without an amp
export function emptyPackage(): PackageFiles {
  const preset = { id: "headless", path: "presets/headless.json" };
  const config = {
    schema_version: 1,
    device: { name: "JamZero", mode: "guitar" },
    audio: { sample_rate: 48000, bit_depth: 24, block_frames: 64 },
    preset,
    presets: [preset],
  };
  return {
    "config.json": encodeUtf8(JSON.stringify(config)),
    [preset.path]: encodeUtf8(JSON.stringify({ schema_version: 1, id: preset.id, name: "Clean" })),
  };
}
