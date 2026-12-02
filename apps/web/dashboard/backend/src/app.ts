import cors from "cors";
import express from "express";
import { registerAuth, seedMockAccounts } from "./auth.js";
import { migrate } from "./db.js";
import { registerOarlock } from "./oarlock.js";
import { registerPhotos } from "./photos.js";
import { registerTelemetry } from "./telemetry.js";

const app = express();
app.set("trust proxy", 1);
app.use(cors());
app.use(express.json());
app.use(express.text({ type: ["text/plain", "application/x-ndjson"], limit: "64kb" }));

app.get("/api/health", (_req, res) => {
  res.json({
    ok: true,
    service: "dashboard",
    database: Boolean(process.env.DATABASE_URL),
    storage: Boolean(process.env.S3_BUCKET),
  });
});

registerAuth(app);
registerPhotos(app);
registerTelemetry(app);
registerOarlock(app);

export const ready = (async () => {
  await migrate();
  if (!process.env.VERCEL) {
    await seedMockAccounts();
  }
})();

export default app;
