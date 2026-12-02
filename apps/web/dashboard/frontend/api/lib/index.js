import { existsSync } from "node:fs";
import { createServer } from "node:http";
import path from "node:path";
import express from "express";
import app, { ready } from "./app.js";
import { attachReceiveSocket } from "./receiveData.js";
import { registerScreenLink } from "./screenLink.js";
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
await ready;
if (!process.env.VERCEL) {
    const port = Number(process.env.PORT ?? 3001);
    const server = createServer(app);
    attachReceiveSocket(server);
    registerScreenLink(server);
    server.listen(port, "0.0.0.0", () => {
        console.log(`API listening on http://localhost:${port}`);
    });
}
