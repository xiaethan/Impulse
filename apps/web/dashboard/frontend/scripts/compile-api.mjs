import { spawnSync } from "node:child_process";
import { copyFileSync, existsSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const frontend = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const backend = resolve(frontend, "../backend");
const outDir = resolve(frontend, "api/lib");
const serveJs = resolve(outDir, "serve.js");
const tsconfig = resolve(backend, "tsconfig.json");

if (process.env.VERCEL) {
  process.exit(existsSync(serveJs) ? 0 : 1);
}

if (!existsSync(tsconfig)) {
  process.exit(existsSync(serveJs) ? 0 : 1);
}

const tsc = [
  resolve(frontend, "node_modules/typescript/bin/tsc"),
  resolve(frontend, "../node_modules/typescript/bin/tsc"),
  resolve(backend, "node_modules/typescript/bin/tsc"),
].find((path) => existsSync(path));

if (!tsc) {
  process.exit(existsSync(serveJs) ? 0 : 1);
}

const result = spawnSync(process.execPath, [tsc, "-p", tsconfig, "--outDir", outDir], { stdio: "inherit" });
if (result.status !== 0) {
  process.exit(existsSync(serveJs) ? 0 : result.status ?? 1);
}

copyFileSync(resolve(backend, "src/pair-screen.swift"), resolve(outDir, "pair-screen.swift"));
