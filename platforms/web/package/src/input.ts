// The guitar of the visitor: an audio interface through the browser's microphone access (a secure page, and their consent)

export interface GuitarInput {
  id: string;
  name: string;
}

export interface GuitarOptions {
  // An input of guitarInputs() (default: the system's)
  id?: string;
}

// Opens an input without what browsers do to a voice, which ruins a guitar. Give the stream to PresetPlayer.play, and stop
// its tracks when done.
export function openGuitar(options: GuitarOptions = {}): Promise<MediaStream> {
  if (!navigator.mediaDevices) return Promise.reject(new Error("jamzero: the browser only gives the audio input to a secure page (https)"));
  const audio: MediaTrackConstraints & { latency?: ConstrainDouble } = {
    echoCancellation: false,
    noiseSuppression: false,
    autoGainControl: false,
    channelCount: { ideal: 2 },
    latency: { ideal: 0 },
    ...(options.id ? { deviceId: { exact: options.id } } : {}),
  };
  return navigator.mediaDevices.getUserMedia({ audio });
}

// The audio inputs; browsers only name them once the visitor accepted one (openGuitar)
export async function guitarInputs(): Promise<GuitarInput[]> {
  const devices = (await navigator.mediaDevices?.enumerateDevices()) ?? [];
  return devices.filter((d) => d.kind === "audioinput" && d.deviceId).map((d) => ({ id: d.deviceId, name: d.label }));
}
