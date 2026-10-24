const http = require("http");
const fs = require("fs");
const path = require("path");
const { handleApiRequest, loadData } = require("../../data");

// Minimal .env loader (no dependencies); real environment variables win
try {
  for (const line of fs.readFileSync(path.join(__dirname, ".env"), "utf8").split(/\r?\n/)) {
    const m = line.match(/^\s*([\w.]+)\s*=\s*(.*?)\s*$/);
    if (m && !line.trim().startsWith("#") && !(m[1] in process.env)) {
      process.env[m[1]] = m[2].replace(/^(["'])(.*)\1$/, "$2");
    }
  }
} catch {
  // no .env file; the page will prompt for a key instead
}

const root = path.join(__dirname, "site");
const data = loadData();
const port = Number(process.env.PORT) || 8000;
const types = {
  ".html": "text/html; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".js": "text/javascript; charset=utf-8",
  ".json": "application/json",
  ".svg": "image/svg+xml",
  ".png": "image/png",
  ".ico": "image/x-icon",
};

const server = http
  .createServer((req, res) => {
    handleApiRequest(req, res, data).then((handled) => {
      if (handled) return;
      serveStatic(req, res);
    }).catch((err) => {
      console.error(err.message);
      if (!res.headersSent) res.writeHead(500);
      res.end("Internal server error");
    });
  });

function serveStatic(req, res) {
    const urlPath = decodeURIComponent(new URL(req.url, "http://localhost").pathname);
    const file = path.normalize(path.join(root, urlPath === "/" ? "index.html" : urlPath));
    // Block path traversal outside the site folder
    if (file !== root && !file.startsWith(root + path.sep)) {
      res.writeHead(403).end("Forbidden");
      return;
    }
    fs.readFile(file, (err, data) => {
      if (err) {
        res.writeHead(404).end("Not found");
        return;
      }
      if (file === path.join(root, "config.js") && process.env.GOOGLE_MAPS_API_KEY) {
        data = Buffer.concat([data, Buffer.from(`\nwindow.APP_CONFIG.GOOGLE_MAPS_API_KEY = ${JSON.stringify(process.env.GOOGLE_MAPS_API_KEY)};\n`)]);
      }
      res.writeHead(200, { "Content-Type": types[path.extname(file)] || "application/octet-stream" });
      res.end(data);
    });
}

server.on("error", (err) => {
  if (err.code === "EADDRINUSE") {
    console.error(`Port ${port} is already in use. Try another: PORT=${port + 1} npm start`);
  } else {
    console.error(err.message);
  }
  process.exit(1);
});

// No host given: listens on both IPv4 and IPv6 so "localhost" works either way
server.listen(port, () => {
  console.log(`Citizen site running at http://localhost:${port}`);
});
