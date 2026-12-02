import type { IncomingMessage, ServerResponse } from "node:http";
import app, { ready } from "./app.js";

function publicError(error: unknown) {
  const message = error instanceof Error ? error.message : "The API could not reach the database.";
  return message.replace(/postgres(?:ql)?:\/\/\S+/gi, "postgresql://***");
}

export function handleRequest(req: IncomingMessage, res: ServerResponse) {
  const raw = req.url ?? "/";
  const splitAt = raw.indexOf("?");
  const path = splitAt === -1 ? raw : raw.slice(0, splitAt);
  const query = splitAt === -1 ? "" : raw.slice(splitAt);
  if (path !== "/api" && !path.startsWith("/api/")) {
    const suffix = path.startsWith("/") ? path : `/${path}`;
    req.url = `/api${suffix}${query}`;
  }
  return ready
    .then(
      () =>
        new Promise<void>((resolve, reject) => {
          res.on("finish", () => resolve());
          res.on("error", reject);
          app(req, res);
        }),
    )
    .catch((error: unknown) => {
      console.error(error);
      if (!res.headersSent) {
        res.statusCode = 500;
        res.setHeader("content-type", "application/json");
        res.end(JSON.stringify({ error: publicError(error) }));
      }
    });
}
