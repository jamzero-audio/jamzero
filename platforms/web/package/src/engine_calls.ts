// The engine operations outside the control protocol, on a core of this thread (the offline engine and the worklet)

import type { EngineCalls, EngineOp } from "./client.js";
import type { JamZeroCore } from "./core.js";
import type { PackageFiles } from "./package.js";

export function runEngineCall(core: JamZeroCore, op: EngineOp, args: unknown): unknown {
  switch (op) {
    case "loadPreset": {
      const { json, files } = args as EngineCalls["loadPreset"]["args"];
      core.addFiles(files);
      core.loadPreset(json);
      return undefined;
    }
    case "exportPreset":
      return core.exportPreset();
    case "listFiles":
      return core.listFiles();
    case "readFile":
      return core.readFile(args as string);
    case "addFiles":
      core.addFiles(args as PackageFiles);
      return undefined;
    case "removeFile":
      return core.removeFile(args as string);
  }
  throw new Error(`jamzero: unknown operation ${String(op)}`);
}

