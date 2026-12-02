import { WebSocket, WebSocketServer } from "ws";
import { pool } from "./db.js";
import { objectStoreReady, putObject } from "./objects.js";
const maxBytes = 32 * 1024 * 1024;
const screenIdShape = /^[2-9A-HJ-NP-Z]{8}$/;
const fileNameShape = /^[A-Za-z0-9._-]{12,80}$/;
function asBuffer(data) {
    if (Buffer.isBuffer(data)) {
        return data;
    }
    if (Array.isArray(data)) {
        return Buffer.concat(data);
    }
    return Buffer.from(data);
}
function headerText(value) {
    return Array.isArray(value) ? value.join(" ") : (value ?? "");
}
function receivePath(request) {
    const pieces = [
        request.url ?? "",
        headerText(request.headers["x-forwarded-uri"]),
        headerText(request.headers["x-invoke-path"]),
        headerText(request.headers["x-original-url"]),
        headerText(request.headers["x-vercel-original-url"]),
        headerText(request.headers["x-forwarded-path"]),
    ];
    return pieces.some((value) => {
        const path = value.split("?")[0] ?? "";
        return (path === "/impulse-receive-data" ||
            path === "/api/impulse-receive-data" ||
            path.endsWith("/impulse-receive-data"));
    });
}
function contentType(name) {
    if (name.endsWith(".ndjson")) {
        return "application/x-ndjson";
    }
    if (name.endsWith(".json")) {
        return "application/json";
    }
    return "application/octet-stream";
}
let columnsReady = false;
async function rememberSession(screenId, name, key) {
    if (!columnsReady) {
        await pool.query(`ALTER TABLE practice_sessions ADD COLUMN IF NOT EXISTS s3_key text`);
        await pool.query(`ALTER TABLE practice_sessions ADD COLUMN IF NOT EXISTS screen_id text`);
        columnsReady = true;
    }
    const coach = await pool.query(`SELECT boats.coach_id
     FROM boat_seats
     JOIN boats ON boats.id = boat_seats.boat_id
     WHERE boat_seats.screen_id = $1
     LIMIT 1`, [screenId]);
    const mockId = `${screenId}/${name}`;
    const coachId = coach.rows[0]?.coach_id ?? null;
    const existing = await pool.query(`SELECT id FROM practice_sessions WHERE mock_id = $1 ORDER BY created_at DESC LIMIT 1`, [mockId]);
    if (existing.rows[0]) {
        await pool.query(`UPDATE practice_sessions
       SET s3_key = $2, screen_id = $3, coach_id = COALESCE(coach_id, $4)
       WHERE id = $1`, [existing.rows[0].id, key, screenId, coachId]);
        return;
    }
    await pool.query(`INSERT INTO practice_sessions (mock_id, coach_id, s3_key, screen_id)
     VALUES ($1, $2, $3, $4)`, [mockId, coachId, key, screenId]);
}
export function attachReceiveSocket(server) {
    const sockets = new WebSocketServer({ noServer: true });
    server.on("upgrade", (request, socket, head) => {
        if (!receivePath(request)) {
            return;
        }
        sockets.handleUpgrade(request, socket, head, (ws) => {
            sockets.emit("connection", ws, request);
        });
    });
    sockets.on("connection", (ws) => {
        let current = null;
        let chain = Promise.resolve();
        const send = (payload) => {
            if (ws.readyState === WebSocket.OPEN) {
                ws.send(JSON.stringify(payload));
            }
        };
        const fail = (error) => {
            current = null;
            send({ type: "error", error });
        };
        send({ type: "ready" });
        const take = async (data, isBinary) => {
            if (isBinary) {
                if (!current) {
                    fail("Send the session name before the file bytes.");
                    return;
                }
                const chunk = asBuffer(data);
                if (current.received + chunk.length > current.bytes) {
                    fail("The session is longer than the screen announced.");
                    return;
                }
                current.chunks.push(chunk);
                current.received += chunk.length;
                return;
            }
            let message;
            try {
                message = JSON.parse(asBuffer(data).toString("utf8"));
            }
            catch {
                fail("The screen sent a message that is not JSON.");
                return;
            }
            if (message.type === "session") {
                const screenId = String(message.screenId ?? "").toUpperCase();
                const name = String(message.name ?? "");
                const bytes = Number(message.bytes);
                if (!screenIdShape.test(screenId)) {
                    fail("The screen ID is not valid.");
                    return;
                }
                if (!fileNameShape.test(name) || (!name.endsWith(".ndjson") && !name.endsWith(".json"))) {
                    fail("The session file name is not valid.");
                    return;
                }
                if (!Number.isInteger(bytes) || bytes < 0 || bytes > maxBytes) {
                    fail("The session file is too large.");
                    return;
                }
                current = { screenId, name, bytes, chunks: [], received: 0 };
                return;
            }
            if (message.type === "commit") {
                if (!current || String(message.name ?? "") !== current.name) {
                    fail("Commit the session that is currently being sent.");
                    return;
                }
                if (current.received !== current.bytes) {
                    fail("The session ended before all of its bytes arrived.");
                    return;
                }
                if (!objectStoreReady()) {
                    fail("S3 is not configured.");
                    return;
                }
                const file = current;
                current = null;
                const body = Buffer.concat(file.chunks, file.received);
                const key = `sessions/${file.screenId}/${file.name}`;
                await putObject(key, body, contentType(file.name));
                try {
                    await rememberSession(file.screenId, file.name, key);
                }
                catch (error) {
                    console.error("session record", error);
                }
                send({ type: "stored", name: file.name, key });
            }
        };
        ws.on("message", (data, isBinary) => {
            chain = chain.then(() => take(data, isBinary)).catch((error) => {
                console.error("impulse-receive-data", error);
                fail("The session could not be stored.");
            });
        });
    });
}
