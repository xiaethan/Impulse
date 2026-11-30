import { existsSync } from "node:fs";
import { createServer } from "node:http";
import path from "node:path";
import cors from "cors";
import express from "express";
import { registerAuth, seedMockAccounts } from "./auth.js";
import { migrate } from "./db.js";
import { registerOarlock } from "./oarlock.js";
import { registerScreenLink } from "./screenLink.js";
import { registerTelemetry } from "./telemetry.js";

const app = express();
const port = Number(process.env.PORT ?? 3001);

app.use(cors());
app.use(express.json());
app.use(express.text({ type: ["text/plain", "application/x-ndjson"], limit: "64kb" }));

app.get("/api/health", (_req, res) => {
  res.json({ ok: true, service: "dashboard" });
});

registerAuth(app);
registerTelemetry(app);
registerOarlock(app);

const staticDir = process.env.STATIC_DIR;
if (staticDir && existsSync(staticDir)) {
  const root = path.resolve(staticDir);
  app.use(express.static(root));
  app.use((req, res, next) => {
    if ((req.method !== "GET" && req.method !== "HEAD") || req.path.startsWith("/api")) {
      next();
      return;
    }
    res.sendFile(path.join(root, "index.html"), (error) => {
      if (error) {
        next(error);
      }
    });
  });
}

await migrate();
await seedMockAccounts();

const server = createServer(app);
registerScreenLink(server);
server.listen(port, "0.0.0.0", () => {
  console.log(`API listening on http://localhost:${port}`);
});
