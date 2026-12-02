import { mkdir, writeFile } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { pool } from "./db.js";
const bucket = path.resolve(fileURLToPath(new URL("../../../../../test_data_db", import.meta.url)));
const busy = new Set();
const waitingForBoat = new Set();
function lanIp(ip) {
    const parts = ip.split(".").map((part) => Number(part));
    return parts.length === 4 && parts.every((part) => Number.isInteger(part) && part >= 0 && part <= 255);
}
function isSessionFile(name) {
    return (/^session-[A-Za-z0-9._-]+\.json$/.test(name) ||
        /^\d{8}-\d{6}_[2-9A-HJ-NP-Z]{8}(?:-\d+)?\.ndjson$/.test(name) ||
        /^\d+_[2-9A-HJ-NP-Z]{8}(?:-\d+)?\.ndjson$/.test(name));
}
function startedAt(name) {
    const match = /(\d{4})(\d{2})(\d{2})-(\d{2})(\d{2})(\d{2})/.exec(name);
    if (!match) {
        return new Date();
    }
    const date = new Date(Number(match[1]), Number(match[2]) - 1, Number(match[3]), Number(match[4]), Number(match[5]), Number(match[6]));
    return Number.isNaN(date.getTime()) ? new Date() : date;
}
function parseSession(text) {
    try {
        return JSON.parse(text);
    }
    catch {
        try {
            return JSON.parse(`${text.trim()}]`);
        }
        catch {
            return null;
        }
    }
}
function pushSample(rows, record, last) {
    if (typeof record.t !== "number") {
        return last;
    }
    let t = Math.round(record.t);
    if (t <= last) {
        t = last + 1;
    }
    rows.push({
        t,
        raw: typeof record.raw === "number" ? record.raw : 0,
        angle: typeof record.angle === "number" ? record.angle : 0,
        power: typeof record.w === "number" ? record.w : 0,
    });
    return t;
}
function samplesFrom(text) {
    const trimmed = text.trim();
    if (trimmed.length === 0) {
        return [];
    }
    const rows = [];
    let last = -1;
    if (trimmed.startsWith("[")) {
        const parsed = parseSession(trimmed);
        if (!Array.isArray(parsed)) {
            return null;
        }
        for (const item of parsed) {
            if (!item || typeof item !== "object") {
                continue;
            }
            last = pushSample(rows, item, last);
        }
        return rows;
    }
    if (!trimmed.startsWith("{")) {
        return null;
    }
    for (const line of trimmed.split("\n")) {
        const item = line.trim().replace(/,$/, "");
        if (!item) {
            continue;
        }
        try {
            const record = JSON.parse(item);
            last = pushSample(rows, record, last);
        }
        catch {
            continue;
        }
    }
    return rows;
}
function forView(rows) {
    const cap = 12000;
    if (rows.length <= cap) {
        return rows;
    }
    const step = Math.ceil(rows.length / cap);
    const kept = [];
    for (let index = 0; index < rows.length; index += step) {
        const row = rows[index];
        if (row) {
            kept.push(row);
        }
    }
    const last = rows[rows.length - 1];
    if (last && kept[kept.length - 1] !== last) {
        kept.push(last);
    }
    return kept;
}
async function ack(ip, name) {
    await fetch(`http://${ip}/sessions/${name}/done`, { method: "POST", signal: AbortSignal.timeout(4000) });
}
export async function importScreenSessions(screenId, ip) {
    if (!lanIp(ip) || busy.has(screenId)) {
        return;
    }
    busy.add(screenId);
    try {
        const listed = await fetch(`http://${ip}/sessions`, { signal: AbortSignal.timeout(3000) });
        if (!listed.ok) {
            return;
        }
        const body = (await listed.json());
        const files = Array.isArray(body.files) ? body.files.filter((name) => typeof name === "string") : [];
        for (const name of files) {
            if (!isSessionFile(name)) {
                continue;
            }
            const existing = await pool.query(`SELECT id FROM practice_sessions WHERE mock_id = $1 LIMIT 1`, [name]);
            if (existing.rows[0]) {
                await ack(ip, name).catch(() => undefined);
                continue;
            }
            const downloaded = await fetch(`http://${ip}/sessions/${name}`, { signal: AbortSignal.timeout(120000) });
            if (!downloaded.ok) {
                continue;
            }
            const text = await downloaded.text();
            const rows = samplesFrom(text);
            if (!rows) {
                console.log(`skipped unreadable ${name}`);
                continue;
            }
            await mkdir(bucket, { recursive: true });
            await writeFile(path.join(bucket, name), text);
            if (name.endsWith(".ndjson")) {
                const metaName = `${name.slice(0, -".ndjson".length)}.json`;
                try {
                    const meta = await fetch(`http://${ip}/sessions/${metaName}`, { signal: AbortSignal.timeout(4000) });
                    if (meta.ok) {
                        await writeFile(path.join(bucket, metaName), await meta.text());
                    }
                }
                catch {
                    /* The workout file is already saved. The metadata file can arrive on a later pull. */
                }
            }
            const coach = await pool.query(`SELECT boats.coach_id
         FROM boat_seats
         JOIN boats ON boats.id = boat_seats.boat_id
         WHERE boat_seats.screen_id = $1
         LIMIT 1`, [screenId]);
            const coachId = coach.rows[0]?.coach_id;
            if (!coachId) {
                if (!waitingForBoat.has(name)) {
                    waitingForBoat.add(name);
                    console.log(`saved ${name}; ${screenId} is not on a boat yet`);
                }
                continue;
            }
            const started = startedAt(name);
            const view = forView(rows);
            const duration = rows.length === 0 ? 0 : Math.max(1, Math.round((rows[rows.length - 1]?.t ?? 0) / 1000));
            const forces = rows.map((row) => row.raw / 1000);
            const avgForce = forces.length === 0 ? 0 : forces.reduce((sum, force) => sum + force, 0) / forces.length;
            const maxForce = forces.reduce((max, force) => Math.max(max, force), 0);
            const client = await pool.connect();
            try {
                await client.query("BEGIN");
                const inserted = await client.query(`INSERT INTO practice_sessions (mock_id, coach_id, duration_s, distance_m, created_at)
           VALUES ($1, $2, $3, 0, $4)
           RETURNING id`, [name, coachId, duration, started]);
                const sessionId = inserted.rows[0]?.id;
                if (!sessionId) {
                    throw new Error("session was not created");
                }
                for (let index = 0; index < view.length; index += 400) {
                    const slice = view.slice(index, index + 400);
                    const values = [];
                    const placeholders = slice.map((row, rowIndex) => {
                        const base = rowIndex * 7;
                        values.push(sessionId, coachId, new Date(started.getTime() + row.t), row.power, row.raw / 1000, row.angle, 0);
                        return `($${base + 1},$${base + 2},$${base + 3},$${base + 4},$${base + 5},$${base + 6},$${base + 7})`;
                    });
                    await client.query(`INSERT INTO telemetry (session_id, user_id, sampled_at, power, force, oar_angle, angular_velocity)
             VALUES ${placeholders.join(",")}
             ON CONFLICT (session_id, sampled_at) DO NOTHING`, values);
                }
                await client.query(`INSERT INTO session_metrics (
             session_id, user_id, sample_count, duration_s, avg_power_w, max_power_w,
             avg_force_n, max_force_n, avg_footboard_n, stroke_count, avg_stroke_rate
           )
           VALUES ($1, $2, $3, $4, $5, $6, $7, $8, 0, 0, 0)`, [
                    sessionId,
                    coachId,
                    rows.length,
                    duration,
                    view.length === 0 ? 0 : view.reduce((sum, row) => sum + row.power, 0) / view.length,
                    view.reduce((max, row) => Math.max(max, row.power), 0),
                    avgForce,
                    maxForce,
                ]);
                await client.query("COMMIT");
            }
            catch (error) {
                await client.query("ROLLBACK");
                throw error;
            }
            finally {
                client.release();
            }
            waitingForBoat.delete(name);
            await ack(ip, name).catch(() => undefined);
            console.log(`imported ${name} from ${screenId}`);
        }
    }
    catch (error) {
        const message = error instanceof Error ? error.message : "";
        if (!/fetch failed|ECONNREFUSED|timed out|TimeoutError|aborted/i.test(message)) {
            console.error("session import", error);
        }
    }
    finally {
        busy.delete(screenId);
    }
}
