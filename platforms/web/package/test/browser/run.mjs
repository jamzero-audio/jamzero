// Serves the package folder, opens test/browser/smoke.html in a browser and prints the result it posts:
//   node test/browser/run.mjs <package.jzpk> <page: smoke.html, player.html, screen.html?taps=x,y;x,y> "<browser binary>" [browser flags...]
// Screenshots a page posts ({shots: {name: data URL}}) are written next to the pack as <name>.png
import { spawn } from "node:child_process";
import { readFileSync, writeFileSync } from "node:fs";
import { createServer } from "node:http";
import { dirname, extname, join, normalize } from "node:path";
import { fileURLToPath } from "node:url";

const root = join(dirname(fileURLToPath(import.meta.url)), "..", "..");
const library = join(root, "..", "..", "..", "packages", "pedal");
const [packPath, page, browser, ...flags] = process.argv.slice(2);
const types = { ".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm" };
let child;
const server = createServer((req, res) => {
  if (req.method === "POST" && req.url === "/result") {
    let body = "";
    req.on("data", (c) => (body += c));
    req.on("end", () => {
      res.end();
      const result = JSON.parse(body);
      for (const [name, url] of Object.entries(result.shots ?? {})) {
        writeFileSync(join(dirname(packPath), `${name}.png`), Buffer.from(url.split(",")[1], "base64"));
      }
      delete result.shots;
      console.log(JSON.stringify(result));
      child?.kill();
      server.close();
      process.exitCode = result.ok ? 0 : 1;
    });
    return;
  }
  const file = normalize(decodeURIComponent(req.url.split("?")[0]));
  const path = file === "/package.jzpk" ? packPath : file.startsWith("/library/") ? join(library, file.slice(9)) : join(root, file);
  try {
    res.setHeader("content-type", types[extname(path)] ?? "application/octet-stream");
    res.end(readFileSync(path));
  } catch {
    res.statusCode = 404;
    res.end();
  }
});
server.listen(0, "127.0.0.1", () => {
  const url = `http://127.0.0.1:${server.address().port}/test/browser/${page}`;
  child = spawn(browser, [...flags, url], { stdio: "ignore" });
});
setTimeout(() => {
  console.log(JSON.stringify({ ok: false, error: "no result after 60 s" }));
  child?.kill();
  process.exit(1);
}, 60000).unref();
