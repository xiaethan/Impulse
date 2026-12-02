import { existsSync, readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
const here = dirname(fileURLToPath(import.meta.url));
function loadEnvFile(file) {
    if (!existsSync(file)) {
        return;
    }
    for (const line of readFileSync(file, "utf8").split("\n")) {
        const trimmed = line.trim();
        if (!trimmed || trimmed.startsWith("#")) {
            continue;
        }
        const separator = trimmed.indexOf("=");
        if (separator === -1) {
            continue;
        }
        const key = trimmed.slice(0, separator).trim();
        let value = trimmed.slice(separator + 1).trim();
        if ((value.startsWith('"') && value.endsWith('"')) ||
            (value.startsWith("'") && value.endsWith("'"))) {
            value = value.slice(1, -1);
        }
        if (process.env[key] === undefined) {
            process.env[key] = value;
        }
    }
}
loadEnvFile(resolve(here, "../.env"));
loadEnvFile(resolve(here, "../../.env"));
loadEnvFile(resolve(here, "../../backend/.env"));
loadEnvFile(resolve(here, "../../../backend/.env"));
export function appUrl() {
    if (process.env.APP_URL) {
        return process.env.APP_URL.replace(/\/$/, "");
    }
    const hosted = process.env.VERCEL_PROJECT_PRODUCTION_URL ?? process.env.VERCEL_URL;
    if (hosted) {
        return `https://${hosted.replace(/\/$/, "")}`;
    }
    return "http://localhost:5173";
}
