// Builds dist/: the library (tsc, ES modules and types), the AudioWorklet processor as one file (esbuild), the wasm module
import { execFileSync } from "node:child_process";
import { copyFileSync, existsSync, mkdirSync, readFileSync, rmSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { build } from "esbuild";

const root = join(dirname(fileURLToPath(import.meta.url)), "..");
// The package has the version of JamZero (project(jamzero VERSION ...))
const version = JSON.parse(readFileSync(join(root, "package.json"), "utf8")).version;
const jamzero = /^project\(jamzero VERSION ([\d.]+)/m.exec(readFileSync(join(root, "..", "..", "..", "CMakeLists.txt"), "utf8"))?.[1];
if (version !== jamzero) {
  console.error(`package.json is at ${version} and JamZero at ${jamzero}: run npm version ${jamzero} --no-git-tag-version`);
  process.exit(1);
}
const wasm = join(root, "wasm", "jamzero.wasm");
if (!existsSync(wasm)) {
  console.error("wasm/jamzero.wasm is missing: build it first (make web, or emcmake cmake --preset wasm && cmake --build --preset wasm)");
  process.exit(1);
}
rmSync(join(root, "dist"), { recursive: true, force: true });
mkdirSync(join(root, "dist"), { recursive: true });
execFileSync(process.execPath, [join(root, "node_modules", "typescript", "bin", "tsc"), "-p", root], { stdio: "inherit" });
// A worklet module cannot rely on the page's bundler: everything it imports goes into the one file
await build({
  entryPoints: [join(root, "src", "worklet.ts")],
  bundle: true,
  format: "esm",
  target: "es2022",
  outfile: join(root, "dist", "jamzero-worklet.js"),
  logLevel: "warning",
});
copyFileSync(wasm, join(root, "dist", "jamzero.wasm"));
// The licenses that go with the binary
copyFileSync(join(root, "wasm", "THIRD_PARTY_NOTICES.txt"), join(root, "dist", "THIRD_PARTY_NOTICES.txt"));
copyFileSync(join(root, "..", "..", "..", "LICENSE"), join(root, "LICENSE"));
// The module with the pedal's screens (built with the UI; optional for the engine alone)
const uiWasm = join(root, "wasm", "jamzero-ui.wasm");
if (existsSync(uiWasm)) copyFileSync(uiWasm, join(root, "dist", "jamzero-ui.wasm"));
else console.warn("wasm/jamzero-ui.wasm is missing: the package is built without the pedal's screens");
