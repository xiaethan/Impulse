import { createServer } from "node:http";
import app, { ready } from "../backend/dist/app.js";
import { attachReceiveSocket } from "../backend/dist/receiveData.js";

const server = createServer((req, res) => {
  ready
    .then(() => {
      app(req, res);
    })
    .catch((error) => {
      console.error(error);
      if (!res.headersSent) {
        res.statusCode = 500;
        res.end("The API could not reach the database.");
      }
    });
});

attachReceiveSocket(server);

export default server;
