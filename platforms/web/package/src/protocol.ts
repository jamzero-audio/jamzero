// The JSON forms of the JamZero control protocol (JSON-RPC 2.0; see "Control protocol" in AGENTS.md and libs/control/codec.cpp).
// The same messages drive a pedal over TCP or USB and the node in this package.

export type Mode = "guitar" | "audio" | "monitor";

export interface ParamDescription {
  key: string;
  name: string;
  unit: string;
  min: number;
  max: number;
  step: number;
  default: number;
  labels?: string[];  // names of the values of a choice
}

export interface EffectDescription {
  id: string;
  name: string;
  category?: string;
  category_name?: string;
  model?: string;
  params: ParamDescription[];
}

// What any node of this firmware can do (method "describe")
export interface Description {
  protocol: number;
  modes: Mode[];
  limits: { presets: number; rooms: number; streams: number; volume_db: [number, number]; gain_db: [number, number] };
  fixed: EffectDescription[];  // trim, gate, amp, cab, eq, output
  types: EffectDescription[];  // what a free stage ("pre.N" / "post.N") can hold
}

export interface ParamState {
  key: string;
  name: string;
  unit: string;
  min: number;
  max: number;
  step: number;
  value: number;
  labels?: string[];
}

export interface EffectState {
  address: string;  // "trim", "gate", "amp", "cab", "eq", "output", "pre.N", "post.N"
  id: string;
  name: string;
  type: string;     // the stage type id; "" for an empty slot
  zone: "pre" | "post" | "fixed";
  toggleable: boolean;
  enabled: boolean;
  main_params: number[];  // indexes of the parameters shown first
  params: ParamState[];
  steps?: { count: string; first: string };  // a list of steps (pitch sequencer): keys of the count and the first step
}

export interface PresetInfo {
  id: string;
  name: string;
  folder: string;
}

export interface LibraryItem {
  path: string;
  name: string;
  folder: string;
}

export interface TrackInfo {
  id: string;
  name: string;
  folder: string;
  recording: boolean;
}

export interface StreamState {
  id: number;
  name: string;
  gain_db: number;
  muted: boolean;
  remote: boolean;
  present: boolean;
}

export interface TunerState {
  available: boolean;
  active: boolean;
  voiced: boolean;
  note: number;  // 0 = C .. 11 = B
  octave: number;
  cents: number;
  hz: number;
  reference_hz: number;
}

export interface RecorderState {
  available: boolean;
  recording: boolean;
  path: string;
  elapsed_ms: number;
  dropped_ms: number;
  error: string;
}

export interface PlayerState {
  state: string;
  track: string | null;
  position_ms: number;
  duration_ms: number;
  duration_exact: boolean;
  underruns: number;
  error: string;
  loop: boolean;
  recorder: RecorderState;
}

export interface Library {
  models: LibraryItem[];
  cabinets: LibraryItem[];
  tracks: TrackInfo[];
}

export interface DeviceState {
  player_name: string;
  rooms_editable: boolean;
  screen_turnable: boolean;
  screen_turned: boolean;
  mode: Mode;
  presets: PresetInfo[];
  preset: string | null;  // the active preset's id
  modified: boolean;      // unsaved edits
  writable: boolean;      // presets can be saved
  rooms: { id: string; name: string; code: string; local_name: string }[];
  room: string | null;
  connection: string;
  volume_db: number;
  muted: boolean;
  gain_db: number;
  streams: StreamState[];
  effects: EffectState[];
  model: string;     // the edited preset's model file
  cabinet: string;   // its impulse response
  library: Library;
  tuner: TunerState;
  player: PlayerState;
}

export interface Health {
  available: boolean;
  deadline_misses: number;
  blocks_dropped: number;
  packet_loss_percent: number;
  peers: number;
  streams: number;
}

// The answer of a command: "clamped" when a value was brought into range
export interface CommandResult {
  status: "ok" | "clamped";
  merged?: boolean;
}

export type Topic = "state" | "health" | "tuner" | "player";

// A refused request; reason is error.data.name (unknown_id, invalid_argument, unsupported, failed, overloaded, ...)
export class JamZeroError extends Error {
  constructor(
    readonly code: number,
    readonly reason: string,
    message: string,
  ) {
    super(message);
    this.name = "JamZeroError";
  }
}
