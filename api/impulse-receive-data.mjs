import { createServer } from "node:http";
import { attachReceiveSocket } from "../apps/web/dashboard/frontend/api/lib/receiveData.js";

const server = createServer((req, res) => {
  res.statusCode = 426;
  res.setHeader("content-type", "application/json");
  res.end(JSON.stringify({ error: "Open this path as a WebSocket at /impulse-receive-data." }));
});

attachReceiveSocket(server);

export default server;
