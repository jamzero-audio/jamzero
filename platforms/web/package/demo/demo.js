// The test page: everything goes through the package's public API (createJamZero with its screens, fetchPack)
import { createJamZero, fetchPack } from "../dist/index.js";

const $ = (id) => document.getElementById(id);
const context = new AudioContext({ sampleRate: 48000, latencyHint: "interactive" });
let source = null;

// The screens show at once; the audio starts on the first button (browsers want a click before sound)
const jz = await createJamZero(context, { package: await fetchPack("./package.jzpk"), ui: { canvas: $("screen") } });
jz.node.connect(context.destination);
$("download").disabled = false;
$("status").textContent = "ready";

function useSource(node) {
  if (source) source.disconnect();
  source = node;
  source.connect(jz.node);
  context.resume();
  $("status").textContent = `playing, ${Math.round((context.baseLatency + (context.outputLatency || 0)) * 1000)} ms of browser latency`;
}

$("live").onclick = async () => {
  const stream = await navigator.mediaDevices.getUserMedia({
    audio: { echoCancellation: false, noiseSuppression: false, autoGainControl: false },
  });
  useSource(context.createMediaStreamSource(stream));
};

$("file").onchange = async (event) => {
  const file = event.target.files[0];
  if (!file) return;
  const player = new AudioBufferSourceNode(context, { buffer: await context.decodeAudioData(await file.arrayBuffer()), loop: true });
  player.start();
  useSource(player);
};

$("download").onclick = () => jz.downloadPreset().catch((e) => ($("status").textContent = e.message));
