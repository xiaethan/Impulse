import multer from "multer";
import { accountPayload } from "./auth.js";
import { pool } from "./db.js";
import { deleteObject, objectStoreReady, putObject, readObject } from "./objects.js";
import { userFromRequest } from "./session.js";
const upload = multer({
    storage: multer.memoryStorage(),
    limits: { fileSize: 2 * 1024 * 1024 },
});
function imageKind(bytes) {
    if (bytes.length >= 3 && bytes[0] === 0xff && bytes[1] === 0xd8 && bytes[2] === 0xff) {
        return { ext: "jpg", type: "image/jpeg" };
    }
    if (bytes.length >= 8 && bytes.subarray(0, 8).equals(Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]))) {
        return { ext: "png", type: "image/png" };
    }
    if (bytes.length >= 12 && bytes.toString("ascii", 0, 4) === "RIFF" && bytes.toString("ascii", 8, 12) === "WEBP") {
        return { ext: "webp", type: "image/webp" };
    }
    return null;
}
function receiveImage(field) {
    return (req, res, next) => {
        upload.single(field)(req, res, (error) => {
            if (error) {
                res.status(400).json({ error: "Use a JPEG, PNG, or WebP under 2 MB." });
                return;
            }
            next();
        });
    };
}
async function storeImage(prefix, id, name, bytes) {
    if (!objectStoreReady()) {
        return { error: "Add the S3 bucket and AWS credentials before uploading images.", status: 503 };
    }
    const kind = imageKind(bytes);
    if (!kind) {
        return { error: "Use a JPEG, PNG, or WebP.", status: 400 };
    }
    const key = `${prefix}/${id}/${name}-${Date.now()}.${kind.ext}`;
    try {
        await putObject(key, bytes, kind.type);
    }
    catch (error) {
        console.error("image upload", error);
        return { error: "Could not store that image.", status: 502 };
    }
    return { key };
}
async function sendStored(res, key) {
    if (!key) {
        res.status(404).json({ error: "No image saved." });
        return;
    }
    if (!objectStoreReady()) {
        res.status(503).json({ error: "Add the S3 bucket and AWS credentials before loading images." });
        return;
    }
    try {
        const image = await readObject(key);
        if (!image) {
            res.status(404).json({ error: "No image saved." });
            return;
        }
        res.setHeader("Cache-Control", "private, no-store");
        res.type(image.contentType).send(image.body);
    }
    catch (error) {
        console.error("image read", error);
        res.status(502).json({ error: "Could not load that image." });
    }
}
export function registerPhotos(app) {
    app.post("/api/profile/photo", receiveImage("photo"), async (req, res) => {
        const user = await userFromRequest(req);
        if (!user) {
            res.status(401).json({ error: "Not signed in." });
            return;
        }
        const file = req.file;
        if (!file || file.size === 0) {
            res.status(400).json({ error: "Choose an image." });
            return;
        }
        const stored = await storeImage("users", user.id, "photo", file.buffer);
        if ("error" in stored) {
            res.status(stored.status).json({ error: stored.error });
            return;
        }
        const previous = await pool.query(`SELECT photo_key FROM users WHERE id = $1`, [user.id]);
        await pool.query(`UPDATE users SET photo_key = $2 WHERE id = $1`, [user.id, stored.key]);
        const oldKey = previous.rows[0]?.photo_key;
        if (oldKey && oldKey !== stored.key) {
            await deleteObject(oldKey).catch((error) => console.error("image delete", error));
        }
        res.json(await accountPayload(user.id));
    });
    app.delete("/api/profile/photo", async (req, res) => {
        const user = await userFromRequest(req);
        if (!user) {
            res.status(401).json({ error: "Not signed in." });
            return;
        }
        const previous = await pool.query(`SELECT photo_key FROM users WHERE id = $1`, [user.id]);
        await pool.query(`UPDATE users SET photo_key = NULL WHERE id = $1`, [user.id]);
        const oldKey = previous.rows[0]?.photo_key;
        if (oldKey && objectStoreReady()) {
            await deleteObject(oldKey).catch((error) => console.error("image delete", error));
        }
        res.json(await accountPayload(user.id));
    });
    app.get("/api/profile/photo", async (req, res) => {
        const user = await userFromRequest(req);
        if (!user) {
            res.status(401).json({ error: "Not signed in." });
            return;
        }
        const found = await pool.query(`SELECT photo_key FROM users WHERE id = $1`, [user.id]);
        await sendStored(res, found.rows[0]?.photo_key ?? null);
    });
    app.post("/api/teams/logo", receiveImage("logo"), async (req, res) => {
        const user = await userFromRequest(req);
        if (!user) {
            res.status(401).json({ error: "Not signed in." });
            return;
        }
        if (user.role !== "coach") {
            res.status(403).json({ error: "Only a coach can change the team logo." });
            return;
        }
        const membership = await pool.query(`SELECT team_id FROM users WHERE id = $1`, [user.id]);
        const teamId = membership.rows[0]?.team_id;
        if (!teamId) {
            res.status(409).json({ error: "Create a team before adding a logo." });
            return;
        }
        const file = req.file;
        if (!file || file.size === 0) {
            res.status(400).json({ error: "Choose an image." });
            return;
        }
        const stored = await storeImage("teams", teamId, "logo", file.buffer);
        if ("error" in stored) {
            res.status(stored.status).json({ error: stored.error });
            return;
        }
        const previous = await pool.query(`SELECT logo_key FROM teams WHERE id = $1`, [teamId]);
        await pool.query(`UPDATE teams SET logo_key = $2 WHERE id = $1`, [teamId, stored.key]);
        const oldKey = previous.rows[0]?.logo_key;
        if (oldKey && oldKey !== stored.key) {
            await deleteObject(oldKey).catch((error) => console.error("image delete", error));
        }
        res.json(await accountPayload(user.id));
    });
    app.delete("/api/teams/logo", async (req, res) => {
        const user = await userFromRequest(req);
        if (!user) {
            res.status(401).json({ error: "Not signed in." });
            return;
        }
        if (user.role !== "coach") {
            res.status(403).json({ error: "Only a coach can change the team logo." });
            return;
        }
        const membership = await pool.query(`SELECT team_id FROM users WHERE id = $1`, [user.id]);
        const teamId = membership.rows[0]?.team_id;
        if (!teamId) {
            res.status(409).json({ error: "Create a team before adding a logo." });
            return;
        }
        const previous = await pool.query(`SELECT logo_key FROM teams WHERE id = $1`, [teamId]);
        await pool.query(`UPDATE teams SET logo_key = NULL WHERE id = $1`, [teamId]);
        const oldKey = previous.rows[0]?.logo_key;
        if (oldKey && objectStoreReady()) {
            await deleteObject(oldKey).catch((error) => console.error("image delete", error));
        }
        res.json(await accountPayload(user.id));
    });
    app.get("/api/teams/logo", async (req, res) => {
        const user = await userFromRequest(req);
        if (!user) {
            res.status(401).json({ error: "Not signed in." });
            return;
        }
        const found = await pool.query(`SELECT teams.logo_key
       FROM users
       JOIN teams ON teams.id = users.team_id
       WHERE users.id = $1`, [user.id]);
        await sendStored(res, found.rows[0]?.logo_key ?? null);
    });
}
