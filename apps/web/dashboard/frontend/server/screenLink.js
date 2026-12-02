import { execFile } from "node:child_process";
import { statSync } from "node:fs";
import { lookup } from "node:dns/promises";
import { fileURLToPath } from "node:url";
import https from "node:https";
import { networkInterfaces } from "node:os";
import { WebSocketServer, WebSocket } from "ws";
import { pool } from "./db.js";
import { importScreenSessions } from "./sessionImport.js";
const AP_HOST = "192.168.5.1";
function request(host, method, path, body, timeoutMs) {
    return new Promise((resolve) => {
        const req = https.request({
            host,
            port: 443,
            path,
            method,
            rejectUnauthorized: false,
            timeout: timeoutMs,
            headers: body
                ? {
                    "Content-Type": "application/json",
                    "Content-Length": Buffer.byteLength(body),
                }
                : undefined,
        }, (res) => {
            const chunks = [];
            res.on("data", (chunk) => chunks.push(chunk));
            res.on("end", () => resolve({ status: res.statusCode ?? 0, text: Buffer.concat(chunks).toString("utf8") }));
        });
        req.on("error", () => resolve(null));
        req.on("timeout", () => {
            req.destroy();
            resolve(null);
        });
        if (body) {
            req.write(body);
        }
        req.end();
    });
}
function parseState(text) {
    try {
        const data = JSON.parse(text);
        if (typeof data.screenId !== "string" || typeof data.paired !== "boolean") {
            return null;
        }
        return { screenId: data.screenId, paired: data.paired };
    }
    catch {
        return null;
    }
}
async function postIfThisScreen(host, screenId, path, body) {
    const who = await request(host, "GET", "/", null, 2000);
    const state = who && who.status === 200 ? parseState(who.text) : null;
    if (!state || state.screenId !== screenId) {
        return false;
    }
    const sent = await request(host, "POST", path, body, 2500);
    return sent !== null && sent.status === 200;
}
export function screenJoinHint() {
    return "Enter the pairing ID on Devices while the screen is on.";
}
function run(command, args, timeoutMs) {
    return new Promise((resolve) => {
        const child = execFile(command, args, { timeout: timeoutMs }, (error, stdout, stderr) => {
            const code = typeof error === "object" && error && "code" in error && typeof error.code === "number" ? error.code : error ? 1 : 0;
            resolve({ code, stdout: stdout ?? "", stderr: stderr ?? "" });
        });
        child.on("error", () => resolve({ code: 1, stdout: "", stderr: "" }));
    });
}
let bluetoothTail = Promise.resolve();
const pairedUntil = new Map();
const acknowledged = new Set();
export function forgetScreen(screenId) {
    acknowledged.delete(screenId);
}
function bluetooth(job) {
    const runJob = bluetoothTail.then(job, job);
    bluetoothTail = runJob.then(() => undefined, () => undefined);
    return runJob;
}
async function pairBinary() {
    const script = fileURLToPath(new URL("./pair-screen.swift", import.meta.url));
    const binary = "/tmp/impulse-pair-screen";
    let current = false;
    try {
        current = statSync(binary).mtimeMs >= statSync(script).mtimeMs;
    }
    catch {
        current = false;
    }
    if (!current) {
        const compiled = await run("swiftc", ["-o", binary, script], 60000);
        if (compiled.code !== 0) {
            throw new Error(compiled.stderr.trim() || "Could not prepare the Bluetooth pairing tool.");
        }
    }
    return binary;
}
async function localOarlockId() {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), 800);
    try {
        const response = await fetch("http://127.0.0.1:8766/data", { signal: controller.signal });
        if (!response.ok) {
            return null;
        }
        const body = (await response.json());
        const id = String(body.id ?? "").toUpperCase();
        return /^[2-9A-HJ-NP-Z]{8}$/.test(id) ? id : null;
    }
    catch {
        return null;
    }
    finally {
        clearTimeout(timer);
    }
}
export async function screenIsNearby(screenId) {
    if (screenIsConnected(screenId)) {
        return "found";
    }
    if ((await localOarlockId()) === screenId) {
        return "found";
    }
    return bluetooth(async () => {
        try {
            const binary = await pairBinary();
            const result = await run(binary, ["present", screenId], 6000);
            if (result.code === 0) {
                return "found";
            }
            if (result.code === 7) {
                return "missing";
            }
            return "unavailable";
        }
        catch {
            return "unavailable";
        }
    });
}
export function clockFields() {
    const now = new Date();
    return {
        y: now.getFullYear(),
        mo: now.getMonth() + 1,
        d: now.getDate(),
        h: now.getHours(),
        m: now.getMinutes(),
        s: now.getSeconds(),
    };
}
export function pairOverBluetooth(screenId, seat, boat, team = "") {
    return bluetooth(async () => {
        try {
            const binary = await pairBinary();
            const result = await run(binary, [screenId, JSON.stringify({ screenId, seat, boat, team, ...clockFields() })], 12000);
            if (result.code === 0 && seat > 0) {
                pairedUntil.set(screenId, Date.now() + 10000);
            }
            return { ok: result.code === 0, error: result.stderr.trim() };
        }
        catch (error) {
            return { ok: false, error: error instanceof Error ? error.message : "The screen did not answer." };
        }
    });
}
async function releaseUnpairedScreens() {
    const binary = await pairBinary();
    const result = await run(binary, ["watch"], 5000);
    if (result.code !== 0) {
        return;
    }
    const now = Date.now();
    for (const line of result.stdout.split(/\s+/)) {
        const id = cleanScreenId(line);
        if (!id || !acknowledged.has(id) || (pairedUntil.get(id) ?? 0) > now) {
            continue;
        }
        acknowledged.delete(id);
        await pool.query(`UPDATE boat_seats SET screen_id = NULL WHERE screen_id = $1`, [id]);
    }
}
export async function pushToScreen(screenId, path, payload) {
    const body = JSON.stringify(payload);
    if (await postIfThisScreen(AP_HOST, screenId, path, body)) {
        return true;
    }
    const host = `impulse-${screenId.toLowerCase()}.local`;
    const found = await Promise.race([
        lookup(host, { family: 4 }).then(() => true, () => false),
        new Promise((resolve) => setTimeout(() => resolve(false), 1500)),
    ]);
    if (!found) {
        return false;
    }
    return postIfThisScreen(host, screenId, path, body);
}
/* The screen at 192.168.5.1 is the one whose Wi-Fi the laptop joined.
   A miss fails fast when that network is not connected. */
export async function unpairedScreenIds(screenIds) {
    if (screenIds.length === 0) {
        return [];
    }
    const who = await request(AP_HOST, "GET", "/", null, 1200);
    const state = who && who.status === 200 ? parseState(who.text) : null;
    if (!state || state.paired || !screenIds.includes(state.screenId)) {
        return [];
    }
    return [state.screenId];
}
const screenIdShape = /^[2-9A-HJ-NP-Z]{8}$/;
const live = new Map();
function cleanScreenId(value) {
    const text = String(value ?? "")
        .toUpperCase()
        .replace(/[^A-Z0-9]/g, "");
    return screenIdShape.test(text) ? text : null;
}
export function screenIsConnected(screenId) {
    const socket = live.get(screenId);
    return socket !== undefined && socket.readyState === WebSocket.OPEN;
}
export function sendToScreen(screenId, payload) {
    const socket = live.get(screenId);
    if (!socket || socket.readyState !== WebSocket.OPEN) {
        return false;
    }
    socket.send(JSON.stringify(payload));
    return true;
}
export function lanAddress() {
    const nets = networkInterfaces();
    const names = ["en0", "en1", ...Object.keys(nets).filter((name) => name !== "en0" && name !== "en1")];
    for (const name of names) {
        if (/^(lo|bridge|docker|utun|awdl|llw|vmnet)/.test(name)) {
            continue;
        }
        for (const net of nets[name] ?? []) {
            if (net.family === "IPv4" && !net.internal) {
                return net.address;
            }
        }
    }
    return "127.0.0.1";
}
export function currentSsid() {
    return new Promise((resolve) => {
        execFile("networksetup", ["-getairportnetwork", "en0"], (error, stdout) => {
            if (error) {
                resolve("");
                return;
            }
            const prefix = "Current Wi-Fi Network: ";
            const line = stdout.trim();
            resolve(line.startsWith(prefix) ? line.slice(prefix.length) : "");
        });
    });
}
export function dashboardSocketUrl() {
    const port = Number(process.env.PORT ?? 3001);
    return `ws://${lanAddress()}:${port}/api/screen-link`;
}
async function storedPair(screenId) {
    const found = await pool.query(`SELECT boat_seats.seat_number, boats.name, teams.name AS team_name
     FROM boat_seats
     JOIN boats ON boats.id = boat_seats.boat_id
     JOIN teams ON teams.id = boats.team_id
     WHERE boat_seats.screen_id = $1`, [screenId]);
    return found.rows[0] ?? null;
}
export function registerScreenLink(server) {
    let watching = false;
    setInterval(() => {
        if (watching) {
            return;
        }
        watching = true;
        bluetooth(() => releaseUnpairedScreens())
            .catch((error) => {
            console.error("screen watch", error);
        })
            .finally(() => {
            watching = false;
        });
    }, 3000);
    const screenIps = new Map();
    const importTimer = setInterval(() => {
        for (const [screenId, ip] of screenIps) {
            void importScreenSessions(screenId, ip);
        }
    }, 10000);
    importTimer.unref?.();
    const sockets = new WebSocketServer({ server, path: "/api/screen-link" });
    sockets.on("connection", (socket) => {
        let screenId = "";
        socket.on("message", (data) => {
            void (async () => {
                let message;
                try {
                    message = JSON.parse(data.toString());
                }
                catch {
                    return;
                }
                if (message.type === "ping") {
                    return;
                }
                if (message.type !== "state" && message.type !== "hello") {
                    return;
                }
                const id = cleanScreenId(message.screenId);
                if (!id) {
                    return;
                }
                screenId = id;
                if (typeof message.ip === "string" && /^\d{1,3}(?:\.\d{1,3}){3}$/.test(message.ip)) {
                    screenIps.set(id, message.ip);
                    void importScreenSessions(id, message.ip);
                }
                const previous = live.get(id);
                if (previous && previous !== socket) {
                    previous.close();
                }
                live.set(id, socket);
                socket.send(JSON.stringify({ type: "time", ...clockFields() }));
                const seat = await storedPair(id);
                if (message.paired === true && seat) {
                    acknowledged.add(id);
                }
                if (message.release === true && acknowledged.has(id)) {
                    acknowledged.delete(id);
                    await pool.query(`UPDATE boat_seats SET screen_id = NULL WHERE screen_id = $1`, [id]);
                    return;
                }
                if (!seat && message.paired === true) {
                    acknowledged.delete(id);
                    socket.send(JSON.stringify({ type: "unpair" }));
                    return;
                }
                if (seat && message.paired !== true) {
                    socket.send(JSON.stringify({
                        type: "pair",
                        seat: seat.seat_number,
                        boat: seat.name,
                        team: seat.team_name?.trim() ?? "",
                    }));
                }
            })().catch((error) => {
                console.error("screen link", error);
            });
        });
        socket.on("close", () => {
            if (screenId && live.get(screenId) === socket) {
                live.delete(screenId);
                screenIps.delete(screenId);
            }
        });
    });
}
