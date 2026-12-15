#!/usr/bin/env node
// Packs a package folder (config.json, presets/, models/, impulses/, tracks) into one file a site serves: jamzero-pack <folder> <out.jzpk>
import { readdirSync, readFileSync, statSync, writeFileSync } from "node:fs";
import { join, relative, sep } from "node:path";
import { pack } from "../dist/package.js";

const [folder, out] = process.argv.slice(2);
if (!folder || !out) {
  console.error("usage: jamzero-pack <package folder> <out.jzpk>");
  process.exit(2);
}
const files = {};
const walk = (dir) => {
  for (const name of readdirSync(dir)) {
    if (name.startsWith(".")) continue;  // hidden files are not part of a package
    const path = join(dir, name);
    if (statSync(path).isDirectory()) walk(path);
    else files[relative(folder, path).split(sep).join("/")] = new Uint8Array(readFileSync(path));
  }
};
walk(folder);
if (!files["config.json"]) {
  console.error(`${folder}: no config.json, not a package`);
  process.exit(1);
}
const bytes = pack(files);
writeFileSync(out, bytes);
console.log(`${out}: ${Object.keys(files).length} files, ${bytes.length} bytes`);
