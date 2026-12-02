import { pool } from "./db.js";
import { userFromRequest } from "./session.js";
const oarlockUrl = process.env.OARLOCK_URL ?? "http://192.168.4.1/data";
const gapCapMs = 500;
function numberOrNull(value) {
    return typeof value === "number" && Number.isFinite(value) ? value : null;
}
export function registerOarlock(app) {
    app.get("/api/oarlock", async (req, res) => {
        const user = await userFromRequest(req);
        if (!user) {
            res.status(401).json({ error: "Not signed in." });
            return;
        }
        try {
            const response = await fetch(oarlockUrl, { signal: AbortSignal.timeout(400) });
            if (!response.ok) {
                res.json({ connected: false, raw: null, force: null, angle: null });
                return;
            }
            const body = (await response.json());
            res.json({
                connected: true,
                raw: numberOrNull(body.raw),
                force: numberOrNull(body.force),
                angle: numberOrNull(body.angle),
            });
        }
        catch {
            res.json({ connected: false, raw: null, force: null, angle: null });
        }
    });
    app.get("/api/stroke-live", async (req, res) => {
        const user = await userFromRequest(req);
        if (!user) {
            res.status(401).json({ error: "Not signed in." });
            return;
        }
        try {
            const response = await fetch("http://127.0.0.1:8765/stroke", { signal: AbortSignal.timeout(400) });
            if (!response.ok) {
                res.status(502).json({ error: "The screen is not playing the stroke." });
                return;
            }
            res.json(await response.json());
        }
        catch {
            res.status(502).json({ error: "The screen is not playing the stroke." });
        }
    });
    app.get("/api/esp32-test", async (req, res) => {
        const user = await userFromRequest(req);
        if (!user) {
            res.status(401).json({ error: "Not signed in." });
            return;
        }
        const rows = await pool.query(`SELECT recorded_at, raw_value, angle
       FROM esp32_test
       ORDER BY id ASC`);
        let previous = 0;
        const samples = rows.rows.map((row, index) => {
            const at = row.recorded_at.getTime();
            const gap = index === 0 ? 0 : at - previous;
            previous = at;
            return {
                dt: Math.min(gapCapMs, Math.max(0, gap)),
                raw: row.raw_value,
                angle: row.angle,
            };
        });
        res.json({ samples });
    });
}
