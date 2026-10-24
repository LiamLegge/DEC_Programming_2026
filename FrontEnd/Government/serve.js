const http = require("http");
const fs = require("fs");
const path = require("path");
const { createLivePlan, handleApiRequest } = require("../../data");
const { createAuth } = require("./auth");

// Minimal .env loader (no dependencies); real environment variables win
try {
  for (const line of fs.readFileSync(path.join(__dirname, ".env"), "utf8").split(/\r?\n/)) {
    const m = line.match(/^\s*([\w.]+)\s*=\s*(.*?)\s*$/);
    if (m && !line.trim().startsWith("#") && !(m[1] in process.env)) {
      process.env[m[1]] = m[2].replace(/^(["'])(.*)\1$/, "$2");
    }
  }
} catch {
  // no .env file; EMS login settings must come from the environment
}

const auth = createAuth({
  user: process.env.EMS_USER,
  passwordHash: process.env.EMS_PASSWORD_HASH,
  secret: process.env.SESSION_SECRET,
  secureCookie: process.env.COOKIE_SECURE === "true",
  // On unless DEMO_LOGIN=false; turn it off for anything beyond a demo
  demo: process.env.DEMO_LOGIN !== "false",
});
// Only the login page and its assets are reachable without a session
const PUBLIC_FILES = new Set(["/login", "/login.js", "/styles.css", "/login/options"]);

const root = path.join(__dirname, "site");
const live = createLivePlan();
live.current(); // plan once at startup so a bad input file fails fast
const port = Number(process.env.PORT) || 8100;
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
    const pathname = new URL(req.url, "http://localhost").pathname;
    if (pathname === "/login" && req.method === "POST") return handleLogin(req, res);
    if (pathname === "/login/demo" && req.method === "POST") {
      const result = auth.demoLogin();
      res.writeHead(303, result.ok ? { "Set-Cookie": result.cookie, Location: "/" } : { Location: "/login" }).end();
      return;
    }
    if (pathname === "/login/options" && req.method === "GET") {
      res.writeHead(200, { "Content-Type": "application/json" }).end(JSON.stringify({ demo: auth.demo, password: auth.hasPassword }));
      return;
    }
    if (pathname === "/logout" && req.method === "POST") {
      res.writeHead(303, { "Set-Cookie": auth.logoutCookie(), Location: "/login" }).end();
      return;
    }
    if (!auth.isAuthenticated(req) && !PUBLIC_FILES.has(pathname)) {
      if (pathname.startsWith("/api/")) {
        res.writeHead(401, { "Content-Type": "application/json" }).end(JSON.stringify({ error: "Login required" }));
      } else {
        res.writeHead(303, { Location: "/login" }).end();
      }
      return;
    }
    if (pathname === "/login" && auth.isAuthenticated(req)) {
      res.writeHead(303, { Location: "/" }).end();
      return;
    }
    // The algorithm playground (docs/viewer.html) runs the planner in the browser on the
    // live scenario and incidents and replays every CCRP decision.
    if (pathname === "/playground" && req.method === "GET") {
      fs.readFile(path.join(__dirname, "..", "..", "docs", "viewer.html"), (err, html) => {
        if (err) return res.writeHead(404).end("Playground not found");
        res.writeHead(200, { "Content-Type": types[".html"] }).end(html);
      });
      return;
    }
    handleApiRequest(req, res, live, { operator: true }).then((handled) => {
      if (handled) return;
      serveStatic(req, res);
    }).catch((err) => {
      console.error(err.message);
      if (!res.headersSent) res.writeHead(500);
      res.end("Internal server error");
    });
  });

function handleLogin(req, res) {
  let body = "";
  req.on("data", (chunk) => {
    body += chunk;
    if (body.length > 4096) req.destroy();
  });
  req.on("end", () => {
    const form = new URLSearchParams(body);
    const result = auth.login(req.socket.remoteAddress, form.get("username"), form.get("password"));
    if (result.ok) {
      res.writeHead(303, { "Set-Cookie": result.cookie, Location: "/" }).end();
    } else {
      res.writeHead(303, { Location: `/login?error=${result.locked ? "locked" : "invalid"}` }).end();
    }
  });
}

function serveStatic(req, res) {
    const urlPath = decodeURIComponent(new URL(req.url, "http://localhost").pathname);
    const file = path.normalize(path.join(root, urlPath === "/" ? "index.html" : urlPath === "/login" ? "login.html" : urlPath));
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
  console.log(`EMS site running at http://localhost:${port}`);
  if (auth.demo) console.log("Demo sign-in is ON (anyone can open the dashboard). Set DEMO_LOGIN=false to require a password.");
});
