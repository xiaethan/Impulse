import app, { ready } from "../backend/dist/app.js";

function failure(res, error) {
  console.error(error);
  if (res.headersSent) {
    return;
  }
  const message = error instanceof Error ? error.message : "The API could not reach the database.";
  res.statusCode = 500;
  res.setHeader("content-type", "application/json");
  res.end(JSON.stringify({ error: message.replace(/postgres(?:ql)?:\/\/\S+/gi, "postgresql://***") }));
}

export default function handler(req, res) {
  ready
    .then(() => {
      app(req, res);
    })
    .catch((error) => {
      failure(res, error);
    });
}
