import type { IncomingMessage, ServerResponse } from "node:http";
import app, { ready } from "./app.js";

function publicError(error: unknown) {
  const message = error instanceof Error ? error.message : "The API could not reach the database.";
  return message.replace(/postgres(?:ql)?:\/\/\S+/gi, "postgresql://***");
}

function routedUrl(raw: string) {
  const splitAt = raw.indexOf("?");
  const path = splitAt === -1 ? raw : raw.slice(0, splitAt);
  const params = new URLSearchParams(splitAt === -1 ? "" : raw.slice(splitAt + 1));
  const routed = params.get("__path");
  if (routed) {
    params.delete("__path");
    const rest = params.toString();
    const suffix = routed.replace(/^\/+/, "");
    return `/api/${suffix}${rest ? `?${rest}` : ""}`;
  }
  if (path !== "/api" && !path.startsWith("/api/")) {
    const suffix = path.startsWith("/") ? path : `/${path}`;
    const query = splitAt === -1 ? "" : raw.slice(splitAt);
    return `/api${suffix}${query}`;
  }
  return raw;
}

export function handleRequest(req: IncomingMessage, res: ServerResponse) {
  req.url = routedUrl(req.url ?? "/");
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
